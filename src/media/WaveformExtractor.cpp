#include "media/WaveformExtractor.hpp"

#include "core/PortablePaths.hpp"
#include "media/FfmpegRaii.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <fstream>

namespace replaylark::media {

namespace {

constexpr uint32_t kWaveformCacheMagic = 0x46574C52u; // "RLWF"
constexpr uint32_t kWaveformCacheVersionV1 = 1u;
constexpr uint32_t kWaveformCacheVersionV2 = 2u;

struct WaveformCacheHeader {
    uint32_t magic = kWaveformCacheMagic;
    uint32_t version = kWaveformCacheVersionV2;
    int32_t buckets_per_second = 20;
    int32_t sample_rate = 48000;
    int64_t duration_ms = 0;
    uint64_t bucket_count = 0;
};

struct WaveformLodHeaderV2 {
    uint64_t level_counts[WaveformData::kLodLevelCount] = {0, 0, 0, 0};
};

uint64_t fnv1a64(const void* data, size_t len, uint64_t seed = 14695981039346656037ULL) noexcept {
    uint64_t h = seed;
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0; i < len; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ULL;
    }
    return h;
}

} // namespace

void WaveformData::buildLodPyramidFromLevel0() {
    for (size_t lvl = 1; lvl < kLodLevelCount; ++lvl) {
        const auto& prev = lod_levels[lvl - 1];
        auto& curr = lod_levels[lvl];
        curr.clear();
        if (prev.empty()) {
            continue;
        }
        const size_t n_out = (prev.size() + 3u) / 4u;
        curr.resize(n_out);
        for (size_t i = 0; i < n_out; ++i) {
            const size_t base = i * 4u;
            const size_t end = std::min(prev.size(), base + 4u);
            float mn = prev[base].min_val;
            float mx = prev[base].max_val;
            for (size_t j = base + 1; j < end; ++j) {
                mn = std::min(mn, prev[j].min_val);
                mx = std::max(mx, prev[j].max_val);
            }
            curr[i] = WaveformPeakBucket{mn, mx};
        }
    }
}

std::vector<WaveformPeakBucket> WaveformData::queryLod(
    TimecodeMs start_ms,
    TimecodeMs end_ms,
    int width_px
) const {
    if (width_px <= 0 || end_ms <= start_ms) {
        return {};
    }
    const int safe_w = std::clamp(width_px, 1, 8192);
    if (lod_levels[0].empty() || sample_rate <= 0) {
        return getPeaksForRange(start_ms, end_ms, safe_w);
    }

    const double sr = static_cast<double>(sample_rate);
    const double start_sample = (static_cast<double>(std::max<TimecodeMs>(0, start_ms)) * sr) / 1000.0;
    const double end_sample = (static_cast<double>(std::max<TimecodeMs>(0, end_ms)) * sr) / 1000.0;
    const double window_samples = std::max(1.0, end_sample - start_sample);

    // Select coarsest level where buckets_in_window >= safe_w (or level 0 when zoomed in).
    size_t chosen_lvl = 0;
    for (int lvl = static_cast<int>(kLodLevelCount) - 1; lvl >= 0; --lvl) {
        const auto idx = static_cast<size_t>(lvl);
        if (lod_levels[idx].empty()) continue;
        const double spb = static_cast<double>(kLodSamplesPerBucket[idx]);
        if ((window_samples / spb) >= static_cast<double>(safe_w)) {
            chosen_lvl = idx;
            break;
        }
    }

    const auto& src = lod_levels[chosen_lvl];
    const double spb = static_cast<double>(kLodSamplesPerBucket[chosen_lvl]);
    const double b_start = start_sample / spb;
    const double b_end = end_sample / spb;
    const double b_span = std::max(1.0e-6, b_end - b_start);
    const size_t total = src.size();

    std::vector<WaveformPeakBucket> out(static_cast<size_t>(safe_w));
    for (int px = 0; px < safe_w; ++px) {
        const double f0 = b_start + (b_span * static_cast<double>(px)) / static_cast<double>(safe_w);
        const double f1 = b_start + (b_span * static_cast<double>(px + 1)) / static_cast<double>(safe_w);
        const size_t i0 = std::min(total - 1, static_cast<size_t>(std::max(0.0, std::floor(f0))));
        const size_t i1 = std::min(total, std::max(i0 + 1, static_cast<size_t>(std::ceil(f1))));
        float mn = src[i0].min_val;
        float mx = src[i0].max_val;
        for (size_t i = i0 + 1; i < i1; ++i) {
            mn = std::min(mn, src[i].min_val);
            mx = std::max(mx, src[i].max_val);
        }
        out[static_cast<size_t>(px)] = WaveformPeakBucket{mn, mx};
    }
    return out;
}

