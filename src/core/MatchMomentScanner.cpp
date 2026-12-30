#include "core/MatchMomentScanner.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"
#include "media/FfmpegRaii.hpp"
#include "media/MediaProbe.hpp"
#include "media/VideoDecoder.hpp"
#include "vision/OnnxDetectorTracker.hpp"
#include "vision/TurfSegmentation.hpp"

#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstring>
#include <numeric>
#include <set>

namespace replaylark {

namespace {

constexpr int kAudioBucketMs = 2000;
constexpr int kBaselineHalfBuckets = 15; // +/- 30s = 60s rolling baseline window
constexpr TimecodeMs kDedupeGapMs = 8000;

bool isCancelled(const std::atomic<bool>* flag) noexcept {
    return flag != nullptr && flag->load(std::memory_order_relaxed);
}

// Pass 1: Constant-memory streaming 2-second audio RMS bucket scanner (zero full-file PCM buffering).
bool scanStreamingAudioExcitement(
    const std::filesystem::path& video_path,
    TimecodeMs duration_ms,
    const std::atomic<bool>* cancel_flag,
    const std::function<void(float, const std::string&)>& progress_cb,
    std::vector<float>& out_norm_curve,
    std::vector<float>& out_rel_db
) {
    const size_t num_buckets = std::max<size_t>(
        1u,
        static_cast<size_t>((std::max<TimecodeMs>(kAudioBucketMs, duration_ms) + kAudioBucketMs - 1) / kAudioBucketMs)
    );
    out_norm_curve.assign(num_buckets, 0.0f);
    out_rel_db.assign(num_buckets, 0.0f);

    const std::string utf8_path = PortablePaths::wideToUtf8(video_path.wstring());
    AVFormatContext* raw_fmt = nullptr;
    if (avformat_open_input(&raw_fmt, utf8_path.c_str(), nullptr, nullptr) < 0 || raw_fmt == nullptr) {
        return false;
    }
    media::AvFormatPtr fmt(raw_fmt);
    if (avformat_find_stream_info(fmt.get(), nullptr) < 0) {
        return false;
    }

    const int audio_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (audio_idx < 0) {
        return false;
    }

    AVStream* st = fmt->streams[audio_idx];
    const AVCodec* codec = avcodec_find_decoder(st->codecpar->codec_id);
    if (codec == nullptr) {
        return false;
    }
    media::AvCodecCtxPtr dec(avcodec_alloc_context3(codec));
    if (!dec || avcodec_parameters_to_context(dec.get(), st->codecpar) < 0) {
        return false;
    }
    dec->thread_count = 2;
    if (avcodec_open2(dec.get(), codec, nullptr) < 0) {
        return false;
    }

    // Resample to mono 16 kHz float for minimal CPU & memory overhead
    constexpr int kOutRate = 16000;
    AVChannelLayout out_ch{};
    av_channel_layout_default(&out_ch, 1);
    AVChannelLayout in_ch{};
    if (dec->ch_layout.nb_channels > 0) {
        (void)av_channel_layout_copy(&in_ch, &dec->ch_layout);
    } else {
        av_channel_layout_default(&in_ch, 2);
    }

    SwrContext* raw_swr = nullptr;
    const int swr_rc = swr_alloc_set_opts2(
        &raw_swr,
        &out_ch,
        AV_SAMPLE_FMT_FLT,
        kOutRate,
        &in_ch,
        dec->sample_fmt,
        std::max(8000, dec->sample_rate),
        0,
        nullptr
    );
    av_channel_layout_uninit(&out_ch);
    av_channel_layout_uninit(&in_ch);
    if (swr_rc < 0 || raw_swr == nullptr || swr_init(raw_swr) < 0) {
        if (raw_swr != nullptr) swr_free(&raw_swr);
        return false;
    }
    media::SwrCtxPtr swr(raw_swr);

    std::vector<double> bucket_sum_sq(num_buckets, 0.0);
    std::vector<uint64_t> bucket_samples(num_buckets, 0u);
    std::vector<float> mono_scratch(4096, 0.0f);

    media::AvPacketPtr pkt(av_packet_alloc());
    media::AvFramePtr frm(av_frame_alloc());
    if (!pkt || !frm) {
        return false;
    }

    const double tb_ms = av_q2d(st->time_base) * 1000.0;
    int pkt_counter = 0;

    while (av_read_frame(fmt.get(), pkt.get()) >= 0) {
        if ((++pkt_counter & 63) == 0 && isCancelled(cancel_flag)) {
            av_packet_unref(pkt.get());
            return false;
        }
        if (pkt->stream_index != audio_idx) {
            av_packet_unref(pkt.get());
            continue;
        }
        if (avcodec_send_packet(dec.get(), pkt.get()) >= 0) {
            while (avcodec_receive_frame(dec.get(), frm.get()) == 0) {
                const int64_t ts = (frm->best_effort_timestamp != AV_NOPTS_VALUE)
                    ? frm->best_effort_timestamp
                    : frm->pts;
                const TimecodeMs frame_ms = (ts != AV_NOPTS_VALUE)
                    ? std::max<TimecodeMs>(0, static_cast<TimecodeMs>(std::llround(static_cast<double>(ts) * tb_ms)))
                    : 0;
                const size_t b_idx = std::min(num_buckets - 1u, static_cast<size_t>(frame_ms / kAudioBucketMs));

                const int out_max = static_cast<int>(av_rescale_rnd(
                    swr_get_delay(swr.get(), std::max(8000, dec->sample_rate)) + frm->nb_samples,
                    kOutRate,
                    std::max(8000, dec->sample_rate),
                    AV_ROUND_UP
                ));
                if (out_max > static_cast<int>(mono_scratch.size())) {
                    mono_scratch.resize(static_cast<size_t>(out_max));
                }
                uint8_t* out_planes[1] = {reinterpret_cast<uint8_t*>(mono_scratch.data())};
                const int n_out = swr_convert(
                    swr.get(),
                    out_planes,
                    out_max,
                    const_cast<const uint8_t**>(frm->extended_data),
                    frm->nb_samples
                );
                if (n_out > 0) {
                    double sq = 0.0;
                    for (int i = 0; i < n_out; ++i) {
                        const double v = static_cast<double>(mono_scratch[static_cast<size_t>(i)]);
                        sq += v * v;
                    }
                    bucket_sum_sq[b_idx] += sq;
                    bucket_samples[b_idx] += static_cast<uint64_t>(n_out);
                }
                av_frame_unref(frm.get());

                if (progress_cb && (pkt_counter & 255) == 0 && duration_ms > 0) {
                    const float p = std::clamp(static_cast<float>(frame_ms) / static_cast<float>(duration_ms), 0.0f, 1.0f);
                    progress_cb(p * 0.40f, "auto_suggest.stage_audio");
                }
            }
        }
        av_packet_unref(pkt.get());
    }

    // Compute per-bucket RMS dBFS
    std::vector<float> rms_db(num_buckets, -72.0f);
    bool any_audio = false;
    for (size_t i = 0; i < num_buckets; ++i) {
        if (bucket_samples[i] > 0) {
            const double rms = std::sqrt(bucket_sum_sq[i] / static_cast<double>(bucket_samples[i]));
            rms_db[i] = static_cast<float>(20.0 * std::log10(std::max(1e-6, rms)));
            any_audio = true;
        }
    }
    if (!any_audio) {
        return false;
    }

    // Subtract rolling 60-second baseline to isolate crowd excitement spikes
    std::vector<float> win_vals;
    win_vals.reserve(static_cast<size_t>(kBaselineHalfBuckets * 2 + 1));
    float max_rel = 6.0f;
    for (size_t i = 0; i < num_buckets; ++i) {
        win_vals.clear();
        const size_t lo = (i > static_cast<size_t>(kBaselineHalfBuckets)) ? (i - kBaselineHalfBuckets) : 0u;
        const size_t hi = std::min(num_buckets - 1u, i + kBaselineHalfBuckets);
        for (size_t j = lo; j <= hi; ++j) {
            win_vals.push_back(rms_db[j]);
        }
        std::nth_element(win_vals.begin(), win_vals.begin() + win_vals.size() / 2, win_vals.end());
        const float baseline = win_vals[win_vals.size() / 2];
        const float rel = std::max(0.0f, rms_db[i] - baseline);
        out_rel_db[i] = rel;
        if (rel > max_rel) {
            max_rel = rel;
        }
    }

    const float norm_scale = std::clamp(max_rel, 6.0f, 16.0f);
    for (size_t i = 0; i < num_buckets; ++i) {
        out_norm_curve[i] = std::clamp(out_rel_db[i] / norm_scale, 0.0f, 1.0f);
    }
    return true;
}

bool decodeFrameToBgr640(const media::DecodedVideoFrame& df, cv::Mat& out_bgr) {
    if (df.width <= 0 || df.height <= 0 || df.plane_y.empty()) {
        return false;
    }
    cv::Mat full_bgr;
    if (df.pixel_format == media::VideoPixelFormat::YUV420P &&
        !df.plane_u.empty() && !df.plane_v.empty()) {
        cv::Mat yuv(df.height + df.height / 2, df.width, CV_8UC1);
        for (int r = 0; r < df.height; ++r) {
            std::memcpy(
                yuv.ptr<uint8_t>(r),
                df.plane_y.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_y),
                static_cast<size_t>(df.width)
            );
        }
        const int half_w = df.width / 2;
        const int half_h = df.height / 2;
        uint8_t* u_dst = yuv.ptr<uint8_t>(df.height);
        for (int r = 0; r < half_h; ++r) {
            std::memcpy(
                u_dst + static_cast<size_t>(r) * static_cast<size_t>(half_w),
                df.plane_u.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_u),
                static_cast<size_t>(half_w)
            );
        }
        uint8_t* v_dst = u_dst + static_cast<size_t>(half_h) * static_cast<size_t>(half_w);
        for (int r = 0; r < half_h; ++r) {
            std::memcpy(
                v_dst + static_cast<size_t>(r) * static_cast<size_t>(half_w),
                df.plane_v.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_v),
                static_cast<size_t>(half_w)
            );
        }
        cv::cvtColor(yuv, full_bgr, cv::COLOR_YUV2BGR_I420);
    } else if (df.pixel_format == media::VideoPixelFormat::NV12 && !df.plane_u.empty()) {
        cv::Mat nv12(df.height + df.height / 2, df.width, CV_8UC1);
        for (int r = 0; r < df.height; ++r) {
            std::memcpy(
                nv12.ptr<uint8_t>(r),
                df.plane_y.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_y),
                static_cast<size_t>(df.width)
            );
        }
        const int half_h = df.height / 2;
        for (int r = 0; r < half_h; ++r) {
            std::memcpy(
                nv12.ptr<uint8_t>(df.height + r),
                df.plane_u.data() + static_cast<size_t>(r) * static_cast<size_t>(df.stride_u),
                static_cast<size_t>(df.width)
            );
        }
        cv::cvtColor(nv12, full_bgr, cv::COLOR_YUV2BGR_NV12);
    } else {
        return false;
    }

    if (full_bgr.cols > 640) {
        const int dst_h = std::max(180, (full_bgr.rows * 640) / full_bgr.cols);
        cv::resize(full_bgr, out_bgr, cv::Size(640, dst_h), 0.0, 0.0, cv::INTER_AREA);
    } else {
        out_bgr = std::move(full_bgr);
    }
    return true;
}

