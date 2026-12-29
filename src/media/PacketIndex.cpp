#include "media/PacketIndex.hpp"

#include "media/FfmpegRaii.hpp"

#include <algorithm>
#include <cmath>
#include <limits>

namespace replaylark::media {

void PacketIndex::finalizeIndex() {
    keyframe_indices_.clear();
    is_vfr_ = false;
    duration_ms_ = 0;

    if (entries_.empty()) {
        return;
    }

    // Sort by presentation timestamp (PTS) so B-frame decode-order packets
    // are strictly ordered in presentation order.
    std::stable_sort(
        entries_.begin(),
        entries_.end(),
        [](const PacketIndexEntry& a, const PacketIndexEntry& b) {
            if (a.pts_ticks != b.pts_ticks) {
                return a.pts_ticks < b.pts_ticks;
            }
            return a.dts_ticks < b.dts_ticks;
        }
    );

    int64_t min_delta = std::numeric_limits<int64_t>::max();
    int64_t max_delta = 0;

    for (size_t i = 0; i < entries_.size(); ++i) {
        entries_[i].frame_index = static_cast<int64_t>(i);
        if (entries_[i].is_keyframe) {
            keyframe_indices_.push_back(entries_[i].frame_index);
        }
        if (i > 0) {
            const int64_t delta = entries_[i].pts_ticks - entries_[i - 1].pts_ticks;
            if (delta > 0) {
                if (delta < min_delta) {
                    min_delta = delta;
                }
                if (delta > max_delta) {
                    max_delta = delta;
                }
            }
        }
    }

    // Guarantee frame 0 is treated as a seek anchor if container omitted keyframe flags.
    if (keyframe_indices_.empty()) {
        entries_[0].is_keyframe = true;
        keyframe_indices_.push_back(0);
    }

    if (entries_.size() >= 3 &&
        min_delta < std::numeric_limits<int64_t>::max() &&
        min_delta > 0) {
        // Detect VFR when frame interval varies by more than 15%.
        const double ratio = static_cast<double>(max_delta) / static_cast<double>(min_delta);
        if (ratio > 1.15) {
            is_vfr_ = true;
        }
    }

    duration_ms_ = entries_.back().time_ms;
    if (entries_.size() >= 2) {
        const TimecodeMs last_step =
            entries_.back().time_ms - entries_[entries_.size() - 2].time_ms;
        if (last_step > 0) {
            duration_ms_ += last_step;
        }
    }
}

Result<PacketIndex> PacketIndex::buildFromFile(
    const std::filesystem::path& path,
    int video_stream_index
) {
    auto fmt_res = openInputFormat(path);
    if (!fmt_res.ok()) {
        return Result<PacketIndex>::failure(fmt_res.error().code, fmt_res.error().message);
    }
    AvFormatPtr fmt = std::move(fmt_res.value());

    int stream_idx = video_stream_index;
    if (stream_idx < 0) {
        stream_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    }
    if (stream_idx < 0 || static_cast<unsigned int>(stream_idx) >= fmt->nb_streams) {
        return Result<PacketIndex>::failure(
            ErrorCode::ParseError,
            "No valid video stream found for packet indexing"
        );
    }

    const AVStream* vstream = fmt->streams[stream_idx];
    if (vstream == nullptr) {
        return Result<PacketIndex>::failure(
            ErrorCode::ParseError,
            "Null video stream during packet indexing"
        );
    }

    AvPacketPtr pkt = makeAvPacket();
    if (!pkt) {
        return Result<PacketIndex>::failure(
            ErrorCode::InternalError,
            "Failed to allocate AVPacket"
        );
    }

    const AVRational tb = vstream->time_base;
    PacketIndex index;
    index.stream_index_ = stream_idx;
    index.time_base_num_ = (tb.num > 0) ? tb.num : 1;
    index.time_base_den_ = (tb.den > 0) ? tb.den : 1000;

    int64_t fallback_pts = 0;
    int64_t last_duration = (tb.den > 0 && tb.num > 0)
        ? av_rescale_q(1, AVRational{1, 30}, tb)
        : 33;
    if (last_duration <= 0) {
        last_duration = 1;
    }

    while (true) {
        const int read_ret = av_read_frame(fmt.get(), pkt.get());
        if (read_ret == AVERROR_EOF) {
            break;
        }
        if (read_ret < 0) {
            // Stop cleanly on truncated tail if we already indexed valid frames,
            // otherwise propagate parse error.
            if (index.entries_.empty()) {
                return Result<PacketIndex>::failure(
                    ErrorCode::ParseError,
                    "av_read_frame failed while building packet index: " +
                        ffmpegErrorToString(read_ret)
                );
            }
            break;
        }

        if (pkt->stream_index == stream_idx) {
            PacketIndexEntry entry;
            int64_t pts = pkt->pts;
            int64_t dts = pkt->dts;
            if (pts == AV_NOPTS_VALUE && dts != AV_NOPTS_VALUE) {
                pts = dts;
            } else if (pts == AV_NOPTS_VALUE && dts == AV_NOPTS_VALUE) {
                pts = fallback_pts;
                dts = fallback_pts;
            }
            if (dts == AV_NOPTS_VALUE) {
                dts = pts;
            }
            if (pkt->duration > 0) {
                last_duration = pkt->duration;
            }
            fallback_pts = pts + last_duration;

            entry.pts_ticks = pts;
            entry.dts_ticks = dts;
            entry.byte_offset = (pkt->pos >= 0) ? pkt->pos : 0;
            entry.is_keyframe = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
            index.entries_.push_back(entry);
        }

        av_packet_unref(pkt.get());
    }

    if (index.entries_.empty()) {
        return Result<PacketIndex>::failure(
            ErrorCode::ParseError,
            "Video stream contains zero packets"
        );
    }

    // Sort by PTS first so we know the earliest presentation timestamp.
    std::stable_sort(
        index.entries_.begin(),
        index.entries_.end(),
        [](const PacketIndexEntry& a, const PacketIndexEntry& b) {
            if (a.pts_ticks != b.pts_ticks) {
                return a.pts_ticks < b.pts_ticks;
            }
            return a.dts_ticks < b.dts_ticks;
        }
    );

    const int64_t base_pts = index.entries_.front().pts_ticks;
    for (auto& e : index.entries_) {
        e.time_ms = ptsToTimeMs(e.pts_ticks - base_pts, tb);
        if (e.time_ms < 0) {
            e.time_ms = 0;
        }
    }

    index.finalizeIndex();
    return Result<PacketIndex>::success(std::move(index));
}

Result<PacketIndex> PacketIndex::buildFromEntries(
    std::vector<PacketIndexEntry> entries,
    int stream_index,
    int time_base_num,
    int time_base_den
) {
    if (entries.empty()) {
        return Result<PacketIndex>::failure(
            ErrorCode::InvalidArgument,
            "Cannot build PacketIndex from empty entries"
        );
    }

    PacketIndex index;
    index.entries_ = std::move(entries);
    index.stream_index_ = stream_index;
    index.time_base_num_ = (time_base_num > 0) ? time_base_num : 1;
    index.time_base_den_ = (time_base_den > 0) ? time_base_den : 1000;
    index.finalizeIndex();
    return Result<PacketIndex>::success(std::move(index));
}

Result<void> PacketIndex::saveToDatabase(
    ProjectDatabase& db,
    const std::string& media_id
) const {
    if (!db.isOpen()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "ProjectDatabase is not open"
        );
    }
    if (media_id.empty()) {
        return Result<void>::failure(
            ErrorCode::InvalidArgument,
            "media_id must not be empty"
        );
    }

