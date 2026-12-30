#pragma once

#include "core/LocalizationManager.hpp"
#include "core/MatchMomentScanner.hpp"
#include "core/Types.hpp"
#include "media/ThumbnailStripGen.hpp"
#include "render/GlContextManager.hpp"
#include "tagging/ClipManager.hpp"
#include "tagging/ClipSorterFilter.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "ui/ThemeManager.hpp"

#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

namespace replaylark {

struct AutoSuggestUiState {
    bool is_scanning = false;
    float progress = 0.0f;
    std::string stage_key;
    MatchScanResult* scan_result = nullptr;
};

struct ClipListPanelCallbacks {
    std::function<void(TimecodeMs target_ms)> on_seek_to_ms;
    std::function<void()> on_play_video;
    std::function<void()> on_pause_video;
    std::function<void(const std::string& sequence_id, size_t clip_count)> on_sent_to_editor;
    std::function<void(const TaggedClip& clip)> on_send_single_clip_to_editor;
    std::function<void(const std::string& message, bool show_undo)> on_toast;
    std::function<void()> on_start_auto_suggest;
    std::function<void()> on_cancel_auto_suggest;
    std::function<void(const SuggestedMoment&)> on_preview_suggestion;
    std::function<void(const std::string& suggestion_id)> on_accept_suggestion;
    std::function<void(const std::string& suggestion_id)> on_skip_suggestion;
    std::function<void()> on_accept_all_high_conf;
};

class ClipListPanel {
public:
    ClipListPanel() = default;
    ~ClipListPanel();

    ClipListPanel(const ClipListPanel&) = delete;
    ClipListPanel& operator=(const ClipListPanel&) = delete;

    // Releases GPU thumbnail textures and cancels background extraction (call before GL shutdown).
    void shutdown() noexcept;

    // Resets cached thumbnails when a new video is opened.
    void setActiveVideoSource(
        const std::filesystem::path& video_path,
        const std::filesystem::path& cache_root
    );

    // Enforces Play Clip / Loop Clip boundaries on every frame while video is playing.
    void updateClipPlayback(
        const ClipManager& clip_manager,
        bool is_playing,
        TimecodeMs current_playhead_ms,
        const ClipListPanelCallbacks& callbacks
    );

    // Renders the full Clip List panel inside the active ImGui child window.
    void render(
        ClipManager& clip_manager,
        const CodingBoardModel& board,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        bool has_video,
        TimecodeMs playhead_ms,
        TimecodeMs media_duration_ms,
        double video_fps,
        const ClipListPanelCallbacks& callbacks,
        AutoSuggestUiState* auto_suggest = nullptr
    );

    void setActiveTab(int tab) noexcept { active_panel_tab_ = (tab == 1) ? 1 : 0; }
    int activeTab() const noexcept { return active_panel_tab_; }

    bool isPlayingClip() const noexcept { return clip_playback_active_; }
    bool isLoopingClip() const noexcept { return loop_clip_; }
    void stopClipPlayback() noexcept { clip_playback_active_ = false; }

private:
    void pumpReadyThumbnails();
    void requestMissingThumbnails(const std::vector<TimecodeMs>& needed_timestamps);
    ImTextureID lookupThumbnail(TimecodeMs in_ms) const noexcept;

    void renderFilterHeader(
        ClipManager& clip_manager,
        const CodingBoardModel& board,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const std::vector<TaggedClip>& visible_clips,
        const ClipListPanelCallbacks& callbacks
    );

    void renderClipRow(
        ClipManager& clip_manager,
        const TaggedClip& clip,
        int visual_index,
        const std::vector<TaggedClip>& display_order,
        bool allow_drag_reorder,
        bool has_video,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        const ClipListPanelCallbacks& callbacks,
        std::vector<TimecodeMs>& missing_thumbs
    );

    void renderQuickTrimmer(
        ClipManager& clip_manager,
        const ThemeManager& theme,
        const LocalizationManager& i18n,
        bool has_video,
        TimecodeMs playhead_ms,
        TimecodeMs media_duration_ms,
        double video_fps,
        const ClipListPanelCallbacks& callbacks
    );

    ClipViewMode view_mode_ = ClipViewMode::ByTime;
    ClipSortRule sort_rule_ = ClipSortRule::Chronological;
    ClipFilterCriteria filter_;
    char search_buf_[128] = {};
    int active_panel_tab_ = 0; // 0 = Clips, 1 = Suggested

    // Inline notes/tags editor buffer synchronized with focused clip.
    std::string meta_edit_clip_id_;
    char notes_buf_[512] = {};
    char tags_buf_[256] = {};
    bool meta_expanded_ = false;

    // Play Clip / Loop Clip state.
    bool clip_playback_active_ = false;
    bool loop_clip_ = false;
    std::string playback_clip_id_;

    // Async 160x90 thumbnail cache.
    std::filesystem::path video_path_;
    std::filesystem::path cache_root_;
    media::ThumbnailStripGen thumb_gen_;
    std::map<TimecodeMs, GlTexture> thumb_textures_;
    std::set<TimecodeMs> requested_thumb_ms_;
    static constexpr size_t kMaxCachedThumbTextures = 96;
};

} // namespace replaylark
