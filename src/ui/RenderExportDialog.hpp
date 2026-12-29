#pragma once

#include "core/HardwareCapabilities.hpp"
#include "core/LocalizationManager.hpp"
#include "core/PortablePaths.hpp"
#include "core/Types.hpp"
#include "render/ExportJobQueue.hpp"
#include "timeline/SequenceModel.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <string>
#include <vector>

namespace replaylark {

// Modal Render & Export Dialog supporting Full Montage, Batch Cut Clips, and Static Frame export.
// Strictly uses ThemePalette (zero hardcoded IM_COL32 UI colors).
class RenderExportDialog {
public:
    RenderExportDialog() = default;
    ~RenderExportDialog() noexcept { shutdown(); }

    RenderExportDialog(const RenderExportDialog&) = delete;
    RenderExportDialog& operator=(const RenderExportDialog&) = delete;

    void shutdown() noexcept {
        job_queue_.shutdown();
        is_open_ = false;
    }

    void openForMontage(const std::filesystem::path& default_dir);
    void openForSingleClip(
        const std::string& strip_id,
        const std::filesystem::path& default_dir
    );
    void openForStillFrame(
        TimecodeMs time_ms,
        const std::filesystem::path& default_dir
    );
    void close() noexcept { is_open_ = false; }
    bool isOpen() const noexcept { return is_open_; }

    void render(
        const timeline::SequenceModel& sequence,
        const render::OffscreenRenderContext& render_ctx,
        TimecodeMs current_playhead_ms,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const HardwareCapabilities& hw,
        const PortablePaths& paths
    );

private:
    static std::string detectHardwareEncoderBadge(const HardwareCapabilities& hw);
    static std::filesystem::path showSaveFileDialog(
        const wchar_t* filter,
        const wchar_t* default_ext,
        const std::filesystem::path& initial_path
    );
    static void revealInExplorer(const std::filesystem::path& file_or_dir);

    render::ExportJobQueue job_queue_;

    bool is_open_ = false;
    bool open_popup_req_ = false;

    int scope_idx_ = 0;      // 0 = Full Montage, 1 = Cut Clips, 2 = Static Frame
    int container_idx_ = 0;  // 0 = MP4, 1 = MKV, 2 = MOV
    int codec_idx_ = 0;      // 0 = H.264, 1 = H.265
    int resolution_idx_ = 1; // 0 = Source Native, 1 = 1080p, 2 = 720p
    int fps_idx_ = 1;        // 0 = Source, 1 = 30, 2 = 60
    int quality_idx_ = 1;    // 0 = Fast, 1 = Balanced, 2 = High

    bool include_video_audio_ = true;
    bool include_music_vo_ = true;
    bool burnout_overlay_ = false;
    bool play_chime_ = true;

    char output_path_buf_[1024] = {};
    std::vector<std::string> selected_clip_ids_;
    TimecodeMs still_time_ms_ = 0;

    bool disk_space_ok_ = true;
    bool disk_check_dirty_ = true;
};

} // namespace replaylark
