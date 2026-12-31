#include "core/BackgroundJobManager.hpp"

#ifdef _WIN32
#include <Windows.h>
#endif

#include <algorithm>

namespace replaylark::core {

namespace {

bool isTerminalState(JobState s) noexcept {
    return s == JobState::Done || s == JobState::Failed || s == JobState::Cancelled;
}

} // namespace

JobContext::JobContext(
    BackgroundJobManager& mgr,
    std::string job_id,
    std::stop_token token
)
    : mgr_(mgr),
      job_id_(std::move(job_id)),
      token_(std::move(token)) {}

bool JobContext::checkPausedOrCancelled() {
    if (token_.stop_requested()) {
        return false;
    }
    return mgr_.waitWhilePausedLocked(job_id_, token_);
}

void JobContext::reportProgress(float progress, double speed_x, double eta_seconds) {
    mgr_.updateProgress(job_id_, std::clamp(progress, 0.0f, 1.0f), speed_x, eta_seconds);
}

void JobContext::setError(std::string message) {
    mgr_.updateError(job_id_, std::move(message));
}

void JobContext::setOutputPath(std::string path) {
    mgr_.updateOutputPath(job_id_, std::move(path));
}

BackgroundJobManager::BackgroundJobManager(size_t max_background_workers) {
    const size_t count = std::max<size_t>(1, max_background_workers);
    workers_.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        workers_.emplace_back([this](std::stop_token st) {
            workerLoop(std::move(st));
        });
    }
}

BackgroundJobManager::~BackgroundJobManager() noexcept {
    shutdown();
}

void BackgroundJobManager::setTelemetryCallback(
    std::function<void(const std::vector<JobSnapshot>&)> cb
) {
    std::lock_guard<std::mutex> lock(mutex_);
    telemetry_cb_ = std::move(cb);
}

std::string BackgroundJobManager::enqueue(
    std::string kind,
    std::string title,
    JobPriority priority,
    std::function<bool(JobContext&)> work,
    std::string strip_id,
    std::string output_path
) {
    std::vector<JobSnapshot> to_emit;
    std::function<void(const std::vector<JobSnapshot>&)> cb;
    std::string id;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (stopping_) {
            return {};
        }
        auto entry = std::make_shared<JobEntry>();
        entry->seq = next_seq_++;
        id = "job_" + std::to_string(entry->seq);
        entry->snap.id = id;
        entry->snap.kind = std::move(kind);
        entry->snap.title = std::move(title);
        entry->snap.priority = priority;
        entry->snap.state = JobState::Waiting;
        entry->snap.progress = 0.0f;
        entry->snap.strip_id = std::move(strip_id);
        entry->snap.output_path = std::move(output_path);
        entry->work = std::move(work);
        jobs_.push_back(std::move(entry));

        if (telemetry_cb_) {
            cb = telemetry_cb_;
            for (const auto& j : jobs_) to_emit.push_back(j->snap);
            last_telemetry_emit_ = std::chrono::steady_clock::now();
        }
    }
    cv_.notify_one();
    if (cb) {
        cb(to_emit);
    }
    return id;
}

bool BackgroundJobManager::pause(const std::string& job_id) {
    std::vector<JobSnapshot> to_emit;
    std::function<void(const std::vector<JobSnapshot>&)> cb;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& j : jobs_) {
            if (j->snap.id == job_id &&
                (j->snap.state == JobState::Waiting || j->snap.state == JobState::Processing)) {
                j->paused = true;
                j->snap.state = JobState::Paused;
                changed = true;
                break;
            }
        }
        if (changed && telemetry_cb_) {
            cb = telemetry_cb_;
            for (const auto& j : jobs_) to_emit.push_back(j->snap);
            last_telemetry_emit_ = std::chrono::steady_clock::now();
        }
    }
    if (changed) {
        cv_.notify_all();
        if (cb) cb(to_emit);
    }
    return changed;
}

bool BackgroundJobManager::resume(const std::string& job_id) {
    std::vector<JobSnapshot> to_emit;
    std::function<void(const std::vector<JobSnapshot>&)> cb;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& j : jobs_) {
            if (j->snap.id == job_id && j->snap.state == JobState::Paused) {
                j->paused = false;
                j->snap.state = (j->snap.progress > 0.0f) ? JobState::Processing : JobState::Waiting;
                changed = true;
                break;
            }
        }
        if (changed && telemetry_cb_) {
            cb = telemetry_cb_;
            for (const auto& j : jobs_) to_emit.push_back(j->snap);
            last_telemetry_emit_ = std::chrono::steady_clock::now();
        }
    }
    if (changed) {
        cv_.notify_all();
        if (cb) cb(to_emit);
    }
    return changed;
}

