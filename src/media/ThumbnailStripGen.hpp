#pragma once

#include "core/Types.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace replaylark::media {

struct ThumbnailImage {
    TimecodeMs time_ms = 0;
    int width = 160;
    int height = 90;
    std::vector<uint8_t> rgba_pixels; // width * height * 4 bytes
    std::filesystem::path cache_file;
};

// Asynchronous 160x90 RGBA thumbnail strip extractor running on a BELOW_NORMAL worker thread.
// Caches thumbnails atomically in <cache_root>/thumbs/ and cancels obsolete jobs immediately.
class ThumbnailStripGen {
public:
    static constexpr int kThumbWidth = 160;
    static constexpr int kThumbHeight = 90;

    ThumbnailStripGen() = default;
    ~ThumbnailStripGen();

    ThumbnailStripGen(const ThumbnailStripGen&) = delete;
    ThumbnailStripGen& operator=(const ThumbnailStripGen&) = delete;

    // Enqueues thumbnail extraction for the requested timestamps, cancelling any prior video's job.
    void requestThumbnails(
        const std::filesystem::path& video_path,
        const std::filesystem::path& cache_root,
        const std::vector<TimecodeMs>& timestamps_ms
    );

    void cancel();

    // Pops all newly completed thumbnails for main-thread OpenGL texture upload.
    std::vector<ThumbnailImage> popReadyThumbnails();

    // Waits until all requested thumbnails in the current batch finish (used by tests).
    bool waitForIdle(int timeout_ms = 15000);

    bool isBusy() const noexcept { return busy_.load(std::memory_order_acquire); }

private:
    struct Job {
        uint64_t generation = 0;
        std::filesystem::path video_path;
        std::filesystem::path cache_root;
        std::vector<TimecodeMs> timestamps_ms;
    };

    void workerLoop(std::stop_token stop_token);
    void processJob(const Job& job, std::stop_token stop_token);

    static bool loadCachedThumb(const std::filesystem::path& file, ThumbnailImage& out);
    static void saveCachedThumbAtomic(const std::filesystem::path& file, const ThumbnailImage& img);

    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::condition_variable idle_cv_;

    bool has_pending_job_ = false;
    Job pending_job_;
    std::vector<ThumbnailImage> ready_thumbs_;

    std::atomic<uint64_t> generation_{0};
    std::atomic<bool> busy_{false};
    std::jthread worker_;
};

} // namespace replaylark::media
