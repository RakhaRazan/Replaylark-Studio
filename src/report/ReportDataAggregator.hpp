#pragma once

#include "board2d/BoardDocument.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "tagging/ClipManager.hpp"

#include <cstddef>
#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>
#include <vector>

namespace replaylark::report {

enum class ReportItemKind : int {
    VideoFrame = 0,
    Board2dKeyframe = 1
};

struct ReportItem {
    std::string id;
    ReportItemKind kind = ReportItemKind::VideoFrame;
    std::string title;
    std::string category;
    SentimentFlag sentiment_flag = SentimentFlag::Neutral;
    std::string timestamp_label;
    std::string notes;
    std::string optional_qr_url;
    bool included = true;

    // Video / Telestration source reference
    std::string media_id;
    std::string tagged_clip_id;
    std::string drawing_scene_id;
    TimecodeMs timeline_ms = 0;

    // 2D Board source reference
    std::string board2d_doc_id;
    size_t board2d_step_index = 0;
};

struct ReportMatchMetadata {
    std::string title = "Match Tactical Report";
    std::string home_team = "Home";
    std::string away_team = "Away";
    std::string match_date;
    size_t total_clips = 0;
    TimecodeMs total_duration_ms = 0;
};

struct ReportDataModel {
    ReportMatchMetadata match;

    // Quantitative summaries
    std::map<std::string, size_t> phase_counts; // group_name -> count
    std::map<std::string, size_t> tag_counts;   // label -> count
    size_t positive_count = 0;
    size_t negative_count = 0;
    size_t neutral_count = 0;
    size_t set_piece_count = 0;

    // Selectable storyboard items
    std::vector<ReportItem> items;

    // Loaded 2D board documents keyed by doc.id for snapshot rendering
    std::unordered_map<std::string, board2d::BoardDocument> board2d_docs;
};

class ReportDataAggregator {
public:
    // Aggregates live match metrics, tagged clips, drawing scenes, and 2D boards from ProjectDatabase.
    static Result<ReportDataModel> aggregateFromDatabase(const ProjectDatabase& db);

    // Formats milliseconds as "MM:SS" or "HH:MM:SS".
    static std::string formatTimestamp(TimecodeMs ms);

    // Checks if a clip's category/code/label represents a set piece.
    static bool isSetPieceLabel(
        const std::string& category,
        const std::string& event_code,
        const std::string& label
    );
};

} // namespace replaylark::report