bool BackgroundJobManager::cancel(const std::string& job_id) {
    std::vector<JobSnapshot> to_emit;
    std::function<void(const std::vector<JobSnapshot>&)> cb;
    bool changed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& j : jobs_) {
            if (j->snap.id == job_id && !isTerminalState(j->snap.state)) {
                j->paused = false;
                j->stop_source.request_stop();
                // Terminal state: Cancelled MUST NEVER be overwritten by Done.
                j->snap.state = JobState::Cancelled;
                changed = true;
                break;
            }
        }
        if (changed && telemetry_cb_) {
            cb = telemetry_cb_;
            for (const auto& j : jobs_) to_emit.push_back(j->snap);
            last_telemetry_emit_ = std::chrono::steady_clock::now();
        }
    }
    if (changed) {
        cv_.notify_all();
        done_cv_.notify_all();
        if (cb) cb(to_emit);
    }
    return changed;
}

bool BackgroundJobManager::dismiss(const std::string& job_id) {
    std::vector<JobSnapshot> to_emit;
    std::function<void(const std::vector<JobSnapshot>&)> cb;
    bool removed = false;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        const auto prev_size = jobs_.size();
        jobs_.erase(
            std::remove_if(jobs_.begin(), jobs_.end(), [&](const std::shared_ptr<JobEntry>& j) {
                return j->snap.id == job_id && isTerminalState(j->snap.state);
            }),
            jobs_.end()
        );
        removed = (jobs_.size() != prev_size);
        if (removed && telemetry_cb_) {
            cb = telemetry_cb_;
            for (const auto& j : jobs_) to_emit.push_back(j->snap);
            last_telemetry_emit_ = std::chrono::steady_clock::now();
        }
    }
    if (removed && cb) {
        cb(to_emit);
    }
    return removed;
}

std::vector<JobSnapshot> BackgroundJobManager::listSnapshots() const {
    std::lock_guard<std::mutex> lock(mutex_);
    std::vector<JobSnapshot> out;
    out.reserve(jobs_.size());
    for (const auto& j : jobs_) {
        out.push_back(j->snap);
    }
    return out;
}

std::optional<JobSnapshot> BackgroundJobManager::getSnapshot(const std::string& job_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    for (const auto& j : jobs_) {
        if (j->snap.id == job_id) {
            return j->snap;
        }
    }
    return std::nullopt;
}

bool BackgroundJobManager::waitForJob(const std::string& job_id, int timeout_ms) {
    std::unique_lock<std::mutex> lock(mutex_);
    return done_cv_.wait_for(
        lock,
        std::chrono::milliseconds(std::max(1, timeout_ms)),
        [&]() {
            for (const auto& j : jobs_) {
                if (j->snap.id == job_id) {
                    return isTerminalState(j->snap.state);
                }
            }
            return true;
        }
    );
}

void BackgroundJobManager::shutdown() noexcept {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        if (shut_down_) {
            return;
        }
        stopping_ = true;
        shut_down_ = true;
        for (auto& j : jobs_) {
            if (!isTerminalState(j->snap.state)) {
                j->paused = false;
                j->stop_source.request_stop();
                j->snap.state = JobState::Cancelled;
            }
        }
        telemetry_cb_ = nullptr;
    }
    cv_.notify_all();
    done_cv_.notify_all();
    for (auto& w : workers_) {
        w.request_stop();
        if (w.joinable() && w.get_id() != std::this_thread::get_id()) {
            w.join();
        }
    }
    workers_.clear();
}

bool BackgroundJobManager::waitWhilePausedLocked(
    const std::string& job_id,
    std::stop_token token
) {
    std::unique_lock<std::mutex> lock(mutex_);
    cv_.wait(lock, token, [&]() {
        if (stopping_ || token.stop_requested()) {
            return true;
        }
        for (const auto& j : jobs_) {
            if (j->snap.id == job_id) {
                return !j->paused || j->snap.state == JobState::Cancelled;
            }
        }
        return true;
    });
    if (stopping_ || token.stop_requested()) {
        return false;
    }
    for (const auto& j : jobs_) {
        if (j->snap.id == job_id) {
            return j->snap.state != JobState::Cancelled;
        }
    }
    return false;
}