std::vector<WaveformPeakBucket> WaveformData::getPeaksForRange(
    TimecodeMs start_ms,
    TimecodeMs end_ms,
    int target_bins
) const {
    std::vector<WaveformPeakBucket> out;
    if (target_bins <= 0 || buckets.empty() || buckets_per_second <= 0 || end_ms <= start_ms) {
        return out;
    }

    const int safe_bins = std::clamp(target_bins, 1, 8192);
    out.resize(static_cast<size_t>(safe_bins));

    const double bps = static_cast<double>(buckets_per_second);
    const double start_idx_d = (static_cast<double>(std::max<TimecodeMs>(0, start_ms)) * bps) / 1000.0;
    const double end_idx_d = (static_cast<double>(std::max<TimecodeMs>(0, end_ms)) * bps) / 1000.0;
    const double span = std::max(1.0e-6, end_idx_d - start_idx_d);
    const size_t total = buckets.size();

    for (int b = 0; b < safe_bins; ++b) {
        const double f0 = start_idx_d + (span * static_cast<double>(b)) / static_cast<double>(safe_bins);
        const double f1 = start_idx_d + (span * static_cast<double>(b + 1)) / static_cast<double>(safe_bins);
        const size_t i0 = std::min(total - 1, static_cast<size_t>(std::max(0.0, std::floor(f0))));
        const size_t i1 = std::min(total, std::max(i0 + 1, static_cast<size_t>(std::ceil(f1))));

        float mn = 0.0f;
        float mx = 0.0f;
        bool first = true;
        for (size_t i = i0; i < i1; ++i) {
            if (first) {
                mn = buckets[i].min_val;
                mx = buckets[i].max_val;
                first = false;
            } else {
                mn = std::min(mn, buckets[i].min_val);
                mx = std::max(mx, buckets[i].max_val);
            }
        }
        out[static_cast<size_t>(b)] = WaveformPeakBucket{mn, mx};
    }

    return out;
}

Result<void> WaveformData::saveToCacheFile(const std::filesystem::path& cache_path) const {
    if (cache_path.empty()) {
        return Result<void>::failure(ErrorCode::InvalidArgument, "Waveform cache path is empty");
    }

    std::error_code ec;
    if (cache_path.has_parent_path()) {
        std::filesystem::create_directories(cache_path.parent_path(), ec);
    }

    WaveformCacheHeader hdr;
    hdr.version = kWaveformCacheVersionV2;
    hdr.buckets_per_second = buckets_per_second;
    hdr.sample_rate = sample_rate;
    hdr.duration_ms = duration_ms;
    hdr.bucket_count = static_cast<uint64_t>(buckets.size());

    WaveformLodHeaderV2 lod_hdr;
    for (size_t lvl = 0; lvl < kLodLevelCount; ++lvl) {
        lod_hdr.level_counts[lvl] = static_cast<uint64_t>(lod_levels[lvl].size());
    }

    std::filesystem::path tmp_path = cache_path;
    tmp_path += L".tmp";

    {
        std::ofstream ofs(tmp_path, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return Result<void>::failure(ErrorCode::IoError, "Failed to open waveform cache .tmp file");
        }
        ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
        if (!buckets.empty()) {
            ofs.write(
                reinterpret_cast<const char*>(buckets.data()),
                static_cast<std::streamsize>(buckets.size() * sizeof(WaveformPeakBucket))
            );
        }
        ofs.write(reinterpret_cast<const char*>(&lod_hdr), sizeof(lod_hdr));
        for (size_t lvl = 0; lvl < kLodLevelCount; ++lvl) {
            if (!lod_levels[lvl].empty()) {
                ofs.write(
                    reinterpret_cast<const char*>(lod_levels[lvl].data()),
                    static_cast<std::streamsize>(lod_levels[lvl].size() * sizeof(WaveformPeakBucket))
                );
            }
        }
        ofs.flush();
        if (!ofs) {
            ofs.close();
            std::filesystem::remove(tmp_path, ec);
            return Result<void>::failure(ErrorCode::IoError, "Failed to write waveform cache bytes");
        }
    }

    return PortablePaths::atomicMoveFile(tmp_path, cache_path);
}

