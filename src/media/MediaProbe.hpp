#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <filesystem>
#include <string>

namespace replaylark::media {

struct MediaInfo {
    std::string container_format;
    std::string video_codec;
    std::string audio_codec;
    int width = 0;
    int height = 0;
    int fps_num = 30;
    int fps_den = 1;
    bool is_vfr = false;
    TimecodeMs duration_ms = 0;
    bool color_space_bt709 = true;
    bool full_range = false;
    bool has_audio = false;

    int video_stream_index = -1;
    int audio_stream_index = -1;
    int audio_sample_rate = 0;
    int audio_channels = 0;
    int64_t file_size_bytes = 0;

    double fps() const noexcept {
        return (fps_den > 0) ? (static_cast<double>(fps_num) / static_cast<double>(fps_den)) : 0.0;
    }
};

class MediaProbe {
public:
    // Inspects any FFmpeg-supported container (.mp4, .mov, .mkv, .avi, .ts, .m2ts, .mts, .mxf, .webm, etc.).
    // Returns typed errors on missing, 0-byte, or corrupt files and never crashes.
    static Result<MediaInfo> probe(const std::filesystem::path& path);
};

} // namespace replaylark::media