cv::Mat computeHsvHist(const cv::Mat& bgr) {
    cv::Mat hist;
    if (bgr.empty()) return hist;
    cv::Mat hsv;
    cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);
    const int hist_size[] = {30, 32};
    const float h_ranges[] = {0.0f, 180.0f};
    const float s_ranges[] = {0.0f, 256.0f};
    const float* ranges[] = {h_ranges, s_ranges};
    const int channels[] = {0, 1};
    cv::calcHist(&hsv, 1, channels, cv::Mat(), hist, 2, hist_size, ranges, true, false);
    cv::normalize(hist, hist, 0.0, 1.0, cv::NORM_MINMAX);
    return hist;
}

bool isRefereeYellowKit(const cv::Mat& hsv, const cv::Rect& r) {
    if (hsv.empty() || r.width <= 0 || r.height <= 0) return false;
    const int x0 = std::clamp(r.x, 0, hsv.cols - 1);
    const int y0 = std::clamp(r.y, 0, hsv.rows - 1);
    const int rw = std::clamp(r.width, 1, hsv.cols - x0);
    const int rh = std::clamp(std::max(1, (r.height * 65) / 100), 1, hsv.rows - y0);
    cv::Mat ref_mask;
    cv::inRange(hsv(cv::Rect(x0, y0, rw, rh)), cv::Scalar(14, 75, 120), cv::Scalar(38, 255, 255), ref_mask);
    return (static_cast<double>(cv::countNonZero(ref_mask)) / static_cast<double>(std::max(1, rw * rh))) > 0.18;
}