Result<WaveformData> WaveformData::loadFromCacheFile(const std::filesystem::path& cache_path) {
    std::ifstream ifs(cache_path, std::ios::binary);
    if (!ifs.is_open()) {
        return Result<WaveformData>::failure(ErrorCode::NotFound, "Waveform cache file not found");
    }

    WaveformCacheHeader hdr{};
    ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!ifs || hdr.magic != kWaveformCacheMagic || hdr.version != kWaveformCacheVersionV2) {
        // Older v1 .wf cache or invalid header -> return ParseError so caller gracefully regenerates .wf2!
        return Result<WaveformData>::failure(ErrorCode::ParseError, "Invalid or legacy waveform cache header");
    }
    if (hdr.buckets_per_second <= 0 || hdr.buckets_per_second > 1000 || hdr.bucket_count > 5000000ULL) {
        return Result<WaveformData>::failure(ErrorCode::ParseError, "Corrupt waveform cache metadata");
    }

    WaveformData data;
    data.buckets_per_second = hdr.buckets_per_second;
    data.sample_rate = hdr.sample_rate;
    data.duration_ms = hdr.duration_ms;
    data.buckets.resize(static_cast<size_t>(hdr.bucket_count));
    if (hdr.bucket_count > 0) {
        ifs.read(
            reinterpret_cast<char*>(data.buckets.data()),
            static_cast<std::streamsize>(data.buckets.size() * sizeof(WaveformPeakBucket))
        );
        if (!ifs) {
            return Result<WaveformData>::failure(ErrorCode::ParseError, "Truncated waveform cache payload");
        }
    }

    WaveformLodHeaderV2 lod_hdr{};
    ifs.read(reinterpret_cast<char*>(&lod_hdr), sizeof(lod_hdr));
    if (!ifs) {
        return Result<WaveformData>::failure(ErrorCode::ParseError, "Truncated waveform LOD header");
    }
    for (size_t lvl = 0; lvl < kLodLevelCount; ++lvl) {
        if (lod_hdr.level_counts[lvl] > 20000000ULL) {
            return Result<WaveformData>::failure(ErrorCode::ParseError, "Corrupt waveform LOD count");
        }
        data.lod_levels[lvl].resize(static_cast<size_t>(lod_hdr.level_counts[lvl]));
        if (lod_hdr.level_counts[lvl] > 0) {
            ifs.read(
                reinterpret_cast<char*>(data.lod_levels[lvl].data()),
                static_cast<std::streamsize>(data.lod_levels[lvl].size() * sizeof(WaveformPeakBucket))
            );
            if (!ifs) {
                return Result<WaveformData>::failure(ErrorCode::ParseError, "Truncated waveform LOD payload");
            }
        }
    }
    return Result<WaveformData>::success(std::move(data));
}

std::string WaveformExtractor::computeCacheKey(const std::filesystem::path& media_path) {
    const std::string utf8 = PortablePaths::wideToUtf8(media_path.wstring());
    uint64_t h = fnv1a64(utf8.data(), utf8.size());
    std::error_code ec;
    if (std::filesystem::exists(media_path, ec) && !ec) {
        const uint64_t fsz = static_cast<uint64_t>(std::filesystem::file_size(media_path, ec));
        if (!ec) {
            h = fnv1a64(&fsz, sizeof(fsz), h);
        }
        const auto mtime = std::filesystem::last_write_time(media_path, ec);
        if (!ec) {
            const auto ticks = mtime.time_since_epoch().count();
            h = fnv1a64(&ticks, sizeof(ticks), h);
        }
    }
    char buf[24] = {};
    std::snprintf(buf, sizeof(buf), "%016llx", static_cast<unsigned long long>(h));
    return std::string(buf);
}

std::filesystem::path WaveformExtractor::cacheFilePath(
    const std::filesystem::path& cache_dir,
    const std::filesystem::path& media_path,
    int buckets_per_second
) {
    const std::string key = computeCacheKey(media_path) + "_" + std::to_string(std::max(1, buckets_per_second)) + ".wf2";
    return cache_dir / L"waveforms" / PortablePaths::utf8ToWide(key);
}

