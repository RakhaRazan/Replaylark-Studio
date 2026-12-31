#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"
#include "media/AudioDecoder.hpp"
#include "media/VideoDecoder.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace replaylark::media {

struct PoolClipSpec {
    std::string clip_id;
    std::filesystem::path media_path;
    TimecodeMs timeline_start_ms = 0;
    TimecodeMs timeline_duration_ms = 0;
    TimecodeMs source_in_ms = 0;
    TimecodeMs source_out_ms = 0;
    bool has_video = true;
    bool has_audio = true;
};

struct DecoderPoolStats {
    size_t active_video_decoders = 0;
    size_t active_audio_decoders = 0;
    size_t total_registered_clips = 0;
    uint64_t dropped_frames = 0;
    uint64_t seek_elisions = 0;
};

// Unified +-1000 ms Active-Window Decoder Pool managing BOTH video and audio clip decoders.
// Enforces bounded memory (< 850 MB RAM) and <= 3 concurrently open video + <= 3 audio decoders
// even on 50+ clip match timelines by suspending distant clips immediately.
class DecoderPool {
public:
    static constexpr TimecodeMs kActiveWindowMarginMs = 1000;
    static constexpr size_t kMaxConcurrentVideoDecoders = 3;
    static constexpr size_t kMaxConcurrentAudioDecoders = 3;

    DecoderPool() = default;
    ~DecoderPool();

    DecoderPool(const DecoderPool&) = delete;
    DecoderPool& operator=(const DecoderPool&) = delete;

    void configure(
        const HardwareCapabilities& hw_caps,
        const std::string& decoder_mode = "auto",
        size_t ring_buffer_frames = 16
    );

    // Registers timeline clips in suspended/metadata-only state.
    void registerClips(const std::vector<PoolClipSpec>& clips);

    // Updates active window around timeline_ms:
    // - Clips outside [start - 1000ms, end + 1000ms] are suspended immediately (video + audio).
    // - Clips inside the window are pre-warmed via wakeup(clamped_source_ms) up to concurrency cap.
    void updatePlayhead(TimecodeMs timeline_ms);

    // Suspends all open decoders immediately (keeps lightweight metadata/PacketIndex resident).
    void suspendAll();

    // Clears all registered clips and shuts down all decoders.
    void clear();

    // Returns the active VideoDecoder for clip_id if awake, or nullptr.
    VideoDecoder* activeVideoDecoder(const std::string& clip_id) const;
    AudioDecoder* activeAudioDecoder(const std::string& clip_id) const;

    bool isClipVideoActive(const std::string& clip_id) const;
    bool isClipAudioActive(const std::string& clip_id) const;

    DecoderPoolStats stats() const;

private:
    struct ClipSlot {
        PoolClipSpec spec;
        std::unique_ptr<VideoDecoder> video;
        std::unique_ptr<AudioDecoder> audio;
        bool video_awake = false;
        bool audio_awake = false;
        bool video_ever_opened = false;
        bool audio_ever_opened = false;
        TimecodeMs last_distance_ms = 0;
    };

    static TimecodeMs distanceToClipMs(const PoolClipSpec& spec, TimecodeMs timeline_ms) noexcept;
    static TimecodeMs clampedSourceMs(const PoolClipSpec& spec, TimecodeMs timeline_ms) noexcept;

    void suspendSlotLocked(ClipSlot& slot);
    void wakeupSlotLocked(ClipSlot& slot, TimecodeMs timeline_ms);

    mutable std::mutex mutex_;
    HardwareCapabilities hw_caps_;
    std::string decoder_mode_ = "auto";
    size_t ring_buffer_frames_ = 16;

    std::vector<std::unique_ptr<ClipSlot>> slots_;
    std::unordered_map<std::string, size_t> slot_index_;
};

} // namespace replaylark::media
