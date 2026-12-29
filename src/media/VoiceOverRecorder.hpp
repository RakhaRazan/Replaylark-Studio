#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <filesystem>
#include <memory>
#include <string>
#include <vector>

namespace replaylark::media {

struct CaptureDeviceInfo {
    std::string id;
    std::string name;
    bool is_default = false;
};

struct VoiceOverConfig {
    uint32_t sample_rate = 48000;
    uint32_t channels = 1;       // 1 = Mono (default), 2 = Stereo
    bool use_float32 = false;    // false = 16-bit PCM (s16), true = 32-bit float (f32)
    std::string device_id;       // Empty = system default capture device
};

// WASAPI microphone voice-over recorder powered by miniaudio (ma_device_type_capture).
// Writes clean PCM .wav files atomically (<path>.tmp -> MoveFileExW) and fails gracefully
// when no microphone is connected.
class VoiceOverRecorder {
public:
    VoiceOverRecorder();
    ~VoiceOverRecorder() noexcept;

    VoiceOverRecorder(const VoiceOverRecorder&) = delete;
    VoiceOverRecorder& operator=(const VoiceOverRecorder&) = delete;

    // Generates <project_dir>/voiceovers/vo_<YYYYMMDD_HHMMSS_mmm>.wav.
    static std::filesystem::path buildDefaultOutputPath(const std::filesystem::path& project_dir);

    // Enumerates available WASAPI capture devices without throwing or crashing in headless setups.
    Result<std::vector<CaptureDeviceInfo>> listCaptureDevices() const;

    // Begins live capture to <out_path>.tmp; call stopRecording() to finalize atomically.
    Result<void> startRecording(
        const std::filesystem::path& out_path,
        const VoiceOverConfig& config = {}
    );

    // Stops capture, finalizes WAV header, and atomically moves .tmp -> out_path.
    Result<std::filesystem::path> stopRecording();

    bool isRecording() const noexcept;

    // Live input peak meter level in [0.0, 1.0].
    float peakLevel() const noexcept;

    // Elapsed recorded duration in milliseconds.
    TimecodeMs recordedDurationMs() const noexcept;

    // Utility for atomic PCM WAV file creation (used internally and testable in headless CI).
    static Result<void> writeWavFileAtomic(
        const std::filesystem::path& out_path,
        const void* pcm_data,
        size_t pcm_bytes,
        uint32_t sample_rate,
        uint32_t channels,
        bool is_float32
    );

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace replaylark::media
