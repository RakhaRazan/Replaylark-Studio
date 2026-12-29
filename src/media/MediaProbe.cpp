#include "media/MediaProbe.hpp"

#include "media/FfmpegRaii.hpp"

#include <cmath>
#include <filesystem>
#include <string>

namespace replaylark::media {

namespace {

std::string normalizeContainerName(const AVFormatContext* fmt, const std::filesystem::path& path) {
    if (fmt != nullptr && fmt->iformat != nullptr && fmt->iformat->name != nullptr) {
        const std::string raw(fmt->iformat->name);
        // FFmpeg reports comma-separated aliases like "mov,mp4,m4a,3gp,3g2,mj2".
        // Prefer the file extension when it matches one of the format aliases.
        std::string ext = PortablePaths::wideToUtf8(path.extension().wstring());
        if (!ext.empty() && ext[0] == '.') {
            ext.erase(0, 1);
        }
        for (char& ch : ext) {
            if (ch >= 'A' && ch <= 'Z') {
                ch = static_cast<char>(ch - 'A' + 'a');
            }
        }
        if (!ext.empty()) {
            size_t pos = 0;
            while (pos < raw.size()) {
                size_t comma = raw.find(',', pos);
                const std::string token = (comma == std::string::npos)
                    ? raw.substr(pos)
                    : raw.substr(pos, comma - pos);
                if (token == ext) {
                    return ext;
                }
                if (comma == std::string::npos) {
                    break;
                }
                pos = comma + 1;
            }
        }
        const size_t first_comma = raw.find(',');
        return (first_comma == std::string::npos) ? raw : raw.substr(0, first_comma);
    }
    return "unknown";
}

bool detectBt709(const AVCodecParameters* par) noexcept {
    if (par == nullptr) {
        return true;
    }
    switch (par->color_space) {
        case AVCOL_SPC_BT709:
            return true;
        case AVCOL_SPC_BT470BG:
        case AVCOL_SPC_SMPTE170M:
        case AVCOL_SPC_SMPTE240M:
            return false;
        default:
            // Standard heuristic when container omits VUI color_space metadata:
            // HD (>= 720p) defaults to BT.709, SD defaults to BT.601.
            return (par->width >= 1280 || par->height >= 720);
    }
}

} // namespace

Result<MediaInfo> MediaProbe::probe(const std::filesystem::path& path) {
    auto fmt_res = openInputFormat(path);
    if (!fmt_res.ok()) {
        return Result<MediaInfo>::failure(fmt_res.error().code, fmt_res.error().message);
    }
    AvFormatPtr fmt = std::move(fmt_res.value());

    const int video_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (video_idx < 0) {
        return Result<MediaInfo>::failure(
            ErrorCode::ParseError,
            "No decodable video stream found in media file"
        );
    }

    const AVStream* vstream = fmt->streams[video_idx];
    if (vstream == nullptr || vstream->codecpar == nullptr) {
        return Result<MediaInfo>::failure(
            ErrorCode::ParseError,
            "Invalid video stream codec parameters"
        );
    }

    const AVCodecParameters* vpar = vstream->codecpar;
    if (vpar->width <= 0 || vpar->height <= 0) {
        return Result<MediaInfo>::failure(
            ErrorCode::ParseError,
            "Video stream has invalid dimensions (" +
                std::to_string(vpar->width) + "x" + std::to_string(vpar->height) + ")"
        );
    }

    MediaInfo info;
    info.container_format = normalizeContainerName(fmt.get(), path);
    info.video_stream_index = video_idx;
    info.width = vpar->width;
    info.height = vpar->height;
    info.color_space_bt709 = detectBt709(vpar);
    info.full_range = (vpar->color_range == AVCOL_RANGE_JPEG);

    const char* vcodec_name = avcodec_get_name(vpar->codec_id);
    info.video_codec = (vcodec_name != nullptr) ? vcodec_name : "unknown";

    // Frame rate & VFR heuristic.
    const AVRational avg_fr = vstream->avg_frame_rate;
    const AVRational r_fr = vstream->r_frame_rate;
    const bool has_avg = (avg_fr.num > 0 && avg_fr.den > 0);
    const bool has_r = (r_fr.num > 0 && r_fr.den > 0);

    if (has_avg) {
        info.fps_num = avg_fr.num;
        info.fps_den = avg_fr.den;
    } else if (has_r) {
        info.fps_num = r_fr.num;
        info.fps_den = r_fr.den;
    } else {
        info.fps_num = 30;
        info.fps_den = 1;
    }

    if (has_avg && has_r) {
        const double avg_fps = av_q2d(avg_fr);
        const double r_fps = av_q2d(r_fr);
        if (std::abs(avg_fps - r_fps) > 0.05) {
            info.is_vfr = true;
        }
    }

    // Duration: prefer container duration, fall back to stream duration.
    if (fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0) {
        info.duration_ms = fmt->duration / (AV_TIME_BASE / 1000);
    } else if (vstream->duration != AV_NOPTS_VALUE && vstream->duration > 0) {
        info.duration_ms = ptsToTimeMs(vstream->duration, vstream->time_base);
    } else {
        info.duration_ms = 0;
    }

    // Audio stream (optional - video-only files are first-class citizens per Audit Gate A5).
    const int audio_idx = av_find_best_stream(fmt.get(), AVMEDIA_TYPE_AUDIO, -1, video_idx, nullptr, 0);
    if (audio_idx >= 0 && fmt->streams[audio_idx] != nullptr && fmt->streams[audio_idx]->codecpar != nullptr) {
        const AVCodecParameters* apar = fmt->streams[audio_idx]->codecpar;
        info.has_audio = true;
        info.audio_stream_index = audio_idx;
        const char* acodec_name = avcodec_get_name(apar->codec_id);
        info.audio_codec = (acodec_name != nullptr) ? acodec_name : "unknown";
        info.audio_sample_rate = apar->sample_rate;
        // FFmpeg 7+ API: use ch_layout.nb_channels (never deprecated channels).
        info.audio_channels = apar->ch_layout.nb_channels;
    } else {
        info.has_audio = false;
        info.audio_stream_index = -1;
        info.audio_codec.clear();
    }

    std::error_code ec;
    const uintmax_t sz = std::filesystem::file_size(path, ec);
    if (!ec) {
        info.file_size_bytes = static_cast<int64_t>(sz);
    }

    return Result<MediaInfo>::success(std::move(info));
}

} // namespace replaylark::media
