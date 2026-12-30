#include "media/DecoderPool.hpp"

#include <algorithm>
#include <cmath>

namespace replaylark::media {

DecoderPool::~DecoderPool() {
    clear();
}

void DecoderPool::configure(
    const HardwareCapabilities& hw_caps,
    const std::string& decoder_mode,
    size_t ring_buffer_frames
) {
    std::lock_guard<std::mutex> lock(mutex_);
    hw_caps_ = hw_caps;
    decoder_mode_ = decoder_mode;
    ring_buffer_frames_ = std::clamp<size_t>(ring_buffer_frames, 12, 24);
}

void DecoderPool::registerClips(const std::vector<PoolClipSpec>& clips) {
    std::lock_guard<std::mutex> lock(mutex_);
    slots_.clear();
    slot_index_.clear();
    slots_.reserve(clips.size());

    for (const auto& spec : clips) {
        auto slot = std::make_unique<ClipSlot>();
        slot->spec = spec;
        const size_t idx = slots_.size();
        slot_index_[spec.clip_id] = idx;
        slots_.push_back(std::move(slot));
    }
}

TimecodeMs DecoderPool::distanceToClipMs(const PoolClipSpec& spec, TimecodeMs timeline_ms) noexcept {
    const TimecodeMs start = spec.timeline_start_ms;
    const TimecodeMs end = spec.timeline_start_ms + std::max<TimecodeMs>(0, spec.timeline_duration_ms);
    if (timeline_ms < start) {
        return start - timeline_ms;
    }
    if (timeline_ms > end) {
        return timeline_ms - end;
    }
    return 0;
}

TimecodeMs DecoderPool::clampedSourceMs(const PoolClipSpec& spec, TimecodeMs timeline_ms) noexcept {
    const TimecodeMs rel = std::max<TimecodeMs>(0, timeline_ms - spec.timeline_start_ms);
    const TimecodeMs raw = spec.source_in_ms + rel;
    if (spec.source_out_ms > spec.source_in_ms) {
        return std::clamp<TimecodeMs>(raw, spec.source_in_ms, spec.source_out_ms);
    }
    return std::max<TimecodeMs>(0, raw);
}

void DecoderPool::suspendSlotLocked(ClipSlot& slot) {
    if (slot.video && slot.video_awake) {
        slot.video->suspend();
    }
    slot.video_awake = false;

    if (slot.audio && slot.audio_awake) {
        slot.audio->suspend();
    }
    slot.audio_awake = false;
}

void DecoderPool::wakeupSlotLocked(ClipSlot& slot, TimecodeMs timeline_ms) {
    const TimecodeMs src_ms = clampedSourceMs(slot.spec, timeline_ms);

    if (slot.spec.has_video && !slot.video_awake) {
        if (slot.spec.media_path.empty()) {
            // Virtual/synthetic clip mode for fast unit testing.
            slot.video_awake = true;
        } else {
            if (!slot.video) {
                slot.video = std::make_unique<VideoDecoder>();
            }
            if (!slot.video_ever_opened) {
                auto res = slot.video->open(
                    slot.spec.media_path,
                    hw_caps_,
                    decoder_mode_,
                    ring_buffer_frames_
                );
                if (res.ok()) {
                    slot.video_ever_opened = true;
                    slot.video_awake = true;
                    if (src_ms > 0) {
                        (void)slot.video->seekToTimeMs(src_ms);
                    }
                }
            } else {
                auto res = slot.video->wakeup(src_ms);
                if (res.ok()) {
                    slot.video_awake = true;
                }
            }
        }
    }

    if (slot.spec.has_audio && !slot.audio_awake) {
        if (slot.spec.media_path.empty()) {
            slot.audio_awake = true;
        } else {
            if (!slot.audio) {
                slot.audio = std::make_unique<AudioDecoder>();
            }
            if (!slot.audio_ever_opened) {
                auto res = slot.audio->open(slot.spec.media_path);
                if (res.ok()) {
                    slot.audio_ever_opened = true;
                    if (slot.audio->hasAudio()) {
                        slot.audio_awake = true;
                        if (src_ms > 0) {
                            slot.audio->seekToTimeMs(src_ms);
                        }
                    }
                }
            } else if (slot.audio->hasAudio()) {
                auto res = slot.audio->wakeup(src_ms);
                if (res.ok()) {
                    slot.audio_awake = true;
                }
            }
        }
    }
}

void DecoderPool::updatePlayhead(TimecodeMs timeline_ms) {
    std::lock_guard<std::mutex> lock(mutex_);

    // 1. Identify in-window candidates and immediately suspend out-of-window clips (both video & audio).
    std::vector<ClipSlot*> in_window;
    in_window.reserve(8);

    for (auto& slot_ptr : slots_) {
        ClipSlot& slot = *slot_ptr;
        const TimecodeMs dist = distanceToClipMs(slot.spec, timeline_ms);
        slot.last_distance_ms = dist;

        if (dist > kActiveWindowMarginMs) {
            if (slot.video_awake || slot.audio_awake) {
                suspendSlotLocked(slot);
            }
        } else {
            in_window.push_back(&slot);
        }
    }

    // 2. Sort in-window clips by proximity to playhead (closest first).
    std::sort(in_window.begin(), in_window.end(), [](const ClipSlot* a, const ClipSlot* b) {
        if (a->last_distance_ms != b->last_distance_ms) {
            return a->last_distance_ms < b->last_distance_ms;
        }
        return a->spec.timeline_start_ms < b->spec.timeline_start_ms;
    });

    // 3. Enforce strict concurrency caps (<= 3 video, <= 3 audio) — suspend excess farthest clips.
    size_t allowed_v = 0;
    size_t allowed_a = 0;
    for (ClipSlot* slot : in_window) {
        const bool keep_v = slot->spec.has_video && (allowed_v < kMaxConcurrentVideoDecoders);
        const bool keep_a = slot->spec.has_audio && (allowed_a < kMaxConcurrentAudioDecoders);

        if (!keep_v && slot->video_awake) {
            if (slot->video) {
                slot->video->suspend();
            }
            slot->video_awake = false;
        }
        if (!keep_a && slot->audio_awake) {
            if (slot->audio) {
                slot->audio->suspend();
            }
            slot->audio_awake = false;
        }

        if (keep_v) ++allowed_v;
        if (keep_a) ++allowed_a;
    }

    // 4. Pre-warm allowed clips entering the window.
    allowed_v = 0;
    allowed_a = 0;
    for (ClipSlot* slot : in_window) {
        const bool want_v = slot->spec.has_video && (allowed_v < kMaxConcurrentVideoDecoders);
        const bool want_a = slot->spec.has_audio && (allowed_a < kMaxConcurrentAudioDecoders);
        if (want_v) ++allowed_v;
        if (want_a) ++allowed_a;
        if (want_v || want_a) {
            wakeupSlotLocked(*slot, timeline_ms);
        }
    }
}

void DecoderPool::suspendAll() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& slot_ptr : slots_) {
        suspendSlotLocked(*slot_ptr);
    }
}

