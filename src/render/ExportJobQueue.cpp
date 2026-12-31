#include "render/ExportJobQueue.hpp"
#include "media/AudioMasterBus.hpp"
#include "core/PortablePaths.hpp"
#include "render/GlContextManager.hpp"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <iomanip>
#include <sstream>

namespace replaylark::render {

namespace {

uint64_t nextJobCounter() noexcept {
    static std::atomic<uint64_t> counter{1};
    return counter.fetch_add(1, std::memory_order_relaxed);
}

std::string formatClipFilename(size_t index_1based, const std::string& label, const std::string& ext) {
    std::ostringstream oss;
    oss << std::setw(2) << std::setfill('0') << index_1based << "_"
        << (label.empty() ? "clip" : label) << ext;
    return PortablePaths::sanitizeNtfsFilenameUtf8(oss.str());
}

Result<ExportProgress> renderSequenceSpanToFile(
    const timeline::SequenceModel& sequence,
    TimecodeMs span_start_ms,
    TimecodeMs span_end_ms,
    const OffscreenRenderContext& render_ctx,
    const VideoEncoderConfig& enc_cfg,
    const std::function<void(TimecodeMs, size_t, std::vector<float>&)>& synthetic_audio_provider,
    OffscreenRenderer& renderer,
    const std::string& job_id,
    std::stop_token stop_token,
    const std::function<void(const ExportProgress&)>& on_progress
) {
    ExportProgress prog;
    prog.job_id = job_id;
    prog.status = ExportJobStatus::Running;

    const auto start_wall = std::chrono::steady_clock::now();
    const double fps = static_cast<double>(std::max(1, enc_cfg.fps_num)) /
        static_cast<double>(std::max(1, enc_cfg.fps_den));
    const TimecodeMs span_dur_ms = std::max<TimecodeMs>(0, span_end_ms - span_start_ms);
    const int64_t total_frames = std::max<int64_t>(
        1,
        static_cast<int64_t>(std::ceil((static_cast<double>(span_dur_ms) / 1000.0) * fps))
    );
    prog.total_frames = total_frames;

    VideoEncoder encoder;
    const auto open_res = encoder.open(enc_cfg);
    if (!open_res) {
        prog.status = ExportJobStatus::Failed;
        prog.error_message = open_res.error().message;
        return Result<ExportProgress>::failure(open_res.error().code, open_res.error().message);
    }

    prog.active_encoder = encoder.activeVideoEncoderName();

    std::vector<uint8_t> rgba_frame;
    std::vector<float> audio_chunk;
    media::AudioMasterBus export_master_bus;
    int64_t total_audio_samples_emitted = 0;

    for (int64_t frame_idx = 0; frame_idx < total_frames; ++frame_idx) {
        if (stop_token.stop_requested()) {
            encoder.abort();
            prog.status = ExportJobStatus::Cancelled;
            prog.error_message = "Export cancelled by user";
            if (on_progress) {
                on_progress(prog);
            }
            return Result<ExportProgress>::success(std::move(prog));
        }

        const TimecodeMs t_ms = span_start_ms +
            static_cast<TimecodeMs>(std::llround((static_cast<double>(frame_idx) * 1000.0) / fps));

        const auto frame_res = renderer.renderFrameRgba(sequence, t_ms, render_ctx, rgba_frame);
        if (!frame_res) {
            encoder.abort();
            return Result<ExportProgress>::failure(
                frame_res.error().code,
                frame_res.error().message
            );
        }

        const auto push_v = encoder.pushVideoFrameRgba(
            rgba_frame.data(),
            enc_cfg.width * 4,
            frame_idx
        );
        if (!push_v) {
            encoder.abort();
            return Result<ExportProgress>::failure(push_v.error().code, push_v.error().message);
        }

        if (enc_cfg.include_audio) {
            const int64_t target_audio_total = static_cast<int64_t>(std::llround(
                (static_cast<double>(frame_idx + 1) / fps) *
                static_cast<double>(enc_cfg.audio_sample_rate)
            ));
            const int64_t need_samples = std::max<int64_t>(0, target_audio_total - total_audio_samples_emitted);
            if (need_samples > 0) {
                const size_t n_frames = static_cast<size_t>(need_samples);
                if (synthetic_audio_provider) {
                    synthetic_audio_provider(t_ms, n_frames, audio_chunk);
                    if (audio_chunk.size() < n_frames * 2u) {
                        audio_chunk.resize(n_frames * 2u, 0.0f);
                    }
                    export_master_bus.applyMasterLimiter(
                        audio_chunk.data(),
                        n_frames,
                        enc_cfg.audio_sample_rate
                    );
                } else {
                    audio_chunk.assign(n_frames * 2u, 0.0f);
                    export_master_bus.mixBlock(
                        sequence,
                        t_ms,
                        n_frames,
                        enc_cfg.audio_sample_rate,
                        nullptr,
                        audio_chunk.data()
                    );
                }

                const auto push_a = encoder.pushAudioSamples(audio_chunk.data(), n_frames);
                if (!push_a) {
                    encoder.abort();
                    return Result<ExportProgress>::failure(push_a.error().code, push_a.error().message);
                }
                total_audio_samples_emitted += need_samples;
            }
        }

        const auto elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - start_wall
        ).count();
        prog.current_frame = frame_idx + 1;
        prog.progress = static_cast<float>(prog.current_frame) / static_cast<float>(total_frames);
        prog.elapsed_ms = elapsed_ms;
        if (prog.current_frame > 0 && prog.current_frame < total_frames) {
            const double ms_per_frame = static_cast<double>(elapsed_ms) /
                static_cast<double>(prog.current_frame);
            prog.eta_ms = static_cast<int64_t>(
                std::llround(ms_per_frame * static_cast<double>(total_frames - prog.current_frame))
            );
        } else {
            prog.eta_ms = 0;
        }

        if (on_progress) {
            on_progress(prog);
        }
    }

