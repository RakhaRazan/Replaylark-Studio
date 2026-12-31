#pragma once

#include "board2d/BoardDocument.hpp"
#include "board2d/BoardExporter.hpp"
#include "bridge/RpcDispatcher.hpp"
#include "core/BackgroundJobManager.hpp"
#include "core/CommandStack.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/MatchMomentScanner.hpp"
#include "core/PortablePaths.hpp"
#include "core/SettingsManager.hpp"
#include "data/ProjectDatabase.hpp"
#include "effects/EffectDescriptor.hpp"
#include "effects/EffectStack.hpp"
#include "media/ThumbnailStripGen.hpp"
#include "media/VoiceOverRecorder.hpp"
#include "render/ExportJobQueue.hpp"
#include "render/FrameCompositor.hpp"
#include "render/Transform2D.hpp"
#include "report/PdfReportWriter.hpp"
#include "report/ReportDataAggregator.hpp"
#include "report/ReportSnapshotter.hpp"
#include "tagging/ClipManager.hpp"
#include "tagging/CodingBoardModel.hpp"
#include "telestration/SceneGraph.hpp"
#include "telestration/objects/MagnifierObject.hpp"
#include "timeline/EditAlgebra.hpp"
#include "timeline/SequenceModel.hpp"
#include "timeline/TimeRemapper.hpp"
#include "timeline/TimelineOperations.hpp"
#include "timeline/TimelineSnapIndex.hpp"
#include "vision/HomographySolver.hpp"
#include "vision/PitchModel.hpp"
#include "vision/VideoStabilizer.hpp"

#include <Windows.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <filesystem>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

namespace replaylark::bridge {

struct V2DisplayInfo {
    int index = 0;
    std::string name;
    std::string device_name;
    int x = 0;
    int y = 0;
    int width = 0;
    int height = 0;
    bool is_primary = false;
};

struct V2HostCallbacks {
    std::function<HWND()> get_host_hwnd;
    std::function<std::string()> get_viewport_mode;
    std::function<std::string()> get_webview2_version;
    std::function<double()> get_live_fps;
    std::function<bool()> is_force_cpu;
    std::function<bool()> toggle_presenter;
    std::function<nlohmann::json()> get_presenter_state;
    std::function<void(const std::string&)> post_event_json;
    std::function<void(const std::filesystem::path&)> load_video;
    std::function<void()> unload_video;
    std::function<int64_t()> get_playhead_ms;
    std::function<int64_t()> get_duration_ms;
    std::function<void(int64_t)> seek_to_ms;
    std::function<void()> invalidate_render;
};

struct ActiveProjectSummary {
    std::string id;
    std::string name;
    std::string project_dir;
    std::string db_path;
    std::string media_path;
    std::string media_name;
    int media_width = 0;
    int media_height = 0;
    int64_t duration_ms = 0;
    double fps = 0.0;
    int clip_count = 0;
    bool is_demo = false;
};

struct V2ReportConfig {
    std::string match_title = "Match Tactical Report";
    std::string subtitle = "Post-Match Tactical Breakdown";
    std::string home_team = "Home";
    std::string away_team = "Away";
    std::string match_date;
    std::string author = "Match Analyst";
    std::string summary_notes;
    std::string template_id = "minimalist_light"; // "minimalist_light" | "dark_brief"
    std::string layout = "2_per_page";            // "2_per_page" | "4_per_page"
    std::string output_language = "en";
    bool include_qr_code = true;
    bool include_phase_chart = true;
    bool include_cover_hero = true;
};

struct V2StoryboardItem {
    std::string id;
    std::string source_type = "clip"; // "clip" | "frame" | "board2d"
    std::string title;
    std::string timestamp_label;
    std::string phase;
    std::string caption;
    std::string image_url;
    std::filesystem::path image_path;
    std::string clip_id;
    std::string board2d_id;
    size_t board2d_step_index = 0;
    TimecodeMs timeline_ms = 0;
    SentimentFlag sentiment = SentimentFlag::Neutral;
};

// Owns and exposes ReplaylarkCoreLib services (SettingsManager, ProjectDatabase,
// PortablePaths, HardwareCapabilities, MediaProbe, Win32 dialogs & displays) over JSON-RPC.
class V2SessionBridge {
public:
    V2SessionBridge(
        const PortablePaths& paths,
        const HardwareCapabilities& hw_caps,
        V2HostCallbacks host_callbacks
    );
    ~V2SessionBridge();

