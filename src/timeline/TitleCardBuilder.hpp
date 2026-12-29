#pragma once

#include "core/CommandStack.hpp"
#include "core/Types.hpp"
#include "data/ProjectDatabase.hpp"
#include "timeline/SequenceModel.hpp"

#include <opencv2/core/mat.hpp>

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>

namespace replaylark::timeline {

inline constexpr const char* kMatteReplaylarkIndigo = "#331D8A";
inline constexpr const char* kMatteCrispWhite = "#FFFFFF";
inline constexpr const char* kMatteClubDark = "#141518";

struct TitleCardSpec {
    TimecodeMs duration_ms = 3500; // Default 3.5 seconds (3-4s intro card)
    std::string background_color_hex = kMatteReplaylarkIndigo;
    std::string title_text = "Match Analysis";
    std::string subtitle_text;
    std::string title_color_hex = "#FFFFFF";
    std::string subtitle_color_hex = "#F8B4CB";
    bool drop_shadow = true;
    std::filesystem::path logo_path;
    std::string logo_relative_path;
    int canvas_width = 1920;
    int canvas_height = 1080;
};

struct LoadedLogoInfo {
    int width = 0;
    int height = 0;
    int channels = 4;
    bool has_alpha = false;
};

struct TitleCardResult {
    std::string matte_strip_id;
    std::string title_strip_id;
    std::string subtitle_strip_id;
    std::string logo_strip_id;
    TimecodeMs inserted_duration_ms = 0;
    std::optional<LoadedLogoInfo> logo_info;
};

// Builds a 3-4s intro/section title card (color_matte + centered text + optional RGBA club logo)
// and inserts it at the start of the sequence via CommandStack (100% undoable).
class TitleCardBuilder {
public:
    static constexpr TimecodeMs kMinDurationMs = 500;
    static constexpr TimecodeMs kMaxDurationMs = 15000;
    static constexpr int kMaxLogoDimensionPx = 4096;
    static constexpr uint64_t kMaxLogoFileBytes = 16ULL * 1024ULL * 1024ULL;

    // Loads and validates a PNG/JPG club logo preserving full RGBA alpha channel.
    // Rejects corrupt, unsupported, or oversized files cleanly.
    static Result<LoadedLogoInfo> validateAndLoadLogoImage(
        const std::filesystem::path& path,
        cv::Mat* out_rgba = nullptr
    );

    // Inserts the title card at timeline 0 ms, shifting all existing strips forward cleanly.
    static Result<TitleCardResult> insertIntroTitleCard(
        SequenceModel& model,
        CommandStack& command_stack,
        const TitleCardSpec& spec,
        ProjectDatabase* db = nullptr
    );
};

} // namespace replaylark::timeline