    const auto fin_res = encoder.finalize();
    if (!fin_res) {
        return Result<ExportProgress>::failure(fin_res.error().code, fin_res.error().message);
    }

    prog.status = ExportJobStatus::Completed;
    prog.progress = 1.0f;
    prog.eta_ms = 0;
    prog.output_files.push_back(encoder.outputPath());
    if (on_progress) {
        on_progress(prog);
    }

    return Result<ExportProgress>::success(std::move(prog));
}

} // namespace

ExportJobQueue::ExportJobQueue() {
    worker_ = std::jthread([this](std::stop_token st) { workerLoop(st); });
}

ExportJobQueue::~ExportJobQueue() noexcept {
    shutdown();
}

void ExportJobQueue::shutdown() noexcept {
    cancelActiveJob();
    if (worker_.joinable()) {
        worker_.request_stop();
        cv_.notify_all();
        worker_.join();
    }
}

std::string ExportJobQueue::enqueueJob(ExportJobRequest request) {
    if (request.job_id.empty()) {
        request.job_id = "export_" + std::to_string(nextJobCounter());
    }
    const std::string id = request.job_id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        pending_jobs_.push(std::move(request));
    }
    cv_.notify_one();
    return id;
}

void ExportJobQueue::cancelActiveJob() {
    std::lock_guard<std::mutex> lock(mutex_);
    active_job_stop_.request_stop();
}

ExportProgress ExportJobQueue::latestProgress() const {
    std::lock_guard<std::mutex> lock(mutex_);
    return latest_progress_;
}

void ExportJobQueue::updateProgress(const ExportProgress& progress) {
    std::lock_guard<std::mutex> lock(mutex_);
    latest_progress_ = progress;
}

uint64_t ExportJobQueue::estimateRequiredBytes(const ExportJobRequest& request) noexcept {
    if (request.type == ExportJobType::StaticFrame) {
        // Conservative uncompressed RGBA upper bound (PNG/JPG will be much smaller).
        return static_cast<uint64_t>(std::max(1, request.encoder_config.width)) *
               static_cast<uint64_t>(std::max(1, request.encoder_config.height)) * 4ULL;
    }

    const double dur_sec = std::max(
        1.0,
        static_cast<double>(request.sequence.totalDurationMs()) / 1000.0
    );
    const double total_bps = static_cast<double>(
        std::max<int64_t>(500000, request.encoder_config.video_bitrate_bps) +
        (request.encoder_config.include_audio ? request.encoder_config.audio_bitrate_bps : 0)
    );
    return static_cast<uint64_t>(std::ceil((total_bps / 8.0) * dur_sec));
}