    V2SessionBridge(const V2SessionBridge&) = delete;
    V2SessionBridge& operator=(const V2SessionBridge&) = delete;

    // Registers all Phase 1 system.*, settings.*, project.*, media.*, presenter.* RPC handlers.
    void registerMethods(RpcDispatcher& dispatcher);

    // Static Win32 monitor enumeration helper.
    static std::vector<V2DisplayInfo> enumerateDisplays();

    // Accessors for headless tests or host inspection.
    const StudioSettings& settings() const noexcept { return settings_mgr_.settings(); }
    nlohmann::json settingsToJson() const;

    // Maps active playback timeline_ms -> source_ms + Stop-Frame freeze state via TimeRemapper.
    timeline::RemapSample mapTimelineToSource(TimecodeMs timeline_ms) const;
    TimecodeMs sequenceDurationMs() const;

    // Renders the active telestration SceneGraph (dimming, turf key, magnifiers, 9 tools)
    // and Phase E4 Transform2D / FX / Gizmo directly through FrameCompositor on the OpenGL render thread.
    bool renderSceneWithCompositor(
        FrameCompositor& compositor,
        const CompositorVideoInput& video_in,
        int64_t time_ms
    );

    // Phase E4: Dual-mode Gizmo support for child_hwnd_fallback glChildWndProc.
    bool isGizmoActive() const noexcept;
    bool handleChildHwndGizmoPointer(
        int event_type, // 0 = down, 1 = move, 2 = up
        float norm_x,
        float norm_y,
        bool shift_down
    );

    // Monotonic scene/effects/gizmo render revision for V2HostWindow idle-skip wakeup.
    uint64_t renderRevision() const noexcept {
        return render_revision_.load(std::memory_order_acquire);
    }
    void bumpRenderRevision() noexcept {
        render_revision_.fetch_add(1, std::memory_order_release);
        if (host_cb_.invalidate_render) {
            host_cb_.invalidate_render();
        }
    }

private:
    telestration::EvaluationContext makeEvalContextLocked(int video_w, int video_h, int64_t time_ms) const;
    nlohmann::json serializeGraphicObjectLocked(
        const telestration::GraphicObject& obj,
        const telestration::EvaluationContext& ctx,
        int64_t time_ms
    ) const;
    nlohmann::json frameSceneToJsonLocked(int64_t time_ms) const;
    nlohmann::json brandingStateToJsonLocked() const;
    nlohmann::json timelineSequenceToJsonLocked() const;
    void syncSequenceModelFromDbLocked();
    void syncSequenceBroadcastVisualsLocked();
    void syncBoard2dFromDbLocked();
    void persistActiveBoard2dLocked();
    nlohmann::json board2dDocumentToJsonLocked(const board2d::BoardDocument& doc) const;
    nlohmann::json board2dStateToJsonLocked() const;
    void commitBoard2dMutationLocked(
        const std::string& label,
        board2d::BoardDocument before_state,
        const std::string& coalesce_key = ""
    );
    void syncReportForActiveProjectLocked();
    void persistReportStateLocked();
    nlohmann::json reportStateToJsonLocked();
    nlohmann::json storyboardItemToJsonLocked(const V2StoryboardItem& item) const;
    report::ReportDataModel buildReportDataModelLocked() const;
    void pushSceneUndoSnapshotLocked(const std::string& coalesce_key = "");
    void restoreSceneSnapshotLocked(const nlohmann::json& snap);
    nlohmann::json captureSceneSnapshotLocked() const;
    void activeVideoDimensionsLocked(int& out_w, int& out_h) const noexcept;
    void applySettingsFromJson(const nlohmann::json& j);
    nlohmann::json activeProjectToJson() const;
    nlohmann::json recentProjectsToJson() const;
    nlohmann::json broadcastVisualsToJson() const;
    nlohmann::json taggingStateToJsonLocked();
    nlohmann::json codingBoardToJsonLocked() const;
    nlohmann::json clipsToJsonLocked();
    nlohmann::json suggestionsToJsonLocked() const;
    void loadBroadcastVisualsFromDbLocked();
    void persistBroadcastVisualsToDbLocked();
    void syncTaggingForActiveProjectLocked();
    void flushReadyThumbnailsLocked();
    void requestClipThumbnailsLocked();
    std::string thumbnailUrlForTimeMsLocked(TimecodeMs time_ms) const;

