#include "media/ThumbnailStripGen.hpp"

#include "core/Logger.hpp"
#include "core/PortablePaths.hpp"
#include "media/FfmpegRaii.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>

namespace replaylark::media {

namespace {

constexpr uint32_t kThumbMagic = 0x524C544Du; // "RLTM"

struct ThumbHeader {
    uint32_t magic = kThumbMagic;
    int32_t width = ThumbnailStripGen::kThumbWidth;
    int32_t height = ThumbnailStripGen::kThumbHeight;
    int64_t time_ms = 0;
};

} // namespace

ThumbnailStripGen::~ThumbnailStripGen() {
    cancel();
}

void ThumbnailStripGen::cancel() {
    generation_.fetch_add(1, std::memory_order_acq_rel);
    if (worker_.joinable()) {
        worker_.request_stop();
        {
            std::lock_guard<std::mutex> lock(mutex_);
            has_pending_job_ = false;
            ready_thumbs_.clear();
        }
        cv_.notify_all();
        worker_.join();
    }
    busy_.store(false, std::memory_order_release);
    idle_cv_.notify_all();
}

void ThumbnailStripGen::requestThumbnails(
    const std::filesystem::path& video_path,
    const std::filesystem::path& cache_root,
    const std::vector<TimecodeMs>& timestamps_ms
) {
    if (video_path.empty() || timestamps_ms.empty()) {
        return;
    }

    const uint64_t gen = generation_.fetch_add(1, std::memory_order_acq_rel) + 1;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        ready_thumbs_.clear();
        pending_job_.generation = gen;
        pending_job_.video_path = video_path;
        pending_job_.cache_root = cache_root;
        pending_job_.timestamps_ms = timestamps_ms;
        has_pending_job_ = true;
        busy_.store(true, std::memory_order_release);
    }

    if (!worker_.joinable()) {
        worker_ = std::jthread([this](std::stop_token st) {
            workerLoop(std::move(st));
        });
    }
    cv_.notify_one();
}

std::vector<ThumbnailImage> ThumbnailStripGen::popReadyThumbnails() {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<ThumbnailImage> out;
    out.swap(ready_thumbs_);
    return out;
}

bool ThumbnailStripGen::waitForIdle(int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    return idle_cv_.wait_for(lock, std::chrono::milliseconds(timeout_ms), [&]() {
        return !has_pending_job_ && !busy_.load(std::memory_order_acquire);
    });
}

bool ThumbnailStripGen::loadCachedThumb(const std::filesystem::path& file, ThumbnailImage& out) {
    std::error_code ec;
    if (!std::filesystem::exists(file, ec) || ec) {
        return false;
    }
    std::ifstream ifs(file, std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    ThumbHeader hdr{};
    ifs.read(reinterpret_cast<char*>(&hdr), sizeof(hdr));
    if (!ifs || hdr.magic != kThumbMagic || hdr.width <= 0 || hdr.height <= 0 ||
        hdr.width > 1024 || hdr.height > 1024) {
        return false;
    }

    const size_t expected_bytes = static_cast<size_t>(hdr.width) * static_cast<size_t>(hdr.height) * 4u;
    out.width = hdr.width;
    out.height = hdr.height;
    out.time_ms = hdr.time_ms;
    out.cache_file = file;
    out.rgba_pixels.resize(expected_bytes);
    ifs.read(reinterpret_cast<char*>(out.rgba_pixels.data()), static_cast<std::streamsize>(expected_bytes));
    return static_cast<bool>(ifs);
}

void ThumbnailStripGen::saveCachedThumbAtomic(const std::filesystem::path& file, const ThumbnailImage& img) {
    std::error_code ec;
    if (file.has_parent_path()) {
        std::filesystem::create_directories(file.parent_path(), ec);
    }

    std::filesystem::path tmp = file;
    tmp += L".tmp." + std::to_wstring(::GetCurrentProcessId());

    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return;
        }
        ThumbHeader hdr{};
        hdr.magic = kThumbMagic;
        hdr.width = img.width;
        hdr.height = img.height;
        hdr.time_ms = img.time_ms;
        ofs.write(reinterpret_cast<const char*>(&hdr), sizeof(hdr));
        ofs.write(
            reinterpret_cast<const char*>(img.rgba_pixels.data()),
            static_cast<std::streamsize>(img.rgba_pixels.size())
        );
        ofs.flush();
        if (!ofs) {
            ofs.close();
            std::filesystem::remove(tmp, ec);
            return;
        }
    }

    if (!PortablePaths::atomicMoveFile(tmp, file).ok()) {
        std::filesystem::remove(tmp, ec);
    }
}

void ThumbnailStripGen::workerLoop(std::stop_token stop_token) {
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    while (!stop_token.stop_requested()) {
        Job job;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, stop_token, [&]() { return has_pending_job_; });
            if (stop_token.stop_requested()) {
                break;
            }
            job = std::move(pending_job_);
            has_pending_job_ = false;
            busy_.store(true, std::memory_order_release);
        }

        processJob(job, stop_token);

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!has_pending_job_) {
                busy_.store(false, std::memory_order_release);
            }
        }
        idle_cv_.notify_all();
    }
}