Result<ExportProgress> ExportJobQueue::executeJobOnCurrentContext(
    const ExportJobRequest& request,
    ShaderLibrary& shaders,
    std::stop_token stop_token,
    const std::function<void(const ExportProgress&)>& on_progress
) {
    if (request.output_path.empty()) {
        return Result<ExportProgress>::failure(ErrorCode::InvalidArgument, "Export output path is empty");
    }

    // Pre-flight free disk space check (PortablePaths::checkFreeDiskBytes enforces 1.5x margin).
    const std::filesystem::path probe_dir = (request.type == ExportJobType::GenerateCutClips)
        ? request.output_path
        : (request.output_path.has_parent_path() ? request.output_path.parent_path() : std::filesystem::current_path());
    std::error_code ec;
    std::filesystem::create_directories(probe_dir, ec);

    const uint64_t est_bytes = estimateRequiredBytes(request);
    const auto disk_res = PortablePaths::checkFreeDiskBytes(probe_dir, est_bytes);
    if (!disk_res) {
        return Result<ExportProgress>::failure(disk_res.error().code, disk_res.error().message);
    }
    if (!disk_res.value()) {
        return Result<ExportProgress>::failure(
            ErrorCode::OutOfDiskSpace,
            "Insufficient free disk space (requires >= 1.5x estimated output size)"
        );
    }

    const int target_w = request.encoder_config.width > 0 ? request.encoder_config.width : 1920;
    const int target_h = request.encoder_config.height > 0 ? request.encoder_config.height : 1080;

    OffscreenRenderer renderer;
    const auto init_res = renderer.initialize(shaders, target_w, target_h);
    if (!init_res) {
        return Result<ExportProgress>::failure(init_res.error().code, init_res.error().message);
    }

    Result<ExportProgress> final_res = Result<ExportProgress>::failure(
        ErrorCode::InternalError,
        "Unknown export job type"
    );

    if (request.type == ExportJobType::StaticFrame) {
        const auto t0 = std::chrono::steady_clock::now();
        const auto snap_res = renderer.renderSingleFrameToImage(
            request.sequence,
            request.static_frame_time_ms,
            request.render_ctx,
            request.output_path
        );
        if (!snap_res) {
            renderer.shutdown();
            return Result<ExportProgress>::failure(snap_res.error().code, snap_res.error().message);
        }

        ExportProgress prog;
        prog.job_id = request.job_id;
        prog.status = ExportJobStatus::Completed;
        prog.progress = 1.0f;
        prog.current_frame = 1;
        prog.total_frames = 1;
        prog.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t0
        ).count();
        prog.active_encoder = "image_snapshot";
        prog.output_files.push_back(request.output_path);
        if (on_progress) {
            on_progress(prog);
        }
        final_res = Result<ExportProgress>::success(std::move(prog));
    } else if (request.type == ExportJobType::FullMontage) {
        VideoEncoderConfig cfg = request.encoder_config;
        cfg.output_path = request.output_path;
        cfg.container = VideoEncoder::containerFromExtension(request.output_path);
        const TimecodeMs total_dur = std::max<TimecodeMs>(100, request.sequence.totalDurationMs());

        final_res = renderSequenceSpanToFile(
            request.sequence,
            0,
            total_dur,
            request.render_ctx,
            cfg,
            request.synthetic_audio_provider,
            renderer,
            request.job_id,
            stop_token,
            on_progress
        );
    } else if (request.type == ExportJobType::GenerateCutClips) {
        const auto video_strips = request.sequence.stripsOnTrack(timeline::kTrackVideo);
        std::vector<const timeline::TimelineStrip*> targets;
        for (const auto* s : video_strips) {
            if (s->type != timeline::StripType::Video && s->type != timeline::StripType::Board2d) {
                continue;
            }
            if (!request.selected_strip_ids.empty()) {
                const bool selected = std::find(
                    request.selected_strip_ids.begin(),
                    request.selected_strip_ids.end(),
                    s->id
                ) != request.selected_strip_ids.end();
                if (!selected) {
                    continue;
                }
            }
            targets.push_back(s);
        }

        if (targets.empty()) {
            renderer.shutdown();
            return Result<ExportProgress>::failure(
                ErrorCode::InvalidArgument,
                "No video strips selected for cut-clip export"
            );
        }

        ExportProgress agg;
        agg.job_id = request.job_id;
        agg.status = ExportJobStatus::Running;
        const auto t0 = std::chrono::steady_clock::now();

        for (size_t i = 0; i < targets.size(); ++i) {
            if (stop_token.stop_requested()) {
                agg.status = ExportJobStatus::Cancelled;
                agg.error_message = "Cut-clip batch export cancelled";
                break;
            }

            const auto* strip = targets[i];
            const std::string fname = formatClipFilename(i + 1, strip->id, ".mp4");
            VideoEncoderConfig cfg = request.encoder_config;
            cfg.output_path = request.output_path / PortablePaths::utf8ToWide(fname);
            cfg.container = VideoContainer::Mp4;

            const auto clip_res = renderSequenceSpanToFile(
                request.sequence,
                strip->timeline_start_ms,
                strip->timelineEndMs(),
                request.render_ctx,
                cfg,
                request.synthetic_audio_provider,
                renderer,
                request.job_id,
                stop_token,
                [&](const ExportProgress& sub) {
                    agg.active_encoder = sub.active_encoder;
                    agg.progress = (static_cast<float>(i) + sub.progress) /
                        static_cast<float>(targets.size());
                    agg.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0
                    ).count();
                    if (on_progress) {
                        on_progress(agg);
                    }
                }
            );
            if (!clip_res) {
                renderer.shutdown();
                return clip_res;
            }
            if (clip_res.value().status == ExportJobStatus::Cancelled) {
                agg.status = ExportJobStatus::Cancelled;
                break;
            }
            for (const auto& f : clip_res.value().output_files) {
                agg.output_files.push_back(f);
            }
            agg.active_encoder = clip_res.value().active_encoder;
        }

        if (agg.status != ExportJobStatus::Cancelled) {
            agg.status = ExportJobStatus::Completed;
            agg.progress = 1.0f;
            agg.elapsed_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - t0
            ).count();
        }
        if (on_progress) {
            on_progress(agg);
        }
        final_res = Result<ExportProgress>::success(std::move(agg));
    }

    renderer.shutdown();

    if (final_res && final_res.value().status == ExportJobStatus::Completed &&
        request.play_completion_chime) {
        // Subtle non-blocking Win32 completion chime.
        ::MessageBeep(MB_OK);
    }

    return final_res;
}