void DecoderPool::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    for (auto& slot_ptr : slots_) {
        if (slot_ptr->video) {
            slot_ptr->video->close();
        }
        if (slot_ptr->audio) {
            slot_ptr->audio->close();
        }
    }
    slots_.clear();
    slot_index_.clear();
}

VideoDecoder* DecoderPool::activeVideoDecoder(const std::string& clip_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = slot_index_.find(clip_id);
    if (it == slot_index_.end()) return nullptr;
    const auto& slot = slots_[it->second];
    return (slot->video_awake && slot->video) ? slot->video.get() : nullptr;
}

AudioDecoder* DecoderPool::activeAudioDecoder(const std::string& clip_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = slot_index_.find(clip_id);
    if (it == slot_index_.end()) return nullptr;
    const auto& slot = slots_[it->second];
    return (slot->audio_awake && slot->audio) ? slot->audio.get() : nullptr;
}

bool DecoderPool::isClipVideoActive(const std::string& clip_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = slot_index_.find(clip_id);
    if (it == slot_index_.end()) return false;
    return slots_[it->second]->video_awake;
}

bool DecoderPool::isClipAudioActive(const std::string& clip_id) const {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = slot_index_.find(clip_id);
    if (it == slot_index_.end()) return false;
    return slots_[it->second]->audio_awake;
}

DecoderPoolStats DecoderPool::stats() const {
    std::lock_guard<std::mutex> lock(mutex_);
    DecoderPoolStats out;
    out.total_registered_clips = slots_.size();
    for (const auto& slot_ptr : slots_) {
        if (slot_ptr->video_awake) {
            ++out.active_video_decoders;
        }
        if (slot_ptr->audio_awake) {
            ++out.active_audio_decoders;
        }
        if (slot_ptr->video) {
            out.dropped_frames += slot_ptr->video->droppedFrameCount();
            out.seek_elisions += slot_ptr->video->seekElisionCount();
        }
    }
    return out;
}

} // namespace replaylark::media
