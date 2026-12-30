#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"

#include <atomic>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace replaylark {

enum class SuggestionStatus : int {
    Pending = 0,
    Accepted = 1,
    Skipped = 2
};

struct SuggestedMoment {
    std::string id;
    TimecodeMs timestamp_ms = 0;
    TimecodeMs start_ms = 0;
    TimecodeMs end_ms = 0;
    std::string suggested_label; // "Key Play", "Final Third", "Transition", "High Press"
    std::string group_name;      // "Attack", "Defense", "Transition", "Pressing"
    std::string color_hex = "#5B4CE6";
    float confidence = 0.0f;     // 0..1
    float crowd_peak_db = 0.0f;  // relative dB above rolling 60s baseline
    int active_players = 0;
    float grass_coverage = 0.0f; // 0..1
    float continuity = 0.0f;     // 0..1 HSV correlation
    std::string reason_code;     // "crowd_wide_shot" | "action_wide_shot"
    SuggestionStatus status = SuggestionStatus::Pending;
};

struct MatchScanResult {
    std::filesystem::path video_path;
    TimecodeMs duration_ms = 0;
    int bucket_ms = 2000;
    std::vector<float> excitement_curve;    // normalized 0..1 per 2s bucket
    std::vector<float> excitement_curve_db; // relative dB above rolling 60s baseline
    std::vector<SuggestedMoment> suggestions;
    bool cancelled = false;
    bool used_ai_detector = false;
    double elapsed_sec = 0.0;

    int pendingCount() const noexcept {
        int c = 0;
        for (const auto& s : suggestions) {
            if (s.status == SuggestionStatus::Pending) ++c;
        }
        return c;
    }

    int pendingHighConfidenceCount(float min_conf = 0.75f) const noexcept {
        int c = 0;
        for (const auto& s : suggestions) {
            if (s.status == SuggestionStatus::Pending && s.confidence >= min_conf) ++c;
        }
        return c;
    }
};

struct MatchScanOptions {
    std::filesystem::path video_path;
    std::filesystem::path optional_yolo_model_path;
    HardwareCapabilities hw;
    std::string decode_backend = "auto";
    bool force_cpu = false;
    std::atomic<bool>* cancel_flag = nullptr;
    std::function<void(float progress, const std::string& stage_key)> progress_cb;
};

// Reusable, thread-safe, cancellable streaming audio + wide-shot vision match moment scanner.
// Uses constant-memory 2-second RMS buckets (~14 KB for a 2-hour match) so RAM stays well under 850 MB.
class MatchMomentScanner {
public:
    static Result<MatchScanResult> scan(const MatchScanOptions& options);
};

} // namespace replaylark