    RpcResult openProjectLocked(
        const std::filesystem::path& db_or_dir_path,
        std::filesystem::path& out_video_to_load
    );
    RpcResult createProjectLocked(
        const std::string& title,
        const std::filesystem::path& video_path,
        std::filesystem::path& out_video_to_load
    );
    RpcResult openDemo3DLocked(std::filesystem::path& out_video_to_load);

    static std::optional<std::filesystem::path> showWin32OpenFileDialog(
        HWND owner,
        const wchar_t* title,
        const wchar_t* filter_label,
        const wchar_t* filter_spec
    );
    static std::optional<std::filesystem::path> showWin32SaveFileDialog(
        HWND owner,
        const wchar_t* title,
        const wchar_t* filter_label,
        const wchar_t* filter_spec,
        const wchar_t* default_ext,
        const wchar_t* default_filename
    );

    const PortablePaths& paths_;
    HardwareCapabilities hw_caps_;
    V2HostCallbacks host_cb_;

    // Lock hierarchy (strict acquisition order — NEVER invert):
    //   L1: V2SessionBridge::mutex_ (this mutex)
    //   L2: V2HostWindow::playback_mutex_
    //   L3: V2HostWindow::state_mutex_
    //   L4: V2HostWindow::ui_post_mutex_
    //   L5: VideoDecoder::request_mutex_ / FrameRingBuffer::mutex_ / DecoderPool::mutex_
    // Rule: ZERO external callbacks (host_cb_.post_event_json, load_video, unload_video) or Win32
    //       IFileDialog modal calls may be invoked while holding mutex_.
    mutable std::mutex mutex_;
    std::atomic<uint64_t> render_revision_{1};
    SettingsManager settings_mgr_;
    ProjectDatabase project_db_;
    CommandStack command_stack_;
    CodingBoardModel coding_board_;
    std::unique_ptr<ClipManager> clip_manager_;
    std::optional<ActiveProjectSummary> active_project_;
    std::string active_media_id_;
    std::string ui_density_ = "comfortable"; // "compact" | "comfortable"

    // Phase 3A Auto-Suggest Moment Scanner & Thumbnail cache state.
    MatchScanResult scan_result_;
    std::atomic<bool> scan_running_{false};
    std::atomic<bool> scan_cancel_flag_{false};
    float scan_progress_ = 0.0f;
    std::string scan_stage_key_;
    std::jthread scan_thread_;
    media::ThumbnailStripGen thumb_gen_;
    std::unordered_map<int64_t, std::string> thumb_url_cache_;

    // Phase 2A broadcast visuals state exposed via visuals.* JSON-RPC methods.
    telestration::SceneDimmingParams dimming_state_;
    std::vector<telestration::MagnifierObject> magnifiers_state_;
    std::unordered_map<std::string, std::pair<timeline::TransitionSpec, timeline::TransitionSpec>> transitions_state_;
    std::vector<timeline::LowerThirdSpec> lower_thirds_state_;
    timeline::ProjectWatermark watermark_state_;

