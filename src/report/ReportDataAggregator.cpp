#include "report/ReportDataAggregator.hpp"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <unordered_map>

namespace replaylark::report {

namespace {

std::string toLowerCopy(std::string s) {
    for (char& ch : s) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return s;
}

bool containsAny(const std::string& haystack, const std::vector<const char*>& needles) {
    for (const char* n : needles) {
        if (haystack.find(n) != std::string::npos) {
            return true;
        }
    }
    return false;
}

} // namespace

std::string ReportDataAggregator::formatTimestamp(TimecodeMs ms) {
    const int64_t clamped = std::max<int64_t>(0, ms);
    const int64_t total_sec = clamped / 1000;
    const int64_t hours = total_sec / 3600;
    const int64_t mins = (total_sec / 60) % 60;
    const int64_t secs = total_sec % 60;
    char buf[32] = {};
    if (hours > 0) {
        std::snprintf(
            buf,
            sizeof(buf),
            "%02lld:%02lld:%02lld",
            static_cast<long long>(hours),
            static_cast<long long>(mins),
            static_cast<long long>(secs)
        );
    } else {
        std::snprintf(
            buf,
            sizeof(buf),
            "%02lld:%02lld",
            static_cast<long long>(mins),
            static_cast<long long>(secs)
        );
    }
    return std::string(buf);
}

bool ReportDataAggregator::isSetPieceLabel(
    const std::string& category,
    const std::string& event_code,
    const std::string& label
) {
    const std::string combined = toLowerCopy(category + " " + event_code + " " + label);
    static const std::vector<const char*> kSetPieceKeywords = {
        "set_piece", "set piece", "set-piece", "setpiece",
        "corner", "free_kick", "free kick", "free-kick",
        "penalty", "throw_in", "throw-in", "throw in",
        "bola mati", "tendangan bebas", "tendangan sudut", "penalti"
    };
    return containsAny(combined, kSetPieceKeywords);
}

Result<ReportDataModel> ReportDataAggregator::aggregateFromDatabase(const ProjectDatabase& db) {
    if (!db.isOpen()) {
        return Result<ReportDataModel>::failure(
            ErrorCode::InvalidArgument,
            "ProjectDatabase is not open for report aggregation"
        );
    }

    ReportDataModel model;

    // 1. Load project_meta (title, home_team, away_team, match_date)
    const auto meta_res = db.loadProjectMeta();
    if (meta_res.ok()) {
        const auto& meta = meta_res.value();
        auto getMeta = [&](const char* key, const std::string& fallback) -> std::string {
            const auto it = meta.find(key);
            return (it != meta.end() && !it->second.empty()) ? it->second : fallback;
        };
        model.match.title = getMeta("project_name", getMeta("title", model.match.title));
        model.match.home_team = getMeta("home_team", model.match.home_team);
        model.match.away_team = getMeta("away_team", model.match.away_team);
        model.match.match_date = getMeta("match_date", "");
    }

    // 2. Load active coding board to map category_id -> display category_name
    std::unordered_map<std::string, std::string> category_display_names;
    const auto board_res = db.loadActiveBoard();
    if (board_res.ok() && board_res.value().has_value()) {
        for (const auto& btn : board_res.value()->buttons) {
            if (!btn.category_id.empty() && !btn.category_name.empty()) {
                category_display_names[btn.category_id] = btn.category_name;
            }
        }
    }

    // 3. Load all media assets and query tagged_clips across every asset
    std::vector<TaggedClip> all_clips;
    const auto assets_res = db.listMediaAssets();
    if (assets_res.ok()) {
        for (const auto& asset : assets_res.value()) {
            const auto clips_res = db.queryClipsByTime(asset.id);
            if (!clips_res.ok()) {
                continue;
            }
            for (const auto& row : clips_res.value()) {
                TaggedClip tc = TaggedClip::fromRow(row);
                if (tc.group_name.empty()) {
                    const auto it = category_display_names.find(tc.category_id);
                    tc.group_name = (it != category_display_names.end())
                        ? it->second
                        : (tc.category_id.empty() ? "General" : tc.category_id);
                }
                all_clips.push_back(std::move(tc));
            }
        }
    }

    // Sort all clips chronologically by start timestamp
    std::sort(all_clips.begin(), all_clips.end(), [](const TaggedClip& a, const TaggedClip& b) {
        if (a.in_ms != b.in_ms) return a.in_ms < b.in_ms;
        return a.id < b.id;
    });

    // 4. Compute quantitative summary stats & create VideoFrame storyboard items
    model.match.total_clips = all_clips.size();
    model.match.total_duration_ms = 0;

    for (const auto& clip : all_clips) {
        model.match.total_duration_ms += clip.durationMs();

        const std::string group_key = clip.group_name.empty() ? "General" : clip.group_name;
        model.phase_counts[group_key] += 1;

        const std::string label_key = clip.label.empty() ? clip.event_code : clip.label;
        if (!label_key.empty()) {
            model.tag_counts[label_key] += 1;
        }

        switch (clip.sentiment_flag) {
            case SentimentFlag::Positive: ++model.positive_count; break;
            case SentimentFlag::Negative: ++model.negative_count; break;
            case SentimentFlag::Neutral:  ++model.neutral_count;  break;
        }

        if (isSetPieceLabel(group_key, clip.event_code, label_key)) {
            ++model.set_piece_count;
        }

        ReportItem item;
        item.id = "clip_item_" + clip.id;
        item.kind = ReportItemKind::VideoFrame;
        item.title = label_key.empty() ? group_key : label_key;
        item.category = group_key;
        item.sentiment_flag = clip.sentiment_flag;
        item.timestamp_label = formatTimestamp(clip.in_ms) + " - " + formatTimestamp(clip.out_ms);
        item.notes = clip.notes;
        item.media_id = clip.media_id;
        item.tagged_clip_id = clip.id;
        item.timeline_ms = clip.in_ms + clip.durationMs() / 2;
        item.included = true;
        model.items.push_back(std::move(item));
    }

    // 5. Query sequences + drawing_scenes for annotated telestration moments
    const auto seqs_res = db.listSequences();
    if (seqs_res.ok()) {
        for (const auto& seq : seqs_res.value()) {
            const auto scenes_res = db.queryDrawingScenes(seq.id);
            if (!scenes_res.ok()) {
                continue;
            }
            for (const auto& sc : scenes_res.value()) {
                ReportItem item;
                item.id = "scene_item_" + sc.id;
                item.kind = ReportItemKind::VideoFrame;
                item.title = sc.name.empty() ? "Annotated Moment" : sc.name;
                item.category = "Telestration";
                item.sentiment_flag = SentimentFlag::Neutral;
                item.timestamp_label = formatTimestamp(sc.start_ms);
                item.media_id = sc.media_id;
                item.drawing_scene_id = sc.id;
                item.timeline_ms = sc.start_ms;
                item.included = true;
                model.items.push_back(std::move(item));
            }
        }
    }

    // 6. Query 2D Tactical Board documents and include keyframe steps
    const auto boards_res = db.listBoard2dDocuments();
    if (boards_res.ok()) {
        for (const auto& row : boards_res.value()) {
            auto parsed = board2d::BoardDocument::fromDatabaseRow(row);
            if (!parsed.ok()) {
                continue;
            }
            board2d::BoardDocument doc = std::move(parsed.value());
            const std::string doc_id = doc.id;
            const std::string doc_name = doc.name;
            const size_t step_count = doc.keyframes.size();

            for (size_t i = 0; i < step_count; ++i) {
                ReportItem item;
                item.id = "board2d_" + doc_id + "_step_" + std::to_string(i + 1);
                item.kind = ReportItemKind::Board2dKeyframe;
                item.title = doc_name + " - Step " + std::to_string(i + 1);
                item.category = "2D Tactical Board";
                item.sentiment_flag = SentimentFlag::Neutral;
                item.timestamp_label = formatTimestamp(doc.keyframeStartMs(i));
                item.notes = doc.keyframes[i].caption;
                item.board2d_doc_id = doc_id;
                item.board2d_step_index = i;
                item.included = true;
                model.items.push_back(std::move(item));
            }

            model.board2d_docs.emplace(doc_id, std::move(doc));
        }
    }

    return Result<ReportDataModel>::success(std::move(model));
}

} // namespace replaylark::report