    std::vector<PacketIndexRow> rows;
    rows.reserve(entries_.size());
    for (const auto& e : entries_) {
        PacketIndexRow row;
        row.media_id = media_id;
        row.stream_index = stream_index_;
        row.frame_number = e.frame_index;
        row.pts = e.pts_ticks;
        row.dts = e.dts_ticks;
        row.time_ms = e.time_ms;
        row.byte_offset = e.byte_offset;
        row.is_keyframe = e.is_keyframe;
        rows.push_back(std::move(row));
    }

    return db.insertPacketIndexBatch(rows);
}

Result<PacketIndex> PacketIndex::loadFromDatabase(
    const ProjectDatabase& db,
    const std::string& media_id,
    int stream_index,
    int time_base_num,
    int time_base_den
) {
    auto rows_res = db.queryPacketIndex(media_id, stream_index);
    if (!rows_res.ok()) {
        return Result<PacketIndex>::failure(rows_res.error().code, rows_res.error().message);
    }
    const auto& rows = rows_res.value();
    if (rows.empty()) {
        return Result<PacketIndex>::failure(
            ErrorCode::NotFound,
            "No cached packet index found in database for media_id=" + media_id
        );
    }

    std::vector<PacketIndexEntry> entries;
    entries.reserve(rows.size());
    for (const auto& row : rows) {
        PacketIndexEntry e;
        e.frame_index = row.frame_number;
        e.pts_ticks = row.pts;
        e.dts_ticks = row.dts;
        e.time_ms = row.time_ms;
        e.byte_offset = row.byte_offset;
        e.is_keyframe = row.is_keyframe;
        entries.push_back(e);
    }

    return buildFromEntries(std::move(entries), stream_index, time_base_num, time_base_den);
}