void BackgroundJobManager::updateProgress(
    const std::string& job_id,
    float progress,
    double speed_x,
    double eta_seconds
) {
    std::vector<JobSnapshot> to_emit;
    std::function<void(const std::vector<JobSnapshot>&)> cb;
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (auto& j : jobs_) {
            if (j->snap.id == job_id) {
                if (!isTerminalState(j->snap.state)) {
                    j->snap.progress = progress;
                    j->snap.speed_x = speed_x;
                    j->snap.eta_seconds = eta_seconds;
                }
                break;
            }
        }
        const auto now = std::chrono::steady_clock::now();
        if (telemetry_cb_ &&
            std::chrono::duration_cast<std::chrono::milliseconds>(now - last_telemetry_emit_).count() >= 100) {
            last_telemetry_emit_ = now;
            cb = telemetry_cb_;
            for (const auto& j : jobs_) to_emit.push_back(j->snap);
        }
    }
    if (cb) {
        cb(to_emit);
    }
}

void BackgroundJobManager::updateError(const std::string& job_id, std::string message) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& j : jobs_) {
        if (j->snap.id == job_id) {
            j->snap.error_message = std::move(message);
            break;
        }
    }
}

void BackgroundJobManager::updateOutputPath(const std::string& job_id, std::string path) {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& j : jobs_) {
        if (j->snap.id == job_id) {
            j->snap.output_path = std::move(path);
            break;
        }
    }
}

std::shared_ptr<BackgroundJobManager::JobEntry> BackgroundJobManager::popHighestPriorityLocked() {
    std::shared_ptr<JobEntry> best;
    for (auto& j : jobs_) {
        if (j->snap.state != JobState::Waiting || j->paused) {
            continue;
        }
        if (!best ||
            static_cast<int>(j->snap.priority) < static_cast<int>(best->snap.priority) ||
            (j->snap.priority == best->snap.priority && j->seq < best->seq)) {
            best = j;
        }
    }
    return best;
}

void BackgroundJobManager::workerLoop(std::stop_token worker_stop) {
#ifdef _WIN32
    ::SetThreadPriority(::GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
#endif

    while (true) {
        std::shared_ptr<JobEntry> current;
        std::vector<JobSnapshot> to_emit;
        std::function<void(const std::vector<JobSnapshot>&)> cb;

        {
            std::unique_lock<std::mutex> lock(mutex_);
            cv_.wait(lock, worker_stop, [&]() {
                if (stopping_ || worker_stop.stop_requested()) {
                    return true;
                }
                return popHighestPriorityLocked() != nullptr;
            });

            if (stopping_ || worker_stop.stop_requested()) {
                return;
            }

            current = popHighestPriorityLocked();
            if (!current) {
                continue;
            }

            if (current->stop_source.stop_requested() || current->snap.state == JobState::Cancelled) {
                current->snap.state = JobState::Cancelled;
                done_cv_.notify_all();
                continue;
            }

            current->snap.state = JobState::Processing;
            if (telemetry_cb_) {
                cb = telemetry_cb_;
                for (const auto& j : jobs_) to_emit.push_back(j->snap);
                last_telemetry_emit_ = std::chrono::steady_clock::now();
            }
        }

        if (cb) {
            cb(to_emit);
            cb = nullptr;
            to_emit.clear();
        }

        bool ok = false;
        try {
            JobContext ctx(*this, current->snap.id, current->stop_source.get_token());
            if (current->work) {
                ok = current->work(ctx);
            }
        } catch (const std::exception& ex) {
            ok = false;
            updateError(current->snap.id, ex.what());
        } catch (...) {
            ok = false;
            updateError(current->snap.id, "Unknown exception in background job");
        }

        {
            std::lock_guard<std::mutex> lock(mutex_);
            // Strict TaskState integrity: Cancelled MUST NEVER be overwritten by Done!
            if (current->snap.state == JobState::Cancelled ||
                current->stop_source.stop_requested() ||
                stopping_) {
                current->snap.state = JobState::Cancelled;
            } else if (ok) {
                current->snap.state = JobState::Done;
                current->snap.progress = 1.0f;
                current->snap.eta_seconds = 0.0;
            } else {
                current->snap.state = JobState::Failed;
            }

            if (telemetry_cb_) {
                cb = telemetry_cb_;
                for (const auto& j : jobs_) to_emit.push_back(j->snap);
                last_telemetry_emit_ = std::chrono::steady_clock::now();
            }
        }

        done_cv_.notify_all();
        if (cb) {
            cb(to_emit);
        }
    }
}

} // namespace replaylark::core
