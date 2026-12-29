#pragma once

#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace replaylark::media {

struct PacketIndexEntry {
    int64_t frame_index = 0;
    int64_t pts_ticks = 0;
    int64_t dts_ticks = 0;
    TimecodeMs time_ms = 0;
    int64_t byte_offset = 0;
    bool is_keyframe = false;
};

class PacketIndex {
public:
    // Demuxes video packet headers only (zero pixel decoding) to build a PTS-sorted index.
    static Result<PacketIndex> buildFromFile(
        const std::filesystem::path& path,
        int video_stream_index = -1
    );

    // Builds an index directly from pre-populated entries (sorts by pts_ticks and indexes keyframes).
    static Result<PacketIndex> buildFromEntries(
        std::vector<PacketIndexEntry> entries,
        int stream_index = 0,
        int time_base_num = 1,
        int time_base_den = 1000
    );

    // Persists the index into SQLite via ProjectDatabase::insertPacketIndexBatch.
    Result<void> saveToDatabase(
        ProjectDatabase& db,
        const std::string& media_id
    ) const;

    // Reloads a previously persisted index from SQLite.
    static Result<PacketIndex> loadFromDatabase(
        const ProjectDatabase& db,
        const std::string& media_id,
        int stream_index,
        int time_base_num = 1,
        int time_base_den = 1000
    );

    // O(log N) lookup: returns the frame_index active at the given presentation timestamp (ms).
    // Returns -1 if the index is empty.
    int64_t frameForTimeMs(TimecodeMs ms) const noexcept;

    // O(1) lookup: returns presentation timestamp (ms) for frame_index (clamped to valid range).
    // Returns 0 if the index is empty.
    TimecodeMs timeMsForFrame(int64_t frame_index) const noexcept;

    // O(log K) lookup: returns the nearest keyframe frame_index <= frame_index.
    // Returns 0 if no keyframe precedes frame_index, or -1 if the index is empty.
    int64_t nearestKeyframeBefore(int64_t frame_index) const noexcept;

    // O(log N) lookup: maps a raw stream PTS tick back to the closest frame_index.
    // Returns -1 if the index is empty.
    int64_t frameForPtsTicks(int64_t pts_ticks) const noexcept;

    bool empty() const noexcept { return entries_.empty(); }
    size_t size() const noexcept { return entries_.size(); }
    const std::vector<PacketIndexEntry>& entries() const noexcept { return entries_; }
    const PacketIndexEntry& entry(int64_t frame_index) const noexcept {
        return entries_[static_cast<size_t>(frame_index)];
    }
    const std::vector<int64_t>& keyframeIndices() const noexcept { return keyframe_indices_; }

    int streamIndex() const noexcept { return stream_index_; }
    int timeBaseNum() const noexcept { return time_base_num_; }
    int timeBaseDen() const noexcept { return time_base_den_; }
    bool isVfr() const noexcept { return is_vfr_; }
    TimecodeMs durationMs() const noexcept { return duration_ms_; }

private:
    void finalizeIndex();

    std::vector<PacketIndexEntry> entries_;
    std::vector<int64_t> keyframe_indices_;
    int stream_index_ = 0;
    int time_base_num_ = 1;
    int time_base_den_ = 1000;
    bool is_vfr_ = false;
    TimecodeMs duration_ms_ = 0;
};

} // namespace replaylark::media