int64_t PacketIndex::frameForTimeMs(TimecodeMs ms) const noexcept {
    if (entries_.empty()) {
        return -1;
    }
    if (ms <= entries_.front().time_ms) {
        return 0;
    }
    if (ms >= entries_.back().time_ms) {
        return static_cast<int64_t>(entries_.size() - 1);
    }

    // upper_bound finds first entry with time_ms > ms; previous entry is active at ms.
    const auto it = std::upper_bound(
        entries_.begin(),
        entries_.end(),
        ms,
        [](TimecodeMs target, const PacketIndexEntry& e) {
            return target < e.time_ms;
        }
    );

    if (it == entries_.begin()) {
        return 0;
    }
    return static_cast<int64_t>(std::distance(entries_.begin(), it) - 1);
}

TimecodeMs PacketIndex::timeMsForFrame(int64_t frame_index) const noexcept {
    if (entries_.empty()) {
        return 0;
    }
    const int64_t clamped = std::clamp<int64_t>(
        frame_index,
        0,
        static_cast<int64_t>(entries_.size() - 1)
    );
    return entries_[static_cast<size_t>(clamped)].time_ms;
}

int64_t PacketIndex::nearestKeyframeBefore(int64_t frame_index) const noexcept {
    if (entries_.empty()) {
        return -1;
    }
    if (keyframe_indices_.empty()) {
        return 0;
    }
    const int64_t clamped = std::clamp<int64_t>(
        frame_index,
        0,
        static_cast<int64_t>(entries_.size() - 1)
    );

    const auto it = std::upper_bound(
        keyframe_indices_.begin(),
        keyframe_indices_.end(),
        clamped
    );
    if (it == keyframe_indices_.begin()) {
        return 0;
    }
    return *(it - 1);
}

int64_t PacketIndex::frameForPtsTicks(int64_t pts_ticks) const noexcept {
    if (entries_.empty()) {
        return -1;
    }
    if (pts_ticks <= entries_.front().pts_ticks) {
        return 0;
    }
    if (pts_ticks >= entries_.back().pts_ticks) {
        return static_cast<int64_t>(entries_.size() - 1);
    }

    const auto it = std::lower_bound(
        entries_.begin(),
        entries_.end(),
        pts_ticks,
        [](const PacketIndexEntry& e, int64_t target) {
            return e.pts_ticks < target;
        }
    );

    if (it == entries_.end()) {
        return static_cast<int64_t>(entries_.size() - 1);
    }
    if (it == entries_.begin()) {
        return 0;
    }

    // Pick whichever neighbor (it or it-1) is closer to pts_ticks.
    const auto prev = it - 1;
    const int64_t dist_curr = std::llabs(it->pts_ticks - pts_ticks);
    const int64_t dist_prev = std::llabs(pts_ticks - prev->pts_ticks);
    const auto best = (dist_prev <= dist_curr) ? prev : it;
    return static_cast<int64_t>(std::distance(entries_.begin(), best));
}

} // namespace replaylark::media
