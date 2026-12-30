# Replaylark v2.0.0 Bridge Architecture Contract

This document locks the native host topology, zero-copy viewport composition modes, runtime/hardware guardrails, and typed JSON-RPC protocol between the C++20 engine (`ReplaylarkCoreLib` + `src/v2/` + `src/bridge/`) and the React/TypeScript web UI (`ui-web/`).

All v2.0.0 phases must conform strictly to this contract while keeping v1.2 (`Replaylark` + `ReplaylarkCore`) 100% buildable and regression-free.

---

## 1. Process & Window Topology

### 1.1 Single Native Win32 Host (`src/v2/V2HostWindow.hpp/.cpp`)
- `ReplaylarkV2` is a single native Win32 x64 DPI-aware host executable (`WIN32`) that links:
  - `ReplaylarkCoreLib` statically (shared SQLite3 WAL, FFmpeg decode/encode, OpenCV/ONNX vision, telestration `SceneGraph`, 2D Board, PDF Report, `HardwareProbe`, `PortablePaths`).
  - Microsoft Edge WebView2 static loader (`WebView2LoaderStatic.lib`) fetched cleanly via CMake `FetchContent` from Microsoft NuGet (`Microsoft.Web.WebView2`) without bundling Chromium.
  - System graphics libraries (`dcomp.lib`, `d3d11.lib`, `dxgi.lib`, `opengl32.lib`, `dwmapi.lib`).
- Build is controlled by CMake option `REPLAYLARK_BUILD_V2` (default `ON`), independent of `Replaylark` and `ReplaylarkCore`.

### 1.2 Zero-Copy Viewport Composition Modes
Video frames and 4-pass GLSL 3.30 Core telestration are **never** copied back to CPU RAM or base64-encoded into the DOM (`0 ms` CPU pixel readback).

1. **Primary Mode - DirectComposition (`direct_composition`):**
   - Target: Windows 10 1809+ / Windows 11 with modern GPU (Tier 1 / Tier 2) and `WGL_NV_DX_interop2` or D3D11 shared swapchain support.
   - Uses `ICoreWebView2CompositionController` (`CreateCoreWebView2CompositionController`) bound to an `IDCompositionVisual` root with transparent WebView2 background (`DefaultBackgroundColor = {0, 0, 0, 0}`).
   - The native GPU video/telestration surface sits directly behind the WebView2 visual layer in the DWM composition tree. React renders a transparent cutout stage (`background: transparent`) and floating translucent controls directly over the live 60 fps GPU surface.
2. **2015 PC Fallback Mode - Child-HWND (`child_hwnd_fallback`):**
   - Target: Hardware Tier 0 (legacy Intel HD 530 / 5500, Win10 1507-1803, drivers without WGL/D3D11 interop) or explicit CLI flags `--force-child-hwnd` / `--force-cpu`.
   - Creates a dedicated native Win32 child window (`WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS | WS_CLIPCHILDREN`) hosting an OpenGL 3.3 Core context.
   - The child HWND is docked strictly to the logical viewport bounding rect reported by React's `ResizeObserver` via `viewport.setRect({ x, y, width, height, dpr })`, scaled by `devicePixelRatio` and updated on Win32 `WM_DPICHANGED` and `WM_SIZE`.
   - **Parent Keyboard Shortcut Forwarding:** When focus is inside either the WebView2 host or the OpenGL child HWND, core transport and studio shortcuts (`Space`, `Ctrl+K`, `Ctrl+Z`, `S`, `F11`) are intercepted/forwarded deterministically to the parent host router so playback and tagging never stall due to child-window focus capture.

### 1.3 Runtime & Hardware Guardrails
- **Evergreen WebView2 Runtime Guardrail:**
  - On startup, `V2HostWindow` calls `GetAvailableCoreWebView2BrowserVersionString(nullptr, &version)`.
  - If the Evergreen Edge WebView2 Runtime is missing (e.g., air-gapped Windows 10 LTSC 2015), the host displays a clean localized Win32 `MessageBoxW` dialog with official Microsoft Edge WebView2 Evergreen Standalone Installer guidance and exits cleanly with a non-zero code instead of crashing silently.
- **2015 Tier-0 Visual Guardrail:**
  - On boot, the host exposes `hardware_tier` (`0 | 1 | 2`) via `system.getHardwareInfo` and pushes an initial `system.ready` event.
  - When `hardware_tier === 0` (or `--force-cpu`), `ui-web` automatically sets `document.documentElement.dataset.reducedEffects = "true"`.
  - CSS rules under `[data-reduced-effects="true"]` and `@media (prefers-reduced-transparency: reduce)` disable `backdrop-filter: blur(...)` and replace translucent glass surfaces with crisp opaque Sumi Graphite / Daylight Paper tokens to guarantee 60 fps UI responsiveness on 2015 iGPUs.
- **V8 Memory & Process Hygiene:**
  - `CoreWebView2EnvironmentOptions` passes `--js-flags=--max-old-space-size=1024` to cap V8 heap growth.
  - Local assets are served exclusively via strict virtual host mappings (never `file://` or open localhost ports):
    - `https://app.replaylark.local/` -> `<master_root>/ui-web/dist/` (or portable `<runtime_dir>/ui-web/`)
    - `https://assets.replaylark.local/` -> `<master_root>/assets/`
  - User data folder is stored under `PortablePaths::cacheDir() / "webview2"` so portable mode stays self-contained.
  - On `WM_CLOSE` / `WM_DESTROY`, the host enforces explicit teardown order: stop render timer -> release OpenGL 3.3 context & child HWND -> `controller->Close()` -> release `ICoreWebView2*` and `IDComposition*` COM pointers -> `PostQuitMessage(0)`. Zero zombie `msedgewebview2.exe` processes may remain.

