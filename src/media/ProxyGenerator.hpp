#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "media/MediaProbe.hpp"

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <stop_token>
#include <string>
#include <thread>

namespace replaylark::media {

enum class ProxyStatus : int {
    None = 0,
    Queued = 1,
    Building = 2,
    Ready = 3,
    Failed = 4
};

inline const char* proxyStatusToString(ProxyStatus status) noexcept {
    switch (status) {
        case ProxyStatus::None: return "none";
        case ProxyStatus::Queued: return "queued";
        case ProxyStatus::Building: return "building";
        case ProxyStatus::Ready: return "ready";
        case ProxyStatus::Failed: return "failed";
    }
    return "none";
}

struct ProxyProgress {
    ProxyStatus status = ProxyStatus::None;
    float progress = 0.0f; // 0.0 .. 1.0
    std::string encoder_name;
    std::filesystem::path proxy_path;
    std::string error_message;
};

// Background 720p Short-GOP H.264 proxy generator using strictly LGPL encoders:
//   h264_nvenc -> h264_amf -> h264_qsv -> libopenh264.
// Runs on a BELOW_NORMAL worker thread, writes to .tmp, and atomically renames via MoveFileExW.
class ProxyGenerator {
public:
    ProxyGenerator() = default;
    ~ProxyGenerator();

    ProxyGenerator(const ProxyGenerator&) = delete;
    ProxyGenerator& operator=(const ProxyGenerator&) = delete;

    // Policy evaluation ("never" | "gt_1080p_or_hevc" | "always") + HardwareTier.
    static bool shouldAutoProxy(
        const MediaInfo& info,
        const HardwareCapabilities& hw,
        const std::string& policy
    ) noexcept;

    // Resolves deterministic proxy path: <cache_root>/proxies/<hash_prefix>_720p.mp4
    static std::filesystem::path resolveProxyPath(
        const std::filesystem::path& cache_root,
        const std::filesystem::path& source_path
    );

    // Starts (or reuses cached) 720p proxy generation asynchronously.
    Result<void> startProxyBuild(
        const std::filesystem::path& source_path,
        const std::filesystem::path& cache_root,
        const HardwareCapabilities& hw,
        const std::string& encoder_preference = "auto",
        double max_cache_gb = 10.0,
        ProjectDatabase* optional_db = nullptr,
        const std::string& media_id = {}
    );

    // Cancels any in-flight proxy build and removes partial .tmp artifacts.
    void cancel();

    // Resets state to None (cancelling any active job).
    void reset();

    // Blocks until the current build reaches Ready/Failed/None or timeout expires.
    bool waitForCompletion(int timeout_ms = 30000);

    ProxyProgress status() const;

private:
    void runBuildWorker(
        std::stop_token stop_token,
        std::filesystem::path source_path,
        std::filesystem::path proxy_path,
        std::filesystem::path cache_root,
        HardwareCapabilities hw,
        std::string encoder_preference,
        double max_cache_gb,
        ProjectDatabase* optional_db,
        std::string media_id
    );

    void updateStatus(
        ProxyStatus st,
        float prog,
        const std::string& enc = {},
        const std::filesystem::path& path = {},
        const std::string& err = {}
    );

    mutable std::mutex mutex_;
    std::condition_variable done_cv_;
    ProxyProgress progress_;
    std::jthread worker_;
};

} // namespace replaylark::media