float computeGrassMaskAndCoverage(const cv::Mat& bgr, cv::Mat& out_turf_mask) {
    if (bgr.empty()) return 0.0f;
    vision::TurfHsvParams est = vision::TurfSegmentation::estimateFromFrame(bgr);
    est.h_min = std::clamp(est.h_min, 26.0f, 52.0f);
    est.h_max = std::clamp(est.h_max, 62.0f, 92.0f);
    est.s_min = std::clamp(est.s_min, 35.0f, 110.0f);
    est.v_min = std::clamp(est.v_min, 35.0f, 100.0f);

    cv::Mat hsv;
    cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);
    cv::inRange(
        hsv,
        cv::Scalar(est.h_min, est.s_min, est.v_min),
        cv::Scalar(est.h_max, est.s_max, est.v_max),
        out_turf_mask
    );
    // Evaluate central playable band (18%..92% height)
    const int y0 = static_cast<int>(bgr.rows * 0.18);
    const int rh = std::max(1, static_cast<int>(bgr.rows * 0.74));
    const cv::Mat roi = out_turf_mask(cv::Rect(0, y0, bgr.cols, std::min(rh, bgr.rows - y0)));
    return static_cast<float>(cv::countNonZero(roi)) /
           static_cast<float>(std::max(1, roi.rows * roi.cols));
}

