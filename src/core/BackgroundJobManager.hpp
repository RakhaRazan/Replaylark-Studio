#pragma once

#include <nlohmann/json.hpp>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

namespace replaylark::core {

enum class JobPriority : int {
    Interactive = 0,
    Export = 1,
    Analysis = 2,
    Proxy = 3
};

inline const char* jobPriorityToString(JobPriority p) noexcept {
    switch (p) {
        case JobPriority::Interactive: return "interactive";
        case JobPriority::Export: return "export";
        case JobPriority::Analysis: return "analysis";
        case JobPriority::Proxy: return "proxy";
    }
    return "analysis";
}

enum class JobState : int {
    Waiting = 0,
    Processing = 1,
    Paused = 2,
    Done = 3,
    Failed = 4,
    Cancelled = 5
};

inline const char* jobStateToString(JobState s) noexcept {
    switch (s) {
        case JobState::Waiting: return "waiting";
        case JobState::Processing: return "processing";
        case JobState::Paused: return "paused";
        case JobState::Done: return "done";
        case JobState::Failed: return "failed";
        case JobState::Cancelled: return "cancelled";
    }
    return "waiting";
}

struct JobSnapshot {
    std::string id;
    std::string kind;   // "stabilize" | "export" | "proxy" | "waveform" | "scan"
    std::string title;
    JobPriority priority = JobPriority::Analysis;
    JobState state = JobState::Waiting;
    float progress = 0.0f; // [0.0, 1.0]
    double speed_x = 0.0;
    double eta_seconds = -1.0;
    std::string error_message;
    std::string strip_id;
    std::string output_path;

    nlohmann::json toJson() const {
        return {
            {"id", id},
            {"kind", kind},
            {"title", title},
            {"priority", jobPriorityToString(priority)},
            {"priorityRank", static_cast<int>(priority)},
            {"state", jobStateToString(state)},
            {"progress", progress},
            {"speedX", speed_x},
            {"etaSeconds", eta_seconds},
            {"errorMessage", error_message},
            {"stripId", strip_id},
            {"outputPath", output_path}
        };
    }
};

class BackgroundJobManager;

// Cooperative execution context passed into each background job.
class JobContext {
public:
    JobContext(
        BackgroundJobManager& mgr,
        std::string job_id,
        std::stop_token token
    );

    const std::string& jobId() const noexcept { return job_id_; }
    std::stop_token stopToken() const noexcept { return token_; }
    bool isCancelled() const noexcept { return token_.stop_requested(); }

    // Blocks on condition_variable_any while job is paused (zero polling spin).
    // Returns false if cancelled/stopped, true if work should continue.
    bool checkPausedOrCancelled();

    void reportProgress(float progress, double speed_x = 0.0, double eta_seconds = -1.0);
    void setError(std::string message);
    void setOutputPath(std::string path);

private:
    BackgroundJobManager& mgr_;
    std::string job_id_;
    std::stop_token token_;
};

// Unified Priority BackgroundJobManager (Phase E5):
// - Strict priority lanes: Interactive (0) > Export (1) > Analysis (2) > Proxy (3)
// - Condition-variable wakeups (zero 2 ms sleep polling)
// - THREAD_PRIORITY_BELOW_NORMAL on Windows background workers (default max_workers = 1)
// - Strict TaskState integrity: Cancelled is NEVER overwritten by Done
// - Deterministic shutdown(): requests stop on all jobs and joins workers before DB teardown
class BackgroundJobManager {
public:
    explicit BackgroundJobManager(size_t max_background_workers = 1);
    ~BackgroundJobManager() noexcept;

    BackgroundJobManager(const BackgroundJobManager&) = delete;
    BackgroundJobManager& operator=(const BackgroundJobManager&) = delete;

    void setTelemetryCallback(std::function<void(const std::vector<JobSnapshot>&)> cb);

    std::string enqueue(
        std::string kind,
        std::string title,
        JobPriority priority,
        std::function<bool(JobContext&)> work,
        std::string strip_id = "",
        std::string output_path = ""
    );

    bool pause(const std::string& job_id);
    bool resume(const std::string& job_id);
    bool cancel(const std::string& job_id);
    bool dismiss(const std::string& job_id);

    std::vector<JobSnapshot> listSnapshots() const;
    std::optional<JobSnapshot> getSnapshot(const std::string& job_id) const;

    // Blocks on condition_variable_any until job reaches a terminal state (Done/Failed/Cancelled).
    bool waitForJob(const std::string& job_id, int timeout_ms = 30000);

    // Requests stop on all active/pending jobs and joins all worker threads cleanly.
    void shutdown() noexcept;

private:
    friend class JobContext;

    struct JobEntry {
        JobSnapshot snap;
        uint64_t seq = 0;
        std::function<bool(JobContext&)> work;
        std::stop_source stop_source;
        bool paused = false;
    };

    void workerLoop(std::stop_token worker_stop);
    bool waitWhilePausedLocked(const std::string& job_id, std::stop_token token);
    void updateProgress(const std::string& job_id, float progress, double speed_x, double eta_seconds);
    void updateError(const std::string& job_id, std::string message);
    void updateOutputPath(const std::string& job_id, std::string path);
    void emitTelemetryMaybeLocked(bool force);
    std::shared_ptr<JobEntry> popHighestPriorityLocked();

    mutable std::mutex mutex_;
    std::condition_variable_any cv_;
    std::condition_variable_any done_cv_;

    std::vector<std::shared_ptr<JobEntry>> jobs_;
    uint64_t next_seq_ = 1;
    bool stopping_ = false;
    bool shut_down_ = false;

    std::function<void(const std::vector<JobSnapshot>&)> telemetry_cb_;
    std::chrono::steady_clock::time_point last_telemetry_emit_;

    std::vector<std::jthread> workers_;
};

} // namespace replaylark::core