WaveformData WaveformExtractor::extractFromPcmBuffer(
    const float* interleaved_samples,
    size_t frame_count,
    int channels,
    int sample_rate,
    int buckets_per_second
) {
    WaveformData out;
    out.buckets_per_second = std::clamp(buckets_per_second, 1, 200);
    out.sample_rate = std::max(8000, sample_rate);
    if (interleaved_samples == nullptr || frame_count == 0 || channels <= 0) {
        return out;
    }

    out.duration_ms = static_cast<TimecodeMs>(
        std::llround((static_cast<double>(frame_count) * 1000.0) / static_cast<double>(out.sample_rate))
    );

    const double frames_per_bucket = std::max(1.0, static_cast<double>(out.sample_rate) / static_cast<double>(out.buckets_per_second));
    const size_t total_buckets = std::max<size_t>(
        1,
        static_cast<size_t>(std::ceil(static_cast<double>(frame_count) / frames_per_bucket))
    );
    out.buckets.resize(total_buckets);
    std::vector<bool> initialized(total_buckets, false);

    constexpr size_t kLod0Spb = static_cast<size_t>(WaveformData::kLodSamplesPerBucket[0]);
    const size_t lod0_count = std::max<size_t>(1, (frame_count + kLod0Spb - 1u) / kLod0Spb);
    out.lod_levels[0].resize(lod0_count);
    std::vector<bool> lod0_init(lod0_count, false);

    for (size_t f = 0; f < frame_count; ++f) {
        float mono = 0.0f;
        for (int c = 0; c < channels; ++c) {
            mono += interleaved_samples[f * static_cast<size_t>(channels) + static_cast<size_t>(c)];
        }
        mono /= static_cast<float>(channels);

        const size_t b_idx = std::min(total_buckets - 1, static_cast<size_t>(static_cast<double>(f) / frames_per_bucket));
        if (!initialized[b_idx]) {
            out.buckets[b_idx].min_val = mono;
            out.buckets[b_idx].max_val = mono;
            initialized[b_idx] = true;
        } else {
            out.buckets[b_idx].min_val = std::min(out.buckets[b_idx].min_val, mono);
            out.buckets[b_idx].max_val = std::max(out.buckets[b_idx].max_val, mono);
        }

        const size_t l0_idx = std::min(lod0_count - 1, f / kLod0Spb);
        if (!lod0_init[l0_idx]) {
            out.lod_levels[0][l0_idx] = WaveformPeakBucket{mono, mono};
            lod0_init[l0_idx] = true;
        } else {
            out.lod_levels[0][l0_idx].min_val = std::min(out.lod_levels[0][l0_idx].min_val, mono);
            out.lod_levels[0][l0_idx].max_val = std::max(out.lod_levels[0][l0_idx].max_val, mono);
        }
    }
    out.buildLodPyramidFromLevel0();
    return out;
}