int countActivePlayersClassical(const cv::Mat& bgr, const cv::Mat& turf_mask) {
    if (bgr.empty() || turf_mask.empty()) return 0;
    const float fh = static_cast<float>(bgr.rows);

    cv::Mat closed_turf;
    const int close_k = std::max(13, (bgr.cols / 40) | 1);
    cv::morphologyEx(turf_mask, closed_turf, cv::MORPH_CLOSE,
                     cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(close_k, close_k)));

    std::vector<std::vector<cv::Point>> grass_contours;
    cv::findContours(closed_turf, grass_contours, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    int best_idx = -1;
    double max_area = 0.0;
    for (size_t i = 0; i < grass_contours.size(); ++i) {
        const double a = cv::contourArea(grass_contours[i]);
        if (a > max_area) {
            max_area = a;
            best_idx = static_cast<int>(i);
        }
    }
    if (best_idx < 0) return 0;

    cv::Mat pitch_interior = cv::Mat::zeros(turf_mask.size(), CV_8UC1);
    std::vector<cv::Point> hull;
    cv::convexHull(grass_contours[static_cast<size_t>(best_idx)], hull);
    cv::fillConvexPoly(pitch_interior, hull, cv::Scalar(255));
    cv::erode(pitch_interior, pitch_interior, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(7, 7)));
    cv::rectangle(pitch_interior, cv::Rect(0, 0, bgr.cols, static_cast<int>(fh * 0.16f)), cv::Scalar(0), cv::FILLED);
    cv::rectangle(pitch_interior, cv::Rect(0, static_cast<int>(fh * 0.90f), bgr.cols, bgr.rows - static_cast<int>(fh * 0.90f)), cv::Scalar(0), cv::FILLED);

    cv::Mat non_grass, fg;
    cv::bitwise_not(turf_mask, non_grass);
    cv::bitwise_and(non_grass, pitch_interior, fg);
    cv::morphologyEx(fg, fg, cv::MORPH_OPEN, cv::getStructuringElement(cv::MORPH_ELLIPSE, cv::Size(3, 3)));
    cv::morphologyEx(fg, fg, cv::MORPH_CLOSE, cv::getStructuringElement(cv::MORPH_RECT, cv::Size(5, 9)));

    std::vector<std::vector<cv::Point>> blobs;
    cv::findContours(fg, blobs, cv::RETR_EXTERNAL, cv::CHAIN_APPROX_SIMPLE);
    cv::Mat hsv;
    cv::cvtColor(bgr, hsv, cv::COLOR_BGR2HSV);

    const double frame_area = static_cast<double>(bgr.cols) * static_cast<double>(bgr.rows);
    const double min_area = std::max(45.0, frame_area * 0.00018);
    const double max_area_blob = frame_area * 0.022;

    int count = 0;
    for (const auto& c : blobs) {
        const double area = cv::contourArea(c);
        if (area < min_area || area > max_area_blob) continue;
        const cv::Rect r = cv::boundingRect(c);
        if (r.width < 4 || r.height < 10 || r.height > static_cast<int>(fh * 0.30f)) continue;
        const double aspect = static_cast<double>(r.height) / static_cast<double>(r.width);
        if (aspect < 0.80 || aspect > 4.6) continue;
        if (isRefereeYellowKit(hsv, r)) continue;
        ++count;
    }
    return count;
}

} // namespace