void ExportJobQueue::workerLoop(std::stop_token queue_stop) {
    while (!queue_stop.stop_requested()) {
        ExportJobRequest req;
        std::stop_token job_stop;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, queue_stop, [this]() { return !pending_jobs_.empty(); });
            if (queue_stop.stop_requested() || pending_jobs_.empty()) {
                break;
            }
            req = std::move(pending_jobs_.front());
            pending_jobs_.pop();
            active_job_stop_ = std::stop_source{};
            job_stop = active_job_stop_.get_token();
            latest_progress_ = ExportProgress{};
            latest_progress_.job_id = req.job_id;
            latest_progress_.status = ExportJobStatus::Running;
        }

        busy_.store(true, std::memory_order_release);

        GlContextManager gl_ctx;
        WindowRect hidden_rect{0, 0, 320, 180, false};
        const auto gl_res = gl_ctx.initialize(hidden_rect, "Replaylark Export Context", true);
        if (!gl_res) {
            ExportProgress fail;
            fail.job_id = req.job_id;
            fail.status = ExportJobStatus::Failed;
            fail.error_message = "Failed to initialize offscreen OpenGL context: " + gl_res.error().message;
            updateProgress(fail);
            busy_.store(false, std::memory_order_release);
            continue;
        }

        ShaderLibrary shaders;
        shaders.initialize(req.shaders_dir);

        const auto res = executeJobOnCurrentContext(
            req,
            shaders,
            job_stop,
            [this](const ExportProgress& p) { updateProgress(p); }
        );
        if (!res) {
            ExportProgress fail;
            fail.job_id = req.job_id;
            fail.status = ExportJobStatus::Failed;
            fail.error_message = res.error().message;
            updateProgress(fail);
        }

        shaders.clear();
        gl_ctx.shutdown();
        busy_.store(false, std::memory_order_release);
    }
}

} // namespace replaylark::render