---

## 2. Typed JSON-RPC Protocol (`src/bridge/` <-> `ui-web/src/bridge/`)

Transport: WebView2 native `window.chrome.webview.postMessage(...)` (UI -> C++) and `ICoreWebView2::PostWebMessageAsJson(...)` (C++ -> UI). All payloads are UTF-8 JSON objects.

### 2.1 Message Envelopes

**Request (UI -> C++):**
```json
{
  "id": 1,
  "method": "system.ping",
  "params": { "client_ts_ms": 1735574400000 }
}
```

**Response (C++ -> UI):**
```json
{
  "id": 1,
  "ok": true,
  "result": { "pong": true, "server_ts_ms": 1735574400001 }
}
```

**Error Response (C++ -> UI):**
```json
{
  "id": 1,
  "ok": false,
  "error": {
    "code": "METHOD_NOT_FOUND",
    "message": "Unknown RPC method: foo.bar"
  }
}
```

**Push Event (C++ -> UI, unsolicited):**
```json
{
  "event": "telemetry.playhead",
  "payload": {
    "time_ms": 12450,
    "fps": 60.0,
    "playing": true,
    "composition_mode": "direct_composition"
  }
}
```

Standard error codes:
- `PARSE_ERROR`: Malformed JSON or missing required envelope fields (`id`, `method`).
- `METHOD_NOT_FOUND`: Unregistered RPC method name.
- `INVALID_PARAMS`: Missing or out-of-range parameter values.
- `INTERNAL_ERROR`: Unhandled exception or native subsystem failure.
- `UNAVAILABLE`: Subsystem not yet initialized in the active phase.

### 2.2 Separated High-Frequency Telemetry Channel
- 60 Hz playhead updates (`telemetry.playhead`), live FPS counters, and pointer-drag coordinates **must never** trigger React root `setState` re-renders.
- `ui-web/src/bridge/rpc.ts` routes high-frequency push events (`telemetry.*`) through an imperative subscriber registry (`subscribeTelemetry(eventName, listener)`).
- UI widgets that display playhead time, scrubbers, or live FPS attach via `useEffect` + DOM `ref` mutations (or `requestAnimationFrame`-coalesced local refs), keeping React shell reconciliation at `0 Hz` during active 60 fps playback.

### 2.3 Canonical v2.0.0 Method Namespaces

| Namespace | Responsibility | Phase 0 / Target Methods |
| :--- | :--- | :--- |
| `system.*` | Lifecycle, health, hardware tier, WebView2 diagnostics | `system.ping`, `system.getHardwareInfo`, `system.setReducedEffects` |
| `viewport.*` | Zero-copy viewport rect sync, test pattern, composition state | `viewport.setRect`, `viewport.toggleTestPattern`, `viewport.getState` |
| `project.*` | SQLite3 WAL project open/create/save/recent list | `project.listRecent`, `project.open`, `project.create`, `project.close` |
| `media.*` | FFmpeg probe, proxy generation, playback transport & seek | `media.import`, `media.play`, `media.pause`, `media.seek`, `media.stepFrame` |
| `tagging.*` | Coding boards, hotkeys, clip CRUD, Sportscode XML/CSV | `tagging.listBoards`, `tagging.triggerEvent`, `tagging.listClips`, `tagging.exportXml` |
| `editor.*` | Workspace state, undo/redo (`CommandStack`), selection | `editor.undo`, `editor.redo`, `editor.setWorkspace` |
| `timeline.*` | Sequences, strips, stop-frames, time-remapping | `timeline.getSequence`, `timeline.insertClip`, `timeline.addStopFrame` |
| `telestration.*` | 3D/2D `SceneGraph`, homography, turf keying, tracking | `telestration.addObject`, `telestration.updateObject`, `telestration.setTurfKey` |
| `board2d.*` | 2D tactical board documents, keyframes, animation | `board2d.listDocuments`, `board2d.updateKeyframe`, `board2d.insertToTimeline` |
| `report.*` | PDF Report Studio snapshots, sections, A4 export | `report.getDocument`, `report.captureSnapshot`, `report.exportPdf` |
| `export.*` | Hardware/software video render queue & progress | `export.startJob`, `export.cancelJob`, `export.getQueue` |
| `presenter.*` | Dual-screen clean feed (`F11`) monitor selection | `presenter.listMonitors`, `presenter.toggleDualScreen` |
| `settings.*` | Portable `settings.json`, theme, accent, i18n locale | `settings.get`, `settings.update`, `settings.setLocale` |

---

## 3. Phase 0 Headless Verification Contract (`ReplaylarkV2.exe`)

`ReplaylarkV2.exe --self-test-v2-bridge` runs non-interactively without opening a visible window, verifies:
1. Evergreen Edge WebView2 Runtime detection (`GetAvailableCoreWebView2BrowserVersionString`).
2. `HardwareProbe::detect()` tier classification (`0 | 1 | 2`) and default viewport composition mode selection.
3. Thread-safe `RpcDispatcher` round-trip (`system.ping`, `system.getHardwareInfo`, `viewport.setRect`, `viewport.toggleTestPattern`, and error handling on unknown methods) with microsecond latency measurement.

Emits a single-line JSON report to stdout and exits `0` on pass or non-zero on failure.
