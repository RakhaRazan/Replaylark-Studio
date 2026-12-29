#pragma once

#include "core/Types.hpp"
#include "tagging/ClipManager.hpp"

#include <string>
#include <vector>

namespace replaylark {

enum class ClipViewMode {
    ByTime,
    ByGroup
};

enum class ClipSortRule {
    Chronological,
    ByPhaseOrder,
    ByLabel,
    ManualCustom
};

enum class SentimentFilter {
    All,
    Positive,
    Negative,
    Neutral
};

enum class TagMatchMode {
    AllTagsAnd,
    AnyTagOr
};

struct ClipFilterCriteria {
    SentimentFilter sentiment = SentimentFilter::All;
    std::string group_name; // Empty = all groups
    std::vector<std::string> custom_tags; // Empty = no tag filter
    TagMatchMode tag_match_mode = TagMatchMode::AllTagsAnd;
    std::string search_query; // Case-insensitive substring across label and notes
};

struct ClipGroupBucket {
    std::string group_name;
    std::vector<TaggedClip> clips;
};

class ClipSorterFilter {
public:
    static bool matchesFilter(const TaggedClip& clip, const ClipFilterCriteria& filter);

    static std::vector<TaggedClip> filterAndSort(
        const std::vector<TaggedClip>& clips,
        const ClipFilterCriteria& filter,
        ClipSortRule sort_rule,
        const std::vector<std::string>& phase_sort_order
    );

    static std::vector<ClipGroupBucket> groupClips(
        const std::vector<TaggedClip>& clips,
        const ClipFilterCriteria& filter,
        ClipSortRule intra_group_sort,
        const std::vector<std::string>& phase_sort_order
    );

    // Auto-sorts all clips by sort_rule + phase_sort_order and writes sequential manual_sort_order
    // via ClipManager::reorderClips (undoable).
    static Result<void> applyAutoSortToManualIndices(
        ClipManager& clip_manager,
        ClipSortRule sort_rule,
        const std::vector<std::string>& phase_sort_order
    );

    static int phaseOrderIndex(
        const std::string& group_name,
        const std::vector<std::string>& phase_sort_order
    );
};

} // namespace replaylark
