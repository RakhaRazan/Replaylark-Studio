#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/Types.hpp"
#include "media/FfmpegRaii.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace replaylark::render {

enum class VideoContainer : int {
    Mp4 = 0,
    Mkv = 1,
    Mov = 2,
    Webm = 3
};

enum class VideoCodecPreference : int {
    AutoH264 = 0,
    H264 = 1,
    H265 = 2
};

struct VideoEncoderConfig {
    std::filesystem::path output_path;
    int width = 1920;
    int height = 1080;
    int fps_num = 30;
    int fps_den = 1;
    int64_t video_bitrate_bps = 8000000;

    VideoContainer container = VideoContainer::Mp4;
    VideoCodecPreference codec_pref = VideoCodecPreference::AutoH264;
    std::string preferred_encoder; // "", "auto", "nvenc", "amf", "qsv", "libopenh264"

    bool include_audio = true;
    int audio_sample_rate = 48000;
    int audio_channels = 2;
    int64_t audio_bitrate_bps = 192000;

    HardwareCapabilities hw_caps;
};

struct AudioMixTrackInput {
    const float* stereo_interleaved = nullptr; // 48000 Hz stereo float (2 floats/frame)
    size_t frame_count = 0;
    float gain = 1.0f;
    bool muted = false;
};

// Multi-format LGPL video & audio muxer/encoder.
// Hardware-first LGPL fallback order:
//   H.264: h264_nvenc -> h264_amf -> h264_qsv -> libopenh264 (ZERO GPL libx264)
//   H.265: hevc_nvenc -> hevc_amf -> hevc_qsv -> H.264 fallback
// Audio uses FFmpeg 7+ AVChannelLayout + swr_alloc_set_opts2 -> AAC (48 kHz stereo).
class VideoEncoder {
public:
    VideoEncoder() = default;
    ~VideoEncoder() noexcept { abort(); }

    VideoEncoder(const VideoEncoder&) = delete;
    VideoEncoder& operator=(const VideoEncoder&) = delete;

    static VideoContainer containerFromExtension(const std::filesystem::path& path) noexcept;
    static const char* ffmpegFormatName(VideoContainer container) noexcept;

    // Mixes multiple 48 kHz stereo float tracks (original video audio + music + voice-over)
    // with per-track gain and soft clipping.
    static void mixAudioTracks(
        const std::vector<AudioMixTrackInput>& tracks,
        size_t frame_count,
        std::vector<float>& out_stereo_interleaved
    );

    Result<void> open(const VideoEncoderConfig& config);

    // Pushes one top-down RGBA8 frame (width * height * 4 bytes) at monotonic frame_index.
    Result<void> pushVideoFrameRgba(const uint8_t* rgba, int stride_bytes, int64_t frame_index);

    // Pushes 48 kHz stereo float interleaved audio frames (2 floats per frame).
    Result<void> pushAudioSamples(const float* stereo_interleaved, size_t frame_count);

    // Flushes encoders, writes container trailer, and atomically renames .tmp -> output_path.
    Result<void> finalize();

    // Immediately closes FFmpeg handles and deletes the .tmp output file.
    void abort() noexcept;

    bool isOpen() const noexcept { return is_open_; }
    const std::string& activeVideoEncoderName() const noexcept { return active_video_encoder_; }
    const std::string& activeAudioEncoderName() const noexcept { return active_audio_encoder_; }
    const std::filesystem::path& outputPath() const noexcept { return target_path_; }

private:
    std::vector<std::string> buildCandidateEncoderList(const VideoEncoderConfig& config) const;
    Result<void> openVideoStream(const VideoEncoderConfig& config);
    Result<void> openAudioStream(const VideoEncoderConfig& config);
    Result<void> drainVideoPackets();
    Result<void> drainAudioPackets();
    Result<void> encodeAudioChunk(const float* stereo_interleaved, int frame_count);

    VideoEncoderConfig config_;
    std::filesystem::path target_path_;
    std::filesystem::path tmp_path_;

    media::AvOutputFormatPtr format_ctx_;
    AVStream* video_stream_ = nullptr;
    AVStream* audio_stream_ = nullptr;

    media::AvCodecCtxPtr video_enc_ctx_;
    media::AvCodecCtxPtr audio_enc_ctx_;
    media::SwsCtxPtr sws_ctx_;
    media::SwrCtxPtr swr_ctx_;

    media::AvFramePtr video_frame_;
    media::AvFramePtr audio_frame_;
    media::AvPacketPtr packet_;

    std::string active_video_encoder_;
    std::string active_audio_encoder_;

    std::vector<float> audio_fifo_;
    int64_t next_video_pts_ = 0;
    int64_t next_audio_pts_ = 0;

    bool is_open_ = false;
    bool finalized_ = false;
};

} // namespace replaylark::render