    // Phase 2B timeline speed ramps, keyframed camera zoom/pan, and audio auto-ducking state.
    std::unordered_map<std::string, std::vector<timeline::SpeedRampSegment>> speed_ramps_state_;
    std::vector<timeline::CameraKeyframe> camera_keyframes_state_;
    timeline::AudioDuckingConfig audio_ducking_state_;

    // Phase 3B live telestration SceneGraph, pitch homography, undo stack, and classical tracking.
    telestration::SceneGraph scene_graph_;
    vision::PitchModel pitch_model_;
    std::string pitch_mode_ = "2d"; // "2d" | "3d_pitch" | "3d_tracked"
    bool pitch_calibrated_ = false;
    vision::HomographyResult homography_;
    std::vector<Vec2> manual_calib_points_;
    uint64_t next_graphic_id_ = 1;
    std::vector<nlohmann::json> scene_undo_stack_;
    std::vector<nlohmann::json> scene_redo_stack_;
    std::string last_undo_coalesce_key_;

    std::unordered_map<std::string, std::map<int64_t, Vec2>> tracked_trajectories_;
    std::atomic<bool> track_running_{false};
    std::atomic<bool> track_cancel_{false};
    std::jthread track_thread_;

    // Phase 3C 7-track Pro NLE Timeline, WASAPI Voice-Over Recorder, and Disk-Streaming Export Queue.
    timeline::SequenceModel sequence_model_;
    timeline::TimelineSnapIndex snap_index_;
    CommandStack timeline_cmd_stack_;
    std::unique_ptr<timeline::TimelineOperations> timeline_ops_;
    media::VoiceOverRecorder vo_recorder_;
    TimecodeMs vo_start_timeline_ms_ = 0;
    std::filesystem::path vo_pending_path_;
    render::ExportJobQueue export_queue_;
    std::atomic<bool> export_poll_stop_{false};
    std::jthread export_poll_thread_;

    // Phase 4A 2D Animated Tactical Board state, undo/redo, and background export thread.
    std::vector<board2d::BoardDocument> board2d_docs_;
    size_t board2d_active_doc_idx_ = 0;
    size_t board2d_active_step_idx_ = 0;
    CommandStack board2d_cmd_stack_;
    std::string board2d_last_coalesce_key_;
    std::vector<nlohmann::json> report_snapshot_queue_;
    std::atomic<bool> board2d_export_running_{false};
    std::jthread board2d_export_thread_;

    // Phase 4B Editorial PDF Report Studio state & async PDF export thread.
    V2ReportConfig report_config_;
    std::vector<V2StoryboardItem> report_storyboard_;
    std::atomic<bool> report_export_running_{false};
    std::jthread report_export_thread_;

    // Phase E4: Video Transform2D Gizmo state (shared between RPC/CanvasHud & child_hwnd_fallback).
    std::atomic<bool> gizmo_active_{false};
    std::string gizmo_strip_id_;
    bool gizmo_auto_keyframe_ = false;
    render::GizmoHitHandle gizmo_drag_handle_ = render::GizmoHitHandle::None;
    render::Transform2DParams gizmo_drag_start_params_;
    Vec2 gizmo_drag_start_px_{};
    timeline::SequenceModelSnapshot gizmo_drag_before_snap_;
    bool gizmo_drag_has_before_snap_ = false;
    std::chrono::steady_clock::time_point last_gizmo_readout_emit_;

    // Phase E5: Unified Priority BackgroundJobManager + 2-Pass Sideline Stabilization caches.
    core::BackgroundJobManager job_manager_{1};
    std::unordered_map<std::string, std::vector<vision::StabFrameMotion>> stab_motion_cache_;
    std::unordered_map<std::string, vision::StabTrajectory> stab_trajectories_;
};

} // namespace replaylark::bridge