Result<WaveformData> WaveformExtractor::extractFromFile(
    const std::filesystem::path& media_path,
    const std::filesystem::path& cache_dir,
    int buckets_per_second,
    const std::atomic<bool>* cancel_token,
    const std::function<void(float)>& progress_cb
) {
    if (media_path.empty()) {
        return Result<WaveformData>::failure(ErrorCode::InvalidArgument, "Media path is empty");
    }

    const int safe_bps = std::clamp(buckets_per_second, 1, 200);
    std::filesystem::path cache_p;
    if (!cache_dir.empty()) {
        cache_p = cacheFilePath(cache_dir, media_path, safe_bps);
        if (auto cached = WaveformData::loadFromCacheFile(cache_p); cached.ok()) {
            if (progress_cb) progress_cb(1.0f);
            return cached;
        }
    }

    const std::string utf8_path = PortablePaths::wideToUtf8(media_path.wstring());
    AVFormatContext* raw_fmt = nullptr;
    if (avformat_open_input(&raw_fmt, utf8_path.c_str(), nullptr, nullptr) < 0 || raw_fmt == nullptr) {
        return Result<WaveformData>::failure(ErrorCode::IoError, "Failed to open media for waveform extraction");
    }
    AvFormatPtr fmt(raw_fmt);

    if (avformat_find_stream_info(fmt.get(), nullptr) < 0) {
        return Result<WaveformData>::failure(ErrorCode::ParseError, "Failed to read stream info for waveform");
    }

    const int stream_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
    if (stream_idx < 0) {
        // Video-only file: return empty WaveformData cleanly.
        WaveformData empty_wf;
        empty_wf.buckets_per_second = safe_bps;
        if (fmt->duration > 0) {
            empty_wf.duration_ms = static_cast<TimecodeMs>((fmt->duration * 1000LL) / AV_TIME_BASE);
        }
        if (progress_cb) progress_cb(1.0f);
        return Result<WaveformData>::success(std::move(empty_wf));
    }

    AVStream* stream = fmt->streams[stream_idx];
    const AVCodec* decoder = avcodec_find_decoder(stream->codecpar->codec_id);
    if (decoder == nullptr) {
        return Result<WaveformData>::failure(ErrorCode::ParseError, "Unsupported audio codec for waveform");
    }

    AvCodecCtxPtr dec_ctx(avcodec_alloc_context3(decoder));
    if (!dec_ctx || avcodec_parameters_to_context(dec_ctx.get(), stream->codecpar) < 0 ||
        avcodec_open2(dec_ctx.get(), decoder, nullptr) < 0) {
        return Result<WaveformData>::failure(ErrorCode::InternalError, "Failed to initialize audio decoder for waveform");
    }

    const int out_rate = (dec_ctx->sample_rate > 0) ? dec_ctx->sample_rate : 48000;
    AVChannelLayout out_layout{};
    av_channel_layout_default(&out_layout, 1); // Mono float32 for minimal RAM footprint

    AVChannelLayout in_layout{};
    if (dec_ctx->ch_layout.nb_channels > 0) {
        av_channel_layout_copy(&in_layout, &dec_ctx->ch_layout);
    } else {
        av_channel_layout_default(&in_layout, 2);
    }

    SwrContext* raw_swr = nullptr;
    const int swr_rc = swr_alloc_set_opts2(
        &raw_swr,
        &out_layout,
        AV_SAMPLE_FMT_FLT,
        out_rate,
        &in_layout,
        dec_ctx->sample_fmt,
        out_rate,
        0,
        nullptr
    );
    av_channel_layout_uninit(&out_layout);
    av_channel_layout_uninit(&in_layout);

    if (swr_rc < 0 || raw_swr == nullptr || swr_init(raw_swr) < 0) {
        if (raw_swr) swr_free(&raw_swr);
        return Result<WaveformData>::failure(ErrorCode::InternalError, "Failed to initialize SwrContext for waveform");
    }
    SwrCtxPtr swr(raw_swr);

    WaveformData wf;
    wf.buckets_per_second = safe_bps;
    wf.sample_rate = out_rate;
    const double frames_per_bucket = std::max(1.0, static_cast<double>(out_rate) / static_cast<double>(safe_bps));

    const double est_duration_sec = (fmt->duration > 0)
        ? (static_cast<double>(fmt->duration) / static_cast<double>(AV_TIME_BASE))
        : 0.0;
    if (est_duration_sec > 0.0) {
        wf.buckets.reserve(static_cast<size_t>(std::ceil(est_duration_sec * static_cast<double>(safe_bps))) + 16u);
    }

    AvPacketPtr pkt(av_packet_alloc());
    AvFramePtr frame(av_frame_alloc());
    std::vector<float> scratch(4096, 0.0f);

    uint64_t total_samples = 0;
    bool cur_has_sample = false;
    size_t cur_bucket_idx = 0;
    WaveformPeakBucket cur_bucket{0.0f, 0.0f};

    constexpr uint64_t kLod0Spb = static_cast<uint64_t>(WaveformData::kLodSamplesPerBucket[0]);
    bool cur_lod0_has = false;
    size_t cur_lod0_idx = 0;
    WaveformPeakBucket cur_lod0{0.0f, 0.0f};

    auto pushMonoSamples = [&](const float* data, int count) {
        for (int i = 0; i < count; ++i) {
            const size_t b_idx = static_cast<size_t>(static_cast<double>(total_samples) / frames_per_bucket);
            if (!cur_has_sample) {
                cur_bucket_idx = b_idx;
                cur_bucket = WaveformPeakBucket{data[i], data[i]};
                cur_has_sample = true;
            } else if (b_idx == cur_bucket_idx) {
                cur_bucket.min_val = std::min(cur_bucket.min_val, data[i]);
                cur_bucket.max_val = std::max(cur_bucket.max_val, data[i]);
            } else {
                while (wf.buckets.size() < cur_bucket_idx) {
                    wf.buckets.push_back(WaveformPeakBucket{0.0f, 0.0f});
                }
                wf.buckets.push_back(cur_bucket);
                cur_bucket_idx = b_idx;
                cur_bucket = WaveformPeakBucket{data[i], data[i]};
            }

            const size_t l0_idx = static_cast<size_t>(total_samples / kLod0Spb);
            if (!cur_lod0_has) {
                cur_lod0_idx = l0_idx;
                cur_lod0 = WaveformPeakBucket{data[i], data[i]};
                cur_lod0_has = true;
            } else if (l0_idx == cur_lod0_idx) {
                cur_lod0.min_val = std::min(cur_lod0.min_val, data[i]);
                cur_lod0.max_val = std::max(cur_lod0.max_val, data[i]);
            } else {
                while (wf.lod_levels[0].size() < cur_lod0_idx) {
                    wf.lod_levels[0].push_back(WaveformPeakBucket{0.0f, 0.0f});
                }
                wf.lod_levels[0].push_back(cur_lod0);
                cur_lod0_idx = l0_idx;
                cur_lod0 = WaveformPeakBucket{data[i], data[i]};
            }
            ++total_samples;
        }
    };

    while (av_read_frame(fmt.get(), pkt.get()) >= 0) {
        if (cancel_token != nullptr && cancel_token->load(std::memory_order_acquire)) {
            av_packet_unref(pkt.get());
            return Result<WaveformData>::failure(ErrorCode::InternalError, "Waveform extraction canceled");
        }
        if (pkt->stream_index != stream_idx) {
            av_packet_unref(pkt.get());
            continue;
        }

        if (avcodec_send_packet(dec_ctx.get(), pkt.get()) >= 0) {
            while (avcodec_receive_frame(dec_ctx.get(), frame.get()) >= 0) {
                const int max_out = static_cast<int>(av_rescale_rnd(
                    swr_get_delay(swr.get(), out_rate) + frame->nb_samples,
                    out_rate,
                    out_rate,
                    AV_ROUND_UP
                ));
                if (max_out > static_cast<int>(scratch.size())) {
                    scratch.resize(static_cast<size_t>(max_out));
                }
                uint8_t* out_planes[1] = {reinterpret_cast<uint8_t*>(scratch.data())};
                const int converted = swr_convert(
                    swr.get(),
                    out_planes,
                    max_out,
                    const_cast<const uint8_t**>(frame->extended_data),
                    frame->nb_samples
                );
                if (converted > 0) {
                    pushMonoSamples(scratch.data(), converted);
                }
                av_frame_unref(frame.get());
            }
        }
        av_packet_unref(pkt.get());

        if (progress_cb && est_duration_sec > 0.0) {
            const double sec = static_cast<double>(total_samples) / static_cast<double>(out_rate);
            progress_cb(static_cast<float>(std::clamp(sec / est_duration_sec, 0.0, 0.99)));
        }
    }

    if (cur_has_sample) {
        while (wf.buckets.size() < cur_bucket_idx) {
            wf.buckets.push_back(WaveformPeakBucket{0.0f, 0.0f});
        }
        wf.buckets.push_back(cur_bucket);
    }
    if (cur_lod0_has) {
        while (wf.lod_levels[0].size() < cur_lod0_idx) {
            wf.lod_levels[0].push_back(WaveformPeakBucket{0.0f, 0.0f});
        }
        wf.lod_levels[0].push_back(cur_lod0);
    }
    wf.buildLodPyramidFromLevel0();

    wf.duration_ms = static_cast<TimecodeMs>(
        std::llround((static_cast<double>(total_samples) * 1000.0) / static_cast<double>(out_rate))
    );
    if (!cache_p.empty()) {
        (void)wf.saveToCacheFile(cache_p);
    }
    if (progress_cb) {
        progress_cb(1.0f);
    }
    return Result<WaveformData>::success(std::move(wf));
}

