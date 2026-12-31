#pragma once

#include "bridge/RpcDispatcher.hpp"
#include "bridge/V2SessionBridge.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/PortablePaths.hpp"
#include "media/AudioEngine.hpp"
#include "media/DecoderPool.hpp"
#include "media/PlaybackClock.hpp"
#include "media/ProxyGenerator.hpp"
#include "media/VideoDecoder.hpp"
#include "render/FrameCompositor.hpp"
#include "render/ShaderLibrary.hpp"

#include <Windows.h>
#include <d3d11.h>
#include <dcomp.h>
#include <shellapi.h>
#include <wrl/client.h>
#include <WebView2.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace replaylark::v2 {

enum class CompositionMode {
    DirectComposition,
    ChildHwndFallback
};

inline const char* compositionModeToString(CompositionMode mode) noexcept {
    switch (mode) {
        case CompositionMode::DirectComposition: return "direct_composition";
        case CompositionMode::ChildHwndFallback: return "child_hwnd_fallback";
    }
    return "child_hwnd_fallback";
}

struct V2HostConfig {
    bool force_child_hwnd = false;
    bool force_cpu = false;
    int initial_width = 1360;
    int initial_height = 840;
    std::wstring window_title = L"Replaylark v2.0.0";
};

struct ViewportRect {
    double x = 0.0;
    double y = 44.0;
    double width = 1280.0;
    double height = 720.0;
    double dpr = 1.0;
    double client_width = 0.0;
    double client_height = 0.0;
};

struct PhysicalStageRect {
    int x = 0;
    int y_top = 0;     // Win32 top-down Y (for SetWindowPos in child_hwnd_fallback)
    int y_gl = 0;      // OpenGL bottom-up Y (for glViewport/glScissor in direct_composition)
    int width = 1;
    int height = 1;
    double scale_x = 1.0;
    double scale_y = 1.0;
};

struct VideoContentLayout {
    double phys_x = 0.0; // Relative to stage left in physical pixels
    double phys_y = 0.0; // Relative to stage top in physical pixels
    double phys_w = 1.0;
    double phys_h = 1.0;
    double norm_x = 0.0; // Normalized [0, 1] relative to stage width
    double norm_y = 0.0; // Normalized [0, 1] relative to stage height
    double norm_w = 1.0;
    double norm_h = 1.0;
};

class V2HostWindow {
public:
    V2HostWindow(
        const PortablePaths& paths,
        const HardwareCapabilities& hw_caps,
        const V2HostConfig& config
    );
    ~V2HostWindow();

    V2HostWindow(const V2HostWindow&) = delete;
    V2HostWindow& operator=(const V2HostWindow&) = delete;

    // Checks whether Evergreen Edge WebView2 Runtime is installed; returns version UTF-8 or empty string.
    static std::string detectWebView2Version();

    // Selects DirectComposition vs Child-HWND 2015 fallback based on tier and CLI flags.
    static CompositionMode selectCompositionMode(
        const HardwareCapabilities& hw_caps,
        const V2HostConfig& config
    ) noexcept;

    // Single source of truth for CSS -> physical framebuffer stage rect across all DPIs & modes.
    static PhysicalStageRect computePhysicalStageRect(
        int fb_w,
        int fb_h,
        const ViewportRect& rect
    ) noexcept;

    // Single source of truth for video quad placement inside a stage rect (DPI-independent normalized UV).
    static VideoContentLayout computeVideoContentLayout(
        int video_w,
        int video_h,
        double stage_phys_w,
        double stage_phys_h,
        const std::string& zoom_mode
    ) noexcept;

    // Registers the core Phase 0 + Phase 1 RPC methods on the given dispatcher (also used by headless self-test).
    void registerPhase0RpcMethods(bridge::RpcDispatcher& dispatcher);
    void registerAllRpcMethods(bridge::RpcDispatcher& dispatcher);

    // Controls native OpenGL viewport visibility (critical 2015 Child-HWND airspace guard).
    void setViewportVisible(bool visible);
    bool isViewportVisible() const noexcept { return viewport_visible_.load(); }

    // Bumps dirty revision so paused idle-skip wakes on the next 16 ms tick.
    void markRenderDirty() noexcept {
        frame_revision_.fetch_add(1, std::memory_order_release);
    }
    uint64_t frameRevision() const noexcept {
        return frame_revision_.load(std::memory_order_acquire);
    }
    uint64_t skippedIdleFrames() const noexcept {
        return skipped_idle_frames_;
    }

    // Pure idle-skip predicate used by renderOpenGlFrame() and verified by --self-test-perf-budget.
    static bool shouldSkipIdleRender(
        bool is_playing,
        bool is_scrubbing,
        bool has_pending_scrub,
        uint64_t cur_frame_rev,
        uint64_t last_frame_rev,
        uint64_t cur_scene_rev,
        uint64_t last_scene_rev,
        int64_t cur_frame_pts,
        int64_t last_frame_pts,
        int fb_w,
        int fb_h,
        int last_fb_w,
        int last_fb_h,
        bool viewport_visible,
        bool last_viewport_visible
    ) noexcept {
        if (is_playing || is_scrubbing || has_pending_scrub) {
            return false;
        }
        return cur_frame_rev == last_frame_rev &&
               cur_scene_rev == last_scene_rev &&
               cur_frame_pts == last_frame_pts &&
               fb_w == last_fb_w &&
               fb_h == last_fb_h &&
               viewport_visible == last_viewport_visible;
    }