Result<MatchScanResult> MatchMomentScanner::scan(const MatchScanOptions& options) {
    const auto t_start = std::chrono::steady_clock::now();
    if (options.video_path.empty()) {
        return Result<MatchScanResult>::failure(ErrorCode::InvalidArgument, "Video path is empty");
    }

    const auto probe = media::MediaProbe::probe(options.video_path);
    if (!probe.ok()) {
        return Result<MatchScanResult>::failure(probe.error().code, probe.error().message);
    }

    MatchScanResult out;
    out.video_path = options.video_path;
    out.duration_ms = std::max<TimecodeMs>(1000, probe.value().duration_ms);
    out.bucket_ms = kAudioBucketMs;

    if (options.progress_cb) {
        options.progress_cb(0.02f, "auto_suggest.stage_audio");
    }

    // Pass 1: Streaming 2-second audio RMS crowd-excitement envelope
    const bool has_audio_curve = scanStreamingAudioExcitement(
        options.video_path,
        out.duration_ms,
        options.cancel_flag,
        options.progress_cb,
        out.excitement_curve,
        out.excitement_curve_db
    );
    if (isCancelled(options.cancel_flag)) {
        out.cancelled = true;
        return Result<MatchScanResult>::success(std::move(out));
    }

    if (options.progress_cb) {
        options.progress_cb(0.42f, "auto_suggest.stage_vision");
    }

    // Pass 2: Worker-local VideoDecoder + optional YOLO11 AI boost
    media::VideoDecoder dec;
    const auto dec_res = dec.open(options.video_path, options.hw, options.decode_backend, 12);
    if (!dec_res.ok()) {
        return Result<MatchScanResult>::failure(dec_res.error().code, dec_res.error().message);
    }

    vision::OnnxDetectorTracker ai_detector;
    bool ai_ready = false;
    if (!options.force_cpu && !options.optional_yolo_model_path.empty()) {
        std::error_code ec;
        if (std::filesystem::exists(options.optional_yolo_model_path, ec) && !ec) {
            ai_detector.setExecutionProviderPreference(vision::ExecutionProviderPreference::AutoDirectML);
            ai_detector.setPhysicalCores(options.hw.cpu_physical_cores);
            if (ai_detector.loadModel(options.optional_yolo_model_path).ok()) {
                ai_ready = true;
                out.used_ai_detector = true;
            }
        }
    }

    // Build candidate timestamps (adaptive stride + top audio peaks)
    std::set<TimecodeMs> candidate_set;
    const bool is_short_clip = (out.duration_ms < 900000); // < 15 min
    TimecodeMs base_stride_ms = is_short_clip ? 2000 : 12000;
    if (is_short_clip && out.duration_ms / base_stride_ms > 90) {
        base_stride_ms = std::max<TimecodeMs>(2000, out.duration_ms / 90);
    } else if (!is_short_clip && out.duration_ms / base_stride_ms > 120) {
        base_stride_ms = std::max<TimecodeMs>(8000, out.duration_ms / 120);
    }

    for (TimecodeMs t = std::min<TimecodeMs>(2500, out.duration_ms / 2);
         t < out.duration_ms - 1500;
         t += base_stride_ms) {
        candidate_set.insert(t);
    }

    if (has_audio_curve) {
        std::vector<std::pair<float, size_t>> peaks;
        peaks.reserve(out.excitement_curve_db.size());
        for (size_t i = 0; i < out.excitement_curve_db.size(); ++i) {
            if (out.excitement_curve_db[i] >= 3.0f) {
                peaks.emplace_back(out.excitement_curve_db[i], i);
            }
        }
        std::sort(peaks.begin(), peaks.end(), [](const auto& a, const auto& b) {
            return a.first > b.first;
        });
        const size_t max_peaks = std::min<size_t>(peaks.size(), 45u);
        for (size_t i = 0; i < max_peaks; ++i) {
            const TimecodeMs pt = static_cast<TimecodeMs>(peaks[i].second) * kAudioBucketMs + 1000;
            if (pt >= 1500 && pt <= out.duration_ms - 1500) {
                candidate_set.insert(pt);
            }
        }
    }

    std::vector<TimecodeMs> candidates(candidate_set.begin(), candidate_set.end());
    std::vector<SuggestedMoment> raw_moments;

    for (size_t idx = 0; idx < candidates.size(); ++idx) {
        if (isCancelled(options.cancel_flag)) {
            out.cancelled = true;
            dec.close();
            return Result<MatchScanResult>::success(std::move(out));
        }

        const TimecodeMs t_mid = candidates[idx];
        const TimecodeMs t_start_win = std::max<TimecodeMs>(0, t_mid - 2000);
        const TimecodeMs t_end_win = std::min<TimecodeMs>(out.duration_ms - 100, t_mid + 2000);

        auto f_mid = dec.seekToTimeMs(t_mid);
        if (!f_mid.ok() || !f_mid.value()) {
            continue;
        }
        cv::Mat bgr_mid;
        if (!decodeFrameToBgr640(*f_mid.value(), bgr_mid)) {
            continue;
        }

        cv::Mat turf_mask;
        const float grass_cov = computeGrassMaskAndCoverage(bgr_mid, turf_mask);
        if (grass_cov < 0.35f) {
            continue;
        }

        int players = 0;
        if (ai_ready) {
            const auto dets = ai_detector.detectFrame(bgr_mid);
            if (dets.ok()) {
                for (const auto& d : dets.value()) {
                    if (d.class_id == 0) ++players;
                }
            }
        } else {
            players = countActivePlayersClassical(bgr_mid, turf_mask);
        }
        if (players < 4) {
            continue;
        }

        // Continuity check across start/mid/end of window (rejects cuts/replays/commercials)
        const cv::Mat hist_mid = computeHsvHist(bgr_mid);
        float min_corr = 1.0f;
        for (TimecodeMs ts_chk : {t_start_win, t_end_win}) {
            auto fc = dec.seekToTimeMs(ts_chk);
            if (fc.ok() && fc.value()) {
                cv::Mat bgr_chk;
                if (decodeFrameToBgr640(*fc.value(), bgr_chk)) {
                    const cv::Mat h_chk = computeHsvHist(bgr_chk);
                    const double corr = cv::compareHist(hist_mid, h_chk, cv::HISTCMP_CORREL);
                    min_corr = std::min(min_corr, static_cast<float>(corr));
                }
            }
        }
        if (min_corr < 0.75f) {
            continue;
        }

        const size_t b_idx = std::min(
            out.excitement_curve_db.size() - 1u,
            static_cast<size_t>(t_mid / kAudioBucketMs)
        );
        const float crowd_db = has_audio_curve ? out.excitement_curve_db[b_idx] : 0.0f;
        const float crowd_norm = has_audio_curve ? out.excitement_curve[b_idx] : 0.0f;
        const float player_score = std::clamp(static_cast<float>(players - 3) / 9.0f, 0.0f, 1.0f);
        const float pitch_score = std::clamp((grass_cov - 0.35f) / 0.45f, 0.0f, 1.0f);
        const float cont_score = std::clamp((min_corr - 0.75f) / 0.25f, 0.0f, 1.0f);

        const float conf = has_audio_curve
            ? std::clamp(0.48f * crowd_norm + 0.27f * player_score + 0.15f * pitch_score + 0.10f * cont_score, 0.0f, 0.99f)
            : std::clamp(0.55f * player_score + 0.25f * pitch_score + 0.20f * cont_score, 0.0f, 0.99f);

        if (conf < 0.42f) {
            continue;
        }

        SuggestedMoment m;
        m.timestamp_ms = t_mid;
        m.start_ms = std::max<TimecodeMs>(0, t_mid - 4000);
        m.end_ms = std::min<TimecodeMs>(out.duration_ms, t_mid + 4000);
        m.confidence = conf;
        m.crowd_peak_db = crowd_db;
        m.active_players = players;
        m.grass_coverage = grass_cov;
        m.continuity = min_corr;
        m.reason_code = (has_audio_curve && crowd_db >= 2.0f) ? "crowd_wide_shot" : "action_wide_shot";

        if (crowd_db >= 8.0f || (conf >= 0.80f && players >= 8)) {
            m.suggested_label = "Final Third";
            m.group_name = "Attack";
            m.color_hex = "#22C55E";
        } else if (crowd_db >= 4.5f || players >= 9) {
            m.suggested_label = "Key Play";
            m.group_name = "Attack";
            m.color_hex = "#5B4CE6";
        } else if (players >= 7) {
            m.suggested_label = "High Press";
            m.group_name = "Pressing";
            m.color_hex = "#F97316";
        } else {
            m.suggested_label = "Transition";
            m.group_name = "Transition";
            m.color_hex = "#38BDF8";
        }
        raw_moments.push_back(std::move(m));

        if (options.progress_cb) {
            const float p = 0.42f + 0.56f * (static_cast<float>(idx + 1) / static_cast<float>(std::max<size_t>(1u, candidates.size())));
            options.progress_cb(p, "auto_suggest.stage_vision");
        }
    }

    dec.close();
    if (ai_ready) {
        ai_detector.unloadModel();
    }

    // Deduplicate within 8 seconds, keeping the highest-confidence peak per cluster
    std::sort(raw_moments.begin(), raw_moments.end(), [](const SuggestedMoment& a, const SuggestedMoment& b) {
        return a.confidence > b.confidence;
    });
    std::vector<SuggestedMoment> deduped;
    for (auto& m : raw_moments) {
        bool overlaps = false;
        for (const auto& kept : deduped) {
            if (std::llabs(m.timestamp_ms - kept.timestamp_ms) < kDedupeGapMs) {
                overlaps = true;
                break;
            }
        }
        if (!overlaps) {
            deduped.push_back(std::move(m));
            if (deduped.size() >= 24u) {
                break;
            }
        }
    }

    // Sort final suggestions chronologically
    std::sort(deduped.begin(), deduped.end(), [](const SuggestedMoment& a, const SuggestedMoment& b) {
        return a.timestamp_ms < b.timestamp_ms;
    });
    for (size_t i = 0; i < deduped.size(); ++i) {
        deduped[i].id = "sugg_" + std::to_string(i + 1);
    }

    out.suggestions = std::move(deduped);
    const auto t_end = std::chrono::steady_clock::now();
    out.elapsed_sec = std::chrono::duration<double>(t_end - t_start).count();

    if (options.progress_cb) {
        options.progress_cb(1.0f, "auto_suggest.stage_done");
    }

    Logger::info(
        "MatchMomentScanner: scanned '{}' in {:.2f}s -> {} suggestions (buckets={}, ai={})",
        PortablePaths::wideToUtf8(options.video_path.filename().wstring()),
        out.elapsed_sec,
        out.suggestions.size(),
        out.excitement_curve.size(),
        out.used_ai_detector ? "yes" : "classical"
    );
    return Result<MatchScanResult>::success(std::move(out));
}

} // namespace replaylark