void WaveformExtractor::AsyncJob::start(
    const std::filesystem::path& media_path,
    const std::filesystem::path& cache_dir,
    int buckets_per_second,
    std::function<void(Result<WaveformData>)> on_complete
) {
    cancelAndJoin();
    cancel_.store(false, std::memory_order_release);
    done_.store(false, std::memory_order_release);
    progress_.store(0.0f, std::memory_order_release);

    worker_ = std::jthread([this, media_path, cache_dir, buckets_per_second, cb = std::move(on_complete)]() {
        auto res = WaveformExtractor::extractFromFile(
            media_path,
            cache_dir,
            buckets_per_second,
            &cancel_,
            [this](float p) { progress_.store(p, std::memory_order_release); }
        );
        done_.store(true, std::memory_order_release);
        if (cb) {
            cb(std::move(res));
        }
    });
}

void WaveformExtractor::AsyncJob::cancelAndJoin() {
    cancel_.store(true, std::memory_order_release);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void AudioDuckingProcessor::mixWithAutoDucking(
    const float* video_bed_stereo,
    const float* music_stereo,
    const float* voice_over_stereo,
    size_t frame_count,
    int sample_rate,
    const timeline::AudioDuckingConfig& raw_config,
    std::vector<float>& out_mixed_stereo,
    std::vector<float>* out_music_gain_envelope
) {
    out_mixed_stereo.assign(frame_count * 2u, 0.0f);
    if (out_music_gain_envelope != nullptr) {
        out_music_gain_envelope->assign(frame_count, 1.0f);
    }
    if (frame_count == 0) {
        return;
    }

    timeline::AudioDuckingConfig cfg = raw_config;
    cfg.clamp();

    const double sr = static_cast<double>(std::max(8000, sample_rate));
    const float threshold_lin = std::pow(10.0f, cfg.voice_threshold_db / 20.0f);
    const float music_duck_lin = std::pow(10.0f, cfg.duck_db / 20.0f);
    const float video_duck_lin = std::pow(10.0f, cfg.video_bed_duck_db / 20.0f);

    // 3 time-constants so exponential attack/release reaches ~95% of target within attack_ms / release_ms.
    const float alpha_attack = static_cast<float>(
        1.0 - std::exp(-3.0 / std::max(1.0, sr * (static_cast<double>(cfg.attack_ms) / 1000.0)))
    );
    const float alpha_release = static_cast<float>(
        1.0 - std::exp(-3.0 / std::max(1.0, sr * (static_cast<double>(cfg.release_ms) / 1000.0)))
    );
    // Fast 10ms RMS/peak follower on voice-over so zero-crossings do not cause gain chatter.
    const float vo_env_attack = static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, sr * 0.003)));
    const float vo_env_release = static_cast<float>(1.0 - std::exp(-1.0 / std::max(1.0, sr * 0.025)));

    float vo_env = 0.0f;
    float music_gain = 1.0f;
    float video_gain = 1.0f;

    for (size_t i = 0; i < frame_count; ++i) {
        const size_t idx = i * 2u;
        const float vl = video_bed_stereo ? video_bed_stereo[idx + 0u] : 0.0f;
        const float vr = video_bed_stereo ? video_bed_stereo[idx + 1u] : 0.0f;
        const float ml = music_stereo ? music_stereo[idx + 0u] : 0.0f;
        const float mr = music_stereo ? music_stereo[idx + 1u] : 0.0f;
        const float ol = voice_over_stereo ? voice_over_stereo[idx + 0u] : 0.0f;
        const float or_s = voice_over_stereo ? voice_over_stereo[idx + 1u] : 0.0f;

        if (cfg.enabled && voice_over_stereo != nullptr) {
            const float vo_peak = std::max(std::abs(ol), std::abs(or_s));
            const float vo_alpha = (vo_peak > vo_env) ? vo_env_attack : vo_env_release;
            vo_env += vo_alpha * (vo_peak - vo_env);

            const bool voice_active = (vo_env >= threshold_lin);
            const float target_music = voice_active ? music_duck_lin : 1.0f;
            const float target_video = voice_active ? video_duck_lin : 1.0f;

            const float m_alpha = (target_music < music_gain) ? alpha_attack : alpha_release;
            const float v_alpha = (target_video < video_gain) ? alpha_attack : alpha_release;
            music_gain += m_alpha * (target_music - music_gain);
            video_gain += v_alpha * (target_video - video_gain);
        } else {
            music_gain = 1.0f;
            video_gain = 1.0f;
        }

        if (out_music_gain_envelope != nullptr) {
            (*out_music_gain_envelope)[i] = music_gain;
        }

        const float mix_l = vl * video_gain + ml * music_gain + ol;
        const float mix_r = vr * video_gain + mr * music_gain + or_s;
        // Zero-click tanh soft-clipping mastering safety (strictly within [-1.0, 1.0]).
        out_mixed_stereo[idx + 0u] = std::tanh(mix_l);
        out_mixed_stereo[idx + 1u] = std::tanh(mix_r);
    }
}

} // namespace replaylark::media