    // Toggles native Win32 Dual-Screen Presenter window (F11).
    bool togglePresenterWindow();
    nlohmann::json presenterStateJson() const;

    // Creates Win32 host window, OpenGL 3.3 viewport, and WebView2 controller.
    bool create(HINSTANCE instance);

    // Runs Win32 message loop until WM_QUIT.
    int runMessageLoop();

    // Explicit deterministic teardown (GL context -> WebView2 Close -> DComp -> HWND).
    void shutdown() noexcept;

    CompositionMode compositionMode() const noexcept { return composition_mode_; }
    const std::string& webView2Version() const noexcept { return webview2_version_; }
    std::filesystem::path resolveUiDistDir() const;

private:
    static LRESULT CALLBACK hostWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK glChildWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    static LRESULT CALLBACK presenterWndProc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    LRESULT handleMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);
    void handleForwardedShortcut(WPARAM vk);
    void handleNativeFileDrop(HDROP hdrop);
    void pushDroppedFilesToUi(const std::vector<std::string>& paths_utf8);

    bool initOpenGlSurface();
    void shutdownOpenGlSurface() noexcept;
    void renderOpenGlFrame();
    void syncGlViewportBounds();

    bool initDirectComposition();
    bool initWebView2();
    bool fallbackToChildHwndSurface();
    void showFatalStartupDialog(const std::wstring& title, const std::wstring& detail, HRESULT hr = S_OK) const;
    void onWebView2EnvironmentCreated(HRESULT hr, ICoreWebView2Environment* env);
    void onWebView2ControllerCreated(HRESULT hr, ICoreWebView2Controller* controller);
    void onWebView2CompositionControllerCreated(HRESULT hr, ICoreWebView2CompositionController* comp_controller);
    void finalizeWebView2Setup();
    void resizeWebView2ToClient();
    void applyDwmTheme(bool is_dark);
    void pushWindowStateToUi();
    void postJsonToUi(const std::string& utf8_json);
    void enqueueJsonToUiThreadSafe(const std::string& utf8_json);
    void drainUiPostQueue();
    void emitPlayheadTelemetry();
    void emitAudioLevelsTelemetry();

    // Real video playback & audio engine controls (Phase 3A + Phase E1)
    void loadVideoForPlayback(const std::filesystem::path& media_path);
    void unloadVideoForPlayback();
    void setPlaying(bool play);
    void togglePlayback();
    void seekPlaybackToMs(int64_t time_ms);
    void scrubStartPlayback();
    void scrubPlaybackToMs(int64_t time_ms, bool audio_probe);
    void scrubEndPlayback();
    void setShuttleRate(double rate);
    void setMonitorView(const std::string& zoom_mode, bool safe_area, bool rule_of_thirds);
    void stepPlaybackFrames(int64_t delta);
    void jumpPlaybackMs(int64_t delta_ms);
    void setPlaybackRate(double rate);
    void setPlaybackLoop(bool enabled, std::optional<int64_t> in_ms, std::optional<int64_t> out_ms);
    void setPlaybackVolume(std::optional<float> volume, std::optional<bool> muted);
    nlohmann::json playbackStateJson() const;
    int64_t currentPlayheadMs() const;
    int64_t currentDurationMs() const;
    void renderBlitTexture(
        unsigned int tex_id,
        int video_w,
        int video_h,
        int vx,
        int vy,
        int vw,
        int vh,
        bool draw_monitor_overlays = true
    );

    const PortablePaths& paths_;
    HardwareCapabilities hw_caps_;
    V2HostConfig config_;
    CompositionMode composition_mode_ = CompositionMode::DirectComposition;
    std::string webview2_version_;

    bridge::RpcDispatcher dispatcher_;
    std::unique_ptr<bridge::V2SessionBridge> session_bridge_;

    HINSTANCE instance_ = nullptr;
    HWND host_hwnd_ = nullptr;
    HWND gl_hwnd_ = nullptr;
    HWND presenter_hwnd_ = nullptr;
    HDC presenter_dc_ = nullptr;
    HGLRC presenter_rc_ = nullptr;
    std::string presenter_monitor_label_;
    bool presenter_borderless_ = true;
    HDC gl_dc_ = nullptr;
    HGLRC gl_rc_ = nullptr;
    unsigned int gl_program_ = 0;
    unsigned int gl_blit_program_ = 0;
    unsigned int gl_vao_ = 0;
    // Link-time cached uniform locations (ZERO glGetUniformLocation per frame).
    int u_poc_time_ = -1;
    int u_poc_resolution_ = -1;
    int u_poc_pattern_mode_ = -1;
    int u_blit_tex_ = -1;
    int u_blit_draw_size_ = -1;
    int u_blit_safe_area_ = -1;
    int u_blit_rule_of_thirds_ = -1;
    bool gl_ready_ = false;
    bool shut_down_ = false;
    bool last_maximized_state_ = false;
    std::atomic<bool> viewport_visible_{false};

    // Smart Dirty-Frame Idle Skip state (cuts paused idle CPU/GPU utilization to < 1%).
    std::atomic<uint64_t> frame_revision_{1};
    uint64_t last_rendered_revision_ = 0;
    uint64_t last_rendered_scene_revision_ = 0;
    int64_t last_rendered_frame_pts_ = INT64_MIN;
    int last_rendered_fb_w_ = 0;
    int last_rendered_fb_h_ = 0;
    bool last_rendered_viewport_visible_ = false;
    uint64_t skipped_idle_frames_ = 0;

    // Coalesced non-blocking scrub target (prevents multi-second seek backlog during rapid drags).
    std::atomic<int64_t> pending_scrub_ms_{-1};
    std::atomic<bool> pending_scrub_audio_probe_{false};

    ShaderLibrary shaders_;
    FrameCompositor compositor_;
    bool compositor_ready_ = false;

    // Native video decode + miniaudio playback + Audio-Master Clock + DecoderPool + 720p Smart Proxy
    media::VideoDecoder video_decoder_;
    media::AudioEngine audio_engine_;
    media::PlaybackClock playback_clock_;
    media::DecoderPool decoder_pool_;
    media::ProxyGenerator proxy_generator_;
    bool audio_initialized_ = false;
    std::shared_ptr<media::DecodeTaskState> active_decode_task_;
    bool scrubbing_ = false;
    bool was_playing_before_scrub_ = false;
    double shuttle_rate_ = 0.0;
    std::string monitor_zoom_mode_ = "fit"; // "fit" | "50" | "100" | "200"
    bool monitor_safe_area_ = false;
    bool monitor_rule_of_thirds_ = false;
    std::chrono::steady_clock::time_point last_audio_levels_time_;

    // Lock hierarchy (strict acquisition order to prevent AB-BA deadlocks):
    //   L1: V2SessionBridge::mutex_
    //   L2: V2HostWindow::playback_mutex_
    //   L3: V2HostWindow::state_mutex_
    //   L4: V2HostWindow::ui_post_mutex_
    //   L5: VideoDecoder::request_mutex_ / FrameRingBuffer::mutex_ / scrub_frame_mutex_ / DecoderPool::mutex_
    // Rule: Never invoke external callbacks, WebView2 PostWebMessageAsJson, or Win32 modal dialogs while holding L1-L4.
    mutable std::mutex playback_mutex_;
    bool video_loaded_ = false;
    bool force_test_pattern_ = false;
    std::filesystem::path loaded_media_path_;
    std::shared_ptr<const media::DecodedVideoFrame> current_frame_;
    int64_t playhead_ms_ = 0;
    double playhead_precise_ms_ = 0.0;
    int64_t duration_ms_ = 0;
    double media_fps_ = 30.0;
    int64_t current_frame_index_ = 0;
    int64_t last_decoded_source_ms_ = -1;
    bool in_stop_frame_ = false;
    int64_t stop_frame_remaining_ms_ = 0;
    int64_t stop_frame_duration_ms_ = 0;
    bool audio_paused_for_hold_ = false;
    double playback_rate_ = 1.0;
    bool loop_enabled_ = false;
    int64_t loop_in_ms_ = 0;
    int64_t loop_out_ms_ = 0;
    float volume_ = 0.85f;
    bool muted_ = false;
    bool telemetry_dirty_ = true;

    std::mutex ui_post_mutex_;
    std::vector<std::string> pending_ui_posts_;

    Microsoft::WRL::ComPtr<ID3D11Device> d3d11_device_;
    Microsoft::WRL::ComPtr<IDCompositionDevice> dcomp_device_;
    Microsoft::WRL::ComPtr<IDCompositionTarget> dcomp_target_;
    Microsoft::WRL::ComPtr<IDCompositionVisual> dcomp_root_visual_;

    Microsoft::WRL::ComPtr<ICoreWebView2Environment> webview_env_;
    Microsoft::WRL::ComPtr<ICoreWebView2Controller> webview_controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2CompositionController> webview_comp_controller_;
    Microsoft::WRL::ComPtr<ICoreWebView2> webview_;

    mutable std::mutex state_mutex_;
    ViewportRect viewport_rect_;
    std::atomic<int> pattern_mode_{0}; // 0 = animated_pitch, 1 = demo_bars
    std::atomic<bool> playing_{false};

    std::chrono::steady_clock::time_point start_time_;
    std::chrono::steady_clock::time_point last_frame_time_;
    std::chrono::steady_clock::time_point last_telemetry_time_;
    double smoothed_fps_ = 60.0;
    uint64_t frame_counter_ = 0;
};

} // namespace replaylark::v2
