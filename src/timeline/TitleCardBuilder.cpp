#include "timeline/TitleCardBuilder.hpp"
#include "core/PortablePaths.hpp"
#include "timeline/TimelineOperations.hpp"

#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <algorithm>
#include <cctype>
#include <fstream>
#include <vector>

namespace replaylark::timeline {

namespace {

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return s;
}

bool isPureAsciiPath(const std::wstring& wide) noexcept {
    for (wchar_t ch : wide) {
        if (ch > 127) {
            return false;
        }
    }
    return wide.size() < 240;
}

std::string nextUniqueId(const std::vector<TimelineStrip>& strips, const std::string& prefix) {
    for (int idx = 1; idx < 1000000; ++idx) {
        const std::string candidate = prefix + "_" + std::to_string(idx);
        const bool exists = std::any_of(
            strips.begin(),
            strips.end(),
            [&candidate](const TimelineStrip& s) { return s.id == candidate; }
        );
        if (!exists) {
            return candidate;
        }
    }
    return prefix + "_overflow";
}

// Snaps normalized coordinates onto canvas center guides (0.5) when within snap tolerance.
Vec2 snapToCanvasCenterGuides(Vec2 norm_pos, float threshold = 0.02f) noexcept {
    if (std::abs(norm_pos.x - 0.5f) <= threshold) {
        norm_pos.x = 0.5f;
    }
    if (std::abs(norm_pos.y - 0.5f) <= threshold) {
        norm_pos.y = 0.5f;
    }
    return norm_pos;
}

} // namespace

Result<LoadedLogoInfo> TitleCardBuilder::validateAndLoadLogoImage(
    const std::filesystem::path& path,
    cv::Mat* out_rgba
) {
    if (path.empty()) {
        return Result<LoadedLogoInfo>::failure(ErrorCode::InvalidArgument, "Logo path is empty");
    }

    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        return Result<LoadedLogoInfo>::failure(ErrorCode::NotFound, "Logo file does not exist");
    }
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        return Result<LoadedLogoInfo>::failure(
            ErrorCode::InvalidArgument,
            "Logo path is not a regular file"
        );
    }

    const uintmax_t file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        return Result<LoadedLogoInfo>::failure(ErrorCode::IoError, "Failed to stat logo file");
    }
    if (file_size == 0) {
        return Result<LoadedLogoInfo>::failure(ErrorCode::ParseError, "Logo file is empty (0 bytes)");
    }
    if (file_size > kMaxLogoFileBytes) {
        return Result<LoadedLogoInfo>::failure(
            ErrorCode::InvalidArgument,
            "Logo file exceeds 16 MB size limit"
        );
    }

    const std::string ext = toLowerAscii(path.extension().string());
    if (ext != ".png" && ext != ".jpg" && ext != ".jpeg") {
        return Result<LoadedLogoInfo>::failure(
            ErrorCode::InvalidArgument,
            "Unsupported logo format (expected .png or .jpg): " + ext
        );
    }

    cv::Mat decoded;
    const std::wstring wide_path = path.wstring();
    if (isPureAsciiPath(wide_path)) {
        decoded = cv::imread(path.string(), cv::IMREAD_UNCHANGED);
    } else {
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) {
            return Result<LoadedLogoInfo>::failure(ErrorCode::IoError, "Failed to open logo file");
        }
        std::vector<uint8_t> bytes(static_cast<size_t>(file_size));
        ifs.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        if (!ifs) {
            return Result<LoadedLogoInfo>::failure(ErrorCode::IoError, "Failed to read logo file");
        }
        decoded = cv::imdecode(bytes, cv::IMREAD_UNCHANGED);
    }

    if (decoded.empty()) {
        return Result<LoadedLogoInfo>::failure(
            ErrorCode::ParseError,
            "Corrupt or unreadable image file"
        );
    }

    if (decoded.cols <= 0 || decoded.rows <= 0 ||
        decoded.cols > kMaxLogoDimensionPx || decoded.rows > kMaxLogoDimensionPx) {
        return Result<LoadedLogoInfo>::failure(
            ErrorCode::InvalidArgument,
            "Logo dimensions exceed 4096x4096 limit"
        );
    }

    cv::Mat rgba;
    bool has_alpha = false;
    if (decoded.channels() == 4) {
        cv::cvtColor(decoded, rgba, cv::COLOR_BGRA2RGBA);
        has_alpha = true;
    } else if (decoded.channels() == 3) {
        cv::cvtColor(decoded, rgba, cv::COLOR_BGR2RGBA);
    } else if (decoded.channels() == 1) {
        cv::cvtColor(decoded, rgba, cv::COLOR_GRAY2RGBA);
    } else {
        return Result<LoadedLogoInfo>::failure(
            ErrorCode::ParseError,
            "Unsupported image channel count"
        );
    }

    LoadedLogoInfo info;
    info.width = rgba.cols;
    info.height = rgba.rows;
    info.channels = rgba.channels();
    info.has_alpha = has_alpha;

    if (out_rgba != nullptr) {
        *out_rgba = std::move(rgba);
    }

    return Result<LoadedLogoInfo>::success(info);
}