void ThumbnailStripGen::processJob(const Job& job, std::stop_token stop_token) {
    auto isObsolete = [&]() {
        return stop_token.stop_requested() ||
               generation_.load(std::memory_order_acquire) != job.generation;
    };

    const std::string file_hash = PortablePaths::computeFastFileHashHex(job.video_path);
    const std::filesystem::path thumbs_dir = job.cache_root / L"thumbs";

    // Open media lazily only if at least one thumbnail misses the disk cache.
    AvFormatPtr fmt;
    AvCodecCtxPtr dec_ctx;
    SwsCtxPtr sws_ctx;
    AvPacketPtr pkt;
    AvFramePtr frame;
    int video_idx = -1;
    AVRational time_base{1, 1000};
    int64_t base_pts = 0;
    AVPixelFormat sws_fmt = AV_PIX_FMT_NONE;
    int sws_w = 0;
    int sws_h = 0;

    auto ensureDecoderOpen = [&]() -> bool {
        if (fmt && dec_ctx) {
            return true;
        }
        auto fmt_res = openInputFormat(job.video_path);
        if (!fmt_res.ok()) {
            return false;
        }
        fmt = std::move(fmt_res.value());
        video_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
        if (video_idx < 0 || fmt->streams[video_idx] == nullptr) {
            return false;
        }
        const AVStream* vs = fmt->streams[video_idx];
        time_base = vs->time_base;
        base_pts = (vs->start_time != AV_NOPTS_VALUE) ? vs->start_time : 0;

        const AVCodec* dec = avcodec_find_decoder(vs->codecpar->codec_id);
        if (dec == nullptr) {
            return false;
        }
        dec_ctx.reset(avcodec_alloc_context3(dec));
        if (!dec_ctx || avcodec_parameters_to_context(dec_ctx.get(), vs->codecpar) < 0) {
            return false;
        }
        dec_ctx->thread_count = 2;
        if (avcodec_open2(dec_ctx.get(), dec, nullptr) < 0) {
            return false;
        }
        pkt = makeAvPacket();
        frame = makeAvFrame();
        return pkt && frame;
    };

    for (TimecodeMs ts_ms : job.timestamps_ms) {
        if (isObsolete()) {
            return;
        }

        const TimecodeMs clamped_ms = std::max<TimecodeMs>(0, ts_ms);
        const std::filesystem::path cache_file =
            thumbs_dir / PortablePaths::utf8ToWide(file_hash + "_" + std::to_string(clamped_ms) + ".tmb");

        ThumbnailImage cached;
        if (loadCachedThumb(cache_file, cached)) {
            std::lock_guard<std::mutex> lock(mutex_);
            if (generation_.load(std::memory_order_acquire) == job.generation) {
                ready_thumbs_.push_back(std::move(cached));
            }
            continue;
        }

        if (!ensureDecoderOpen()) {
            return;
        }

        const int64_t seek_pts = base_pts + timeMsToPts(clamped_ms, time_base);
        (void)av_seek_frame(fmt.get(), video_idx, seek_pts, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(dec_ctx.get());

        bool got_frame = false;
        bool sent_eof = false;
        while (!isObsolete() && !got_frame) {
            if (!sent_eof) {
                const int r = av_read_frame(fmt.get(), pkt.get());
                if (r == AVERROR_EOF || r < 0) {
                    sent_eof = true;
                    (void)avcodec_send_packet(dec_ctx.get(), nullptr);
                } else if (pkt->stream_index != video_idx) {
                    av_packet_unref(pkt.get());
                    continue;
                } else {
                    (void)avcodec_send_packet(dec_ctx.get(), pkt.get());
                    av_packet_unref(pkt.get());
                }
            }

            const int rf = avcodec_receive_frame(dec_ctx.get(), frame.get());
            if (rf == 0) {
                got_frame = true;
                break;
            }
            if (rf == AVERROR_EOF) {
                break;
            }
        }

        if (!got_frame || isObsolete()) {
            continue;
        }

        const auto cur_fmt = static_cast<AVPixelFormat>(frame->format);
        if (!sws_ctx || sws_fmt != cur_fmt || sws_w != frame->width || sws_h != frame->height) {
            SwsContext* raw_sws = sws_getContext(
                frame->width,
                frame->height,
                cur_fmt,
                kThumbWidth,
                kThumbHeight,
                AV_PIX_FMT_RGBA,
                SWS_BILINEAR,
                nullptr,
                nullptr,
                nullptr
            );
            if (raw_sws == nullptr) {
                av_frame_unref(frame.get());
                continue;
            }
            sws_ctx.reset(raw_sws);
            sws_fmt = cur_fmt;
            sws_w = frame->width;
            sws_h = frame->height;
        }

        ThumbnailImage img;
        img.time_ms = clamped_ms;
        img.width = kThumbWidth;
        img.height = kThumbHeight;
        img.cache_file = cache_file;
        img.rgba_pixels.resize(static_cast<size_t>(kThumbWidth) * static_cast<size_t>(kThumbHeight) * 4u);

        uint8_t* dst_data[4] = {img.rgba_pixels.data(), nullptr, nullptr, nullptr};
        int dst_linesize[4] = {kThumbWidth * 4, 0, 0, 0};
        sws_scale(
            sws_ctx.get(),
            frame->data,
            frame->linesize,
            0,
            frame->height,
            dst_data,
            dst_linesize
        );
        av_frame_unref(frame.get());

        saveCachedThumbAtomic(cache_file, img);

        std::lock_guard<std::mutex> lock(mutex_);
        if (generation_.load(std::memory_order_acquire) == job.generation) {
            ready_thumbs_.push_back(std::move(img));
        }
    }
}

} // namespace replaylark::media
