#include "tagging/ClipSorterFilter.hpp"

#include <algorithm>
#include <cctype>
#include <limits>
#include <map>
#include <utility>

namespace replaylark {

namespace {

std::string toLowerAscii(const std::string& input) {
    std::string out = input;
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

bool containsCaseInsensitive(const std::string& haystack, const std::string& needle_lower) {
    if (needle_lower.empty()) {
        return true;
    }
    const std::string hay_lower = toLowerAscii(haystack);
    return hay_lower.find(needle_lower) != std::string::npos;
}

bool clipHasTagCaseInsensitive(const TaggedClip& clip, const std::string& tag_lower) {
    for (const auto& t : clip.custom_tags) {
        if (toLowerAscii(t) == tag_lower) {
            return true;
        }
    }
    return false;
}

std::string effectiveGroupName(const TaggedClip& clip) {
    return clip.group_name.empty() ? clip.category_id : clip.group_name;
}

void sortClipsInPlace(
    std::vector<TaggedClip>& clips,
    ClipSortRule sort_rule,
    const std::vector<std::string>& phase_sort_order
) {
    std::stable_sort(clips.begin(), clips.end(), [&](const TaggedClip& a, const TaggedClip& b) {
        switch (sort_rule) {
            case ClipSortRule::Chronological:
                if (a.in_ms != b.in_ms) return a.in_ms < b.in_ms;
                if (a.out_ms != b.out_ms) return a.out_ms < b.out_ms;
                return a.id < b.id;

            case ClipSortRule::ByPhaseOrder: {
                const int pa = ClipSorterFilter::phaseOrderIndex(
                    effectiveGroupName(a),
                    phase_sort_order
                );
                const int pb = ClipSorterFilter::phaseOrderIndex(
                    effectiveGroupName(b),
                    phase_sort_order
                );
                if (pa != pb) return pa < pb;
                const std::string ga = toLowerAscii(effectiveGroupName(a));
                const std::string gb = toLowerAscii(effectiveGroupName(b));
                if (ga != gb) return ga < gb;
                if (a.in_ms != b.in_ms) return a.in_ms < b.in_ms;
                return a.id < b.id;
            }

            case ClipSortRule::ByLabel: {
                const std::string la = toLowerAscii(a.label);
                const std::string lb = toLowerAscii(b.label);
                if (la != lb) return la < lb;
                if (a.in_ms != b.in_ms) return a.in_ms < b.in_ms;
                return a.id < b.id;
            }

            case ClipSortRule::ManualCustom:
                if (a.manual_sort_order != b.manual_sort_order) {
                    return a.manual_sort_order < b.manual_sort_order;
                }
                if (a.in_ms != b.in_ms) return a.in_ms < b.in_ms;
                return a.id < b.id;
        }
        return a.in_ms < b.in_ms;
    });
}

} // namespace

int ClipSorterFilter::phaseOrderIndex(
    const std::string& group_name,
    const std::vector<std::string>& phase_sort_order
) {
    const std::string target_lower = toLowerAscii(group_name);
    for (size_t i = 0; i < phase_sort_order.size(); ++i) {
        if (toLowerAscii(phase_sort_order[i]) == target_lower) {
            return static_cast<int>(i);
        }
    }
    return std::numeric_limits<int>::max();
}

bool ClipSorterFilter::matchesFilter(const TaggedClip& clip, const ClipFilterCriteria& filter) {
    // 1. Sentiment filter.
    switch (filter.sentiment) {
        case SentimentFilter::All:
            break;
        case SentimentFilter::Positive:
            if (clip.sentiment_flag != SentimentFlag::Positive) return false;
            break;
        case SentimentFilter::Negative:
            if (clip.sentiment_flag != SentimentFlag::Negative) return false;
            break;
        case SentimentFilter::Neutral:
            if (clip.sentiment_flag != SentimentFlag::Neutral) return false;
            break;
    }

    // 2. Group name filter (case-insensitive).
    if (!filter.group_name.empty()) {
        const std::string filter_group_lower = toLowerAscii(filter.group_name);
        const std::string clip_group_lower = toLowerAscii(effectiveGroupName(clip));
        const std::string clip_cat_lower = toLowerAscii(clip.category_id);
        if (clip_group_lower != filter_group_lower && clip_cat_lower != filter_group_lower) {
            return false;
        }
    }

    // 3. Multi-tag filter (AND / OR).
    if (!filter.custom_tags.empty()) {
        if (filter.tag_match_mode == TagMatchMode::AllTagsAnd) {
            for (const auto& req_tag : filter.custom_tags) {
                if (!req_tag.empty() && !clipHasTagCaseInsensitive(clip, toLowerAscii(req_tag))) {
                    return false;
                }
            }
        } else {
            bool any_matched = false;
            for (const auto& req_tag : filter.custom_tags) {
                if (!req_tag.empty() && clipHasTagCaseInsensitive(clip, toLowerAscii(req_tag))) {
                    any_matched = true;
                    break;
                }
            }
            if (!any_matched) {
                return false;
            }
        }
    }

    // 4. Case-insensitive substring search across label and notes.
    if (!filter.search_query.empty()) {
        const std::string needle_lower = toLowerAscii(filter.search_query);
        const bool in_label = containsCaseInsensitive(clip.label, needle_lower);
        const bool in_notes = containsCaseInsensitive(clip.notes, needle_lower);
        if (!in_label && !in_notes) {
            return false;
        }
    }

    return true;
}

std::vector<TaggedClip> ClipSorterFilter::filterAndSort(
    const std::vector<TaggedClip>& clips,
    const ClipFilterCriteria& filter,
    ClipSortRule sort_rule,
    const std::vector<std::string>& phase_sort_order
) {
    std::vector<TaggedClip> out;
    out.reserve(clips.size());
    for (const auto& clip : clips) {
        if (matchesFilter(clip, filter)) {
            out.push_back(clip);
        }
    }
    sortClipsInPlace(out, sort_rule, phase_sort_order);
    return out;
}

std::vector<ClipGroupBucket> ClipSorterFilter::groupClips(
    const std::vector<TaggedClip>& clips,
    const ClipFilterCriteria& filter,
    ClipSortRule intra_group_sort,
    const std::vector<std::string>& phase_sort_order
) {
    std::map<std::string, std::vector<TaggedClip>> grouped;
    for (const auto& clip : clips) {
        if (!matchesFilter(clip, filter)) {
            continue;
        }
        grouped[effectiveGroupName(clip)].push_back(clip);
    }

    std::vector<ClipGroupBucket> buckets;
    buckets.reserve(grouped.size());
    for (auto& [group_name, group_clips] : grouped) {
        sortClipsInPlace(group_clips, intra_group_sort, phase_sort_order);
        buckets.push_back(ClipGroupBucket{group_name, std::move(group_clips)});
    }

    std::stable_sort(
        buckets.begin(),
        buckets.end(),
        [&](const ClipGroupBucket& a, const ClipGroupBucket& b) {
            const int pa = phaseOrderIndex(a.group_name, phase_sort_order);
            const int pb = phaseOrderIndex(b.group_name, phase_sort_order);
            if (pa != pb) {
                return pa < pb;
            }
            return toLowerAscii(a.group_name) < toLowerAscii(b.group_name);
        }
    );

    return buckets;
}

Result<void> ClipSorterFilter::applyAutoSortToManualIndices(
    ClipManager& clip_manager,
    ClipSortRule sort_rule,
    const std::vector<std::string>& phase_sort_order
) {
    std::vector<TaggedClip> sorted = clip_manager.clips();
    sortClipsInPlace(sorted, sort_rule, phase_sort_order);

    std::vector<std::pair<std::string, int>> new_orders;
    new_orders.reserve(sorted.size());
    for (size_t i = 0; i < sorted.size(); ++i) {
        new_orders.emplace_back(sorted[i].id, static_cast<int>(i));
    }
    return clip_manager.reorderClips(new_orders);
}

} // namespace replaylark