Result<TitleCardResult> TitleCardBuilder::insertIntroTitleCard(
    SequenceModel& model,
    CommandStack& command_stack,
    const TitleCardSpec& spec,
    ProjectDatabase* db
) {
    if (spec.title_text.empty()) {
        return Result<TitleCardResult>::failure(
            ErrorCode::InvalidArgument,
            "Title card text cannot be empty"
        );
    }

    const TimecodeMs duration = std::clamp(spec.duration_ms, kMinDurationMs, kMaxDurationMs);

    // Prefer crisp 256px brand logo when legacy 64px logo_dark.png / logo_light.png is passed.
    std::filesystem::path resolved_logo_path = spec.logo_path;
    std::string resolved_logo_rel = spec.logo_relative_path;
    if (!resolved_logo_path.empty()) {
        const std::string fname_lower = toLowerAscii(resolved_logo_path.filename().string());
        if (fname_lower == "logo_dark.png" || fname_lower == "logo_light.png") {
            const std::string hi_name = (fname_lower == "logo_light.png")
                ? "logo_light_256.png"
                : "logo_dark_256.png";
            const std::filesystem::path hi_candidate = resolved_logo_path.parent_path() / hi_name;
            std::error_code ec;
            if (std::filesystem::exists(hi_candidate, ec) && !ec) {
                resolved_logo_path = hi_candidate;
                if (!resolved_logo_rel.empty()) {
                    const std::filesystem::path rel_p = PortablePaths::utf8ToWide(resolved_logo_rel);
                    resolved_logo_rel = PortablePaths::wideToUtf8((rel_p.parent_path() / hi_name).wstring());
                }
            }
        }
    }

    std::optional<LoadedLogoInfo> logo_info;
    if (!resolved_logo_path.empty()) {
        const auto logo_res = validateAndLoadLogoImage(resolved_logo_path, nullptr);
        if (!logo_res) {
            return Result<TitleCardResult>::failure(
                logo_res.error().code,
                logo_res.error().message
            );
        }
        logo_info = logo_res.value();
    }

    std::vector<TimelineStrip> before = model.strips();
    std::vector<TimelineStrip> after = before;

    // Shift all existing strips forward by the title card duration.
    for (auto& existing : after) {
        existing.timeline_start_ms += duration;
    }

    TitleCardResult result;
    result.inserted_duration_ms = duration;
    result.logo_info = logo_info;

    // 1. Track 2: Background color matte strip.
    TimelineStrip matte;
    matte.id = nextUniqueId(after, "title_matte");
    matte.sequence_id = model.metadata().id;
    matte.type = StripType::ColorMatte;
    matte.track_index = kTrackColorMatte;
    matte.sort_order = 0;
    matte.timeline_start_ms = 0;
    matte.timeline_duration_ms = duration;
    matte.color_matte.color_hex = spec.background_color_hex.empty()
        ? kMatteReplaylarkIndigo
        : spec.background_color_hex;
    matte.color_matte.opacity = 1.0f;
    result.matte_strip_id = matte.id;
    after.push_back(std::move(matte));

    // 2. Track 4 (lower sort_order): Optional club logo PNG/JPG preserving RGBA alpha.
    if (logo_info.has_value()) {
        TimelineStrip logo;
        logo.id = nextUniqueId(after, "title_logo");
        logo.sequence_id = model.metadata().id;
        logo.type = StripType::Image;
        logo.track_index = kTrackOverlay;
        logo.sort_order = 5;
        logo.timeline_start_ms = 0;
        logo.timeline_duration_ms = duration;
        logo.image_overlay.relative_path = resolved_logo_rel.empty()
            ? PortablePaths::wideToUtf8(resolved_logo_path.filename().wstring())
            : resolved_logo_rel;
        logo.image_overlay.width_px = logo_info->width;
        logo.image_overlay.height_px = logo_info->height;
        logo.image_overlay.channels = logo_info->channels;
        logo.image_overlay.position_norm = snapToCanvasCenterGuides(Vec2{0.5f, 0.28f});
        // Clamp upscale to <= 1.25x native pixel width so intro logos stay razor-sharp at 720p/1080p.
        const float canvas_w = static_cast<float>(std::max(320, spec.canvas_width));
        const float max_upscale_norm = (static_cast<float>(logo_info->width) * 1.25f) / canvas_w;
        const float clamped_scale = std::clamp(std::min(0.16f, max_upscale_norm), 0.04f, 0.25f);
        logo.image_overlay.scale_norm = Vec2{clamped_scale, clamped_scale};
        logo.image_overlay.opacity = 1.0f;
        result.logo_strip_id = logo.id;
        after.push_back(std::move(logo));
    }

    // 3. Track 4: Centered main title heading.
    TimelineStrip title;
    title.id = nextUniqueId(after, "title_heading");
    title.sequence_id = model.metadata().id;
    title.type = StripType::Text;
    title.track_index = kTrackOverlay;
    title.sort_order = 10;
    title.timeline_start_ms = 0;
    title.timeline_duration_ms = duration;
    title.text_overlay.text = spec.title_text;
    title.text_overlay.font_family = "Segoe UI";
    title.text_overlay.font_size_px = 64.0f;
    title.text_overlay.bold = true;
    title.text_overlay.color_hex = spec.title_color_hex.empty() ? "#FFFFFF" : spec.title_color_hex;
    title.text_overlay.drop_shadow = spec.drop_shadow;
    title.text_overlay.shadow_color_hex = "#0F1012";
    title.text_overlay.horizontal_align = "center";
    const float title_y = logo_info.has_value() ? 0.54f : (spec.subtitle_text.empty() ? 0.50f : 0.45f);
    title.text_overlay.position_norm = snapToCanvasCenterGuides(Vec2{0.5f, title_y});
    result.title_strip_id = title.id;
    after.push_back(std::move(title));

    // 4. Track 4: Optional match date / opponent subtitle.
    if (!spec.subtitle_text.empty()) {
        TimelineStrip subtitle;
        subtitle.id = nextUniqueId(after, "title_subtitle");
        subtitle.sequence_id = model.metadata().id;
        subtitle.type = StripType::Text;
        subtitle.track_index = kTrackOverlay;
        subtitle.sort_order = 20;
        subtitle.timeline_start_ms = 0;
        subtitle.timeline_duration_ms = duration;
        subtitle.text_overlay.text = spec.subtitle_text;
        subtitle.text_overlay.font_family = "Segoe UI";
        subtitle.text_overlay.font_size_px = 32.0f;
        subtitle.text_overlay.bold = false;
        subtitle.text_overlay.color_hex = spec.subtitle_color_hex.empty()
            ? "#F8B4CB"
            : spec.subtitle_color_hex;
        subtitle.text_overlay.drop_shadow = spec.drop_shadow;
        subtitle.text_overlay.shadow_color_hex = "#0F1012";
        subtitle.text_overlay.horizontal_align = "center";
        const float sub_y = logo_info.has_value() ? 0.66f : 0.58f;
        subtitle.text_overlay.position_norm = snapToCanvasCenterGuides(Vec2{0.5f, sub_y});
        result.subtitle_strip_id = subtitle.id;
        after.push_back(std::move(subtitle));
    }

    const auto commit_res = TimelineOperations::commitSequenceMutation(
        model,
        command_stack,
        db,
        "Insert intro title card",
        std::move(before),
        std::move(after)
    );
    if (!commit_res) {
        return Result<TitleCardResult>::failure(
            commit_res.error().code,
            commit_res.error().message
        );
    }

    return Result<TitleCardResult>::success(std::move(result));
}

} // namespace replaylark::timeline
