#pragma once

#include "core/Types.hpp"
#include "render/OffscreenRenderer.hpp"
#include "render/ShaderLibrary.hpp"
#include "render/VideoEncoder.hpp"
#include "timeline/SequenceModel.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <queue>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace replaylark::render {

enum class ExportJobType : int {
    FullMontage = 0,
    GenerateCutClips = 1,
    StaticFrame = 2
};

enum class ExportJobStatus : int {
    Pending = 0,
    Running = 1,
    Completed = 2,
    Cancelled = 3,
    Failed = 4
};

struct ExportJobRequest {
    std::string job_id;
    ExportJobType type = ExportJobType::FullMontage;
    timeline::SequenceModel sequence;
    OffscreenRenderContext render_ctx;
    VideoEncoderConfig encoder_config;

    // File path for FullMontage / StaticFrame, or directory path for GenerateCutClips.
    std::filesystem::path output_path;

    // For GenerateCutClips: subset of video strip IDs to export (empty = all video strips).
    std::vector<std::string> selected_strip_ids;

    // For StaticFrame: timestamp to capture.
    TimecodeMs static_frame_time_ms = 0;

    // Optional procedural stereo 48 kHz audio callback (used by tests or synthetic audio).
    std::function<void(TimecodeMs timeline_ms, size_t frame_count, std::vector<float>& out_stereo)>
        synthetic_audio_provider;

    std::filesystem::path shaders_dir;
    bool play_completion_chime = true;
};

struct ExportProgress {
    std::string job_id;
    ExportJobStatus status = ExportJobStatus::Pending;
    float progress = 0.0f; // 0.0..1.0
    int64_t current_frame = 0;
    int64_t total_frames = 0;
    int64_t elapsed_ms = 0;
    int64_t eta_ms = 0;
    std::string active_encoder;
    std::string error_message;
    std::vector<std::filesystem::path> output_files;
};

// Asynchronous export job queue supporting Full Montage, Batch Cut Clips, and Static Frame export.
// Performs 1.5x pre-flight disk check, live progress + ETA tracking, responsive std::stop_token
// cancellation, and non-blocking Win32 completion chime.
class ExportJobQueue {
public:
    ExportJobQueue();
    ~ExportJobQueue() noexcept;

    ExportJobQueue(const ExportJobQueue&) = delete;
    ExportJobQueue& operator=(const ExportJobQueue&) = delete;

    // Enqueues a job for asynchronous background execution (uses dedicated hidden GL context).
    std::string enqueueJob(ExportJobRequest request);

    // Requests cancellation of the currently running job.
    void cancelActiveJob();

    // Stops the worker thread cleanly.
    void shutdown() noexcept;

    ExportProgress latestProgress() const;
    bool isBusy() const noexcept { return busy_.load(std::memory_order_acquire); }

    // Synchronous execution on the caller's active OpenGL 3.3 Core context (e.g. headless self-tests).
    static Result<ExportProgress> executeJobOnCurrentContext(
        const ExportJobRequest& request,
        ShaderLibrary& shaders,
        std::stop_token stop_token = {},
        const std::function<void(const ExportProgress&)>& on_progress = nullptr
    );

    static uint64_t estimateRequiredBytes(const ExportJobRequest& request) noexcept;

private:
    void workerLoop(std::stop_token queue_stop);
    void updateProgress(const ExportProgress& progress);

    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::queue<ExportJobRequest> pending_jobs_;
    ExportProgress latest_progress_;
    std::stop_source active_job_stop_;
    std::atomic<bool> busy_{false};
    std::jthread worker_;
};

} // namespace replaylark::render
