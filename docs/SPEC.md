# Replaylark v1.0.0 Technical Specification

## 1. Brand and Naming

- **Product Name:** `Replaylark`
- **UI Wordmark:** `replaylark` (lowercase, paired beside the logo mark in the top bar)
- **Tagline:** `"A play button that takes flight."`
- **License:** MIT License (with dynamically linked LGPLv2.1+ FFmpeg shared DLLs in `./runtime/`)
- **Portable Master Folder:** `Replaylark/`
- **Launcher Binary:** `Replaylark.exe` (thin Win32 bootstrapper managing environment, single-instance guard, and launching core)
- **Core Binary:** `runtime/ReplaylarkCore.exe`
- **Read-Only Fallback Directory:** `%LOCALAPPDATA%\Replaylark\` (used automatically if the portable folder is read-only)
- **Single-Instance Mutex:** `Global\Replaylark_SingleInstance_Mutex`
- **Brand Assets:**
  - `assets/logo-icon.svg` - Rounded square (`rx="14"`) in Royal Indigo `#331D8A`, swept-back wings in Lark Pink `#F8B4CB`, white play triangle `#FFFFFF`, eye dot `#331D8A`
  - `assets/logo-mark-dark.svg` - Transparent dark-UI mark (`#F8B4CB` wings, `#FFFFFF` triangle, `#0F1012` eye cutout)
  - `assets/logo-mark-light.svg` - Transparent light-UI mark (`#EC8AB0` wings, `#331D8A` triangle, `#FFFFFF` eye cutout)
  - `assets/app.rc` - Win32 icon and `VERSIONINFO` resource (`app.ico` rasterized `16..256px` in Phase 1)

## 2. Core Technology Stack

- **Language & Build:** C++20, CMake, MSVC (Windows 10/11 x64)
- **Graphics & UI:** OpenGL 3.3 Core Profile, GLFW, GLAD, Dear ImGui, FreeType
- **Media & Audio:** FFmpeg (shared DLLs: `avcodec`, `avformat`, `avutil`, `swscale`, `swresample`), miniaudio
- **Vision & Optional AI:** OpenCV (classical 0-VRAM tracking default), optional ONNX Runtime with DirectML backend
- **Data & Config:** SQLite3 (WAL mode inside `<project_dir>`), `nlohmann/json` (UTF-8 templates, locales, presets)
- **Reports & Utilities:** `libharu` (PDF), `QR-Code-generator`, `spdlog` (logs to `./logs/`), GoogleTest (dev only)

## 3. 3-Tier Universal Hardware Adaptation Matrix (2015 Baseline+)

Baseline target: 2015-era dual/quad-core CPU, GTX 1050 2 GB (or equivalent), 8 GB system RAM.

| Tier | Typical Hardware | Video Decode | Video Encode | Tracking Engine | Proxy / Buffer Budget |
| :--- | :--- | :--- | :--- | :--- | :--- |
| **Tier 0** | CPU / 2015 iGPU (no dedicated GPU) | Software (`FFmpeg` SW) | `libx264` (CPU) | Classical OpenCV (0 VRAM) | Auto-Proxy 720p mandatory on >=1080p60/4K; 16-frame ring buffer |
| **Tier 1** | GTX 950/1050 (2-4 GB), AMD RX 460, Intel HD 530 | `D3D11VA` / `DXVA2` -> SW fallback | `NVENC` / `AMF` / `QSV` -> `libx264` fallback | Classical OpenCV default; optional lightweight DirectML ONNX | Auto-Proxy 720p recommended on 4K/high-bitrate; 16-20 frame ring buffer |
| **Tier 2** | Modern RTX / RX / Intel Arc (6 GB+ VRAM) | `D3D11VA` / `DXVA2` -> SW fallback | `NVENC` / `AMF` / `QSV` -> `libx264` fallback | Classical OpenCV + optional DirectML ONNX detector/tracker | Optional Auto-Proxy 720p for 4K+; 20-24 frame ring buffer |

### Runtime Resource Guardrails

- **Graphics API Floor:** OpenGL 3.3 Core Profile (compatible across 2015-era drivers)
- **Frame Ring Buffer:** Bounded `16-24` decoded frames
- **Memory Budget:** `< 850 MB` system RAM during active 720p/1080p playback
- **VRAM Budget:** `150-350 MB` baseline GPU footprint (excluding optional DirectML ONNX sessions)
- **Graceful Fallback:** Any hardware decode/encode or DirectML initialization failure automatically falls back to software decode, `libx264` encode, or classical OpenCV tracking with clear status notification.

## 4. Multi-Format Media and Export

- **Supported Input Containers:** `.mp4`, `.mov`, `.mkv`, `.avi`, `.ts`, `.m2ts`, `.mts`, `.mxf`, `.webm`
- **Supported Input Codecs:** H.264, H.265 (HEVC), VP9, AV1, ProRes (via FFmpeg)
- **VFR-Safe Seeking:** Dedicated `PacketIndex` mapping PTS/DTS keyframes for deterministic frame-accurate scrubbing and stop-frame holds on variable frame rate (VFR) captures
- **Auto-Proxy Pipeline:** Generates lightweight 720p intra/short-GOP proxy inside `./data/cache/` or `<project_dir>/cache/` while preserving original media references for final export
- **Tactical Data Interop:** Sportscode-compatible `.xml` and `.csv` import/export for event tags, lead/lag windows, and custom labels
- **Export Outputs:**
  - `.mp4` (H.264 with composited telestration, stop-frames, and inserted 2D board clips)
  - `.png` (high-resolution annotated stills and 2D board snapshots)
  - `.pdf` (vector/raster tactical storyboard report with QR metadata via `libharu`)

## 5. Workspaces, Dual-Screen, and Studio Settings

### 5.1 Four Core Workspaces

1. **Tagging Studio**
   - Customizable JSON coding boards (e.g., `Pro_Tactical.json`, `Simple_Youth.json`)
   - Single-key hotkeys, toggle/lead-lag event recording, team/player qualifiers, instant clip replay
   - Timeline event matrix with Sportscode `.xml`/`.csv` import and export
2. **Video Editor & Telestration**
   - Drawing modes: `Static` (screen-space), `Hybrid 3D` (anchored pitch perspective), `Dynamic 3D` (tracked across camera motion)
   - GLSL turf keying shader so ground overlays sit naturally under players
   - Stop-Frame holds with smooth fade/pause duration controls
   - Reusable Drawing States (`assets/templates/drawing_states/Default_States.json`) covering `player_ring`, `spotlight`, `arrow_path`, `zone_polygon`, `ruler_measure`, `offside_line`
3. **2D Tactical Board**
   - Parametric pitch blueprints (`FIFA_105x68.json`, `Futsal_40x20.json`)
   - Animated player tokens, ball path, passing lanes, and shaded zones
   - Direct insert of animated board sequences onto the video timeline, plus standalone `.mp4` and `.png` export
4. **PDF Report Studio**
   - Automatic tagging statistics summary tables and visual timelines
   - Composited storyboard frames from annotated moments and 2D tactical diagrams
   - Independent report output language (decoupled from active UI language)

### 5.2 Dual-Screen Presenter Mode

- Shared-OpenGL-context secondary borderless/fullscreen window targeting an external display ("Extend Display")
- Clean program output without editor chrome, inspector panels, or hotkeys overlay
- Synchronized scrubbing, stop-frames, live telestration reveal, and 2D board transitions

### 5.3 Centered Studio Settings (01-06)

- `01` **General & Language:** UI language, default report output language, single-instance behavior, project defaults
- `02` **Appearance & Accents:** Theme (`Sumi Graphite`, `Daylight Paper`, `System`), accent swatch (`Indigo`, `Orange`, `Green`, `Red`, `Blue`), UI scale
- `03` **Hardware & Performance:** Tier detection override, decode/encode backend selection, frame ring buffer size (`16-24`), RAM/VRAM telemetry
- `04` **Media & Auto-Proxy:** Auto-Proxy threshold, proxy resolution (720p), cache directory (`./data/cache/`), cleanup policy
- `05` **Tracking & AI:** Default classical OpenCV tracker settings, optional DirectML ONNX runtime toggle, model folder (`./models/`)
- `06` **Shortcuts & Storage:** Coding board bindings, playback/telestration hotkeys, portable vs fallback storage paths, log viewer (`./logs/`)

## 6. UI Design System and Localization

### 6.1 Vellum-Inspired Neutral Studio UI

- **95% Neutral Video-Safe Canvases:** Zero color cast adjacent to pitch footage
  - **Dark (`Sumi Graphite`):** `#0F1012` primary canvas
  - **Light (`Daylight Paper`):** `#F7F7F5` primary canvas
  - **System:** Follows OS light/dark preference
- **5 Accent Swatches:**
  - `Indigo` (Brand Default): `#5B4CE6` / `#331D8A` with subtle Lark Pink `#F8B4CB` highlight reserved for brand accents
  - `Orange`
  - `Green`
  - `Red`
  - `Blue`
- **Anti-Theme-Leak Rule:** Accents are restricted strictly to active selection indicators, primary actions, focus rings, and keyframe markers. Video canvases, neutral panels, and report previews never inherit saturated theme tinting.

### 6.2 Typography

- **Primary UI Font:** `Segoe UI` (system-native, crisp DirectWrite/FreeType rendering)
- **Monospace / Tabular Numbers:** `Cascadia Mono` (timecodes, frame indices, measurements, and telemetry)

### 6.3 Localization (13 LTR Languages)

- Supported UI and report locales: `id`, `en`, `es`, `fr`, `de`, `it`, `pt`, `nl`, `ru`, `vi`, `ja`, `ko`, `zh`
- Glyph coverage via Windows System Font Merging into FreeType/Dear ImGui atlases (keeping bundled installer footprint minimal)
- Starter dictionaries included in Phase 0: `assets/locales/en.json` and `assets/locales/id.json`

## 7. Portable Workspace Layout

```text
Replaylark/
  Replaylark.exe               # Launcher (built Phase 1+)
  runtime/                     # Core exe + FFmpeg/OpenCV/ONNX shared DLLs
  assets/
    fonts/
    icons/
    locales/                   # UTF-8 JSON UI & report dictionaries
    shaders/                   # GLSL 3.3 Core shaders (incl. turf keying)
    templates/
      coding_boards/
      drawing_states/
      pitch_blueprints/
      pdf_templates/
    logo-icon.svg
    logo-mark-dark.svg
    logo-mark-light.svg
    app.rc
  models/                      # Optional user-supplied *.onnx models
  data/
    projects/                  # Local-first project folders (<project_dir>)
    cache/                     # Auto-proxy clips and thumbnails
  logs/                        # Rotating spdlog files
  docs/
    SPEC.md
  src/
    launcher/
    core/
    data/
    media/
    tagging/
    vision/
    telestration/objects/
    timeline/
    board2d/
    report/
    render/
    ui/
  tests/
  packaging/
```

All internal paths resolve relative to the executable directory (`./data/`, `./runtime/`, `./models/`, `./logs/`, `<project_dir>`). No absolute developer paths are permitted anywhere in configuration, templates, or source code.

## 8. Nine-Phase Roadmap (Phases 0-8)

- **Phase 0 - Workspace & Spec Bootstrap:** Directory layout, `.gitignore`, brand SVG assets, `app.rc`, MIT license, third-party notices, `docs/SPEC.md`, starter templates, and `en`/`id` locales.
- **Phase 1 - Build Toolchain, Launcher & Core Shell:** CMake/vcpkg setup, rasterized `app.ico` (`16..256px`), `Replaylark.exe` launcher with single-instance mutex and read-only fallback, OpenGL 3.3 + Dear ImGui neutral studio shell, fonts, theme system, Settings 01-06 UI skeleton.
- **Phase 2 - Media Engine & Auto-Proxy:** FFmpeg dynamic loader, hardware decode fallback (`D3D11VA`/`DXVA2` -> SW), VFR-safe `PacketIndex`, bounded `16-24` frame ring buffer, `miniaudio` sync, 720p Auto-Proxy generator.
- **Phase 3 - SQLite Data Layer & Tagging Studio:** Project schema, coding board loader (`Pro_Tactical`, `Simple_Youth`), hotkey tagging engine, lead/lag windows, timeline matrix, Sportscode `.xml`/`.csv` interop.
- **Phase 4 - Telestration Engine & Turf Keying:** `Static` / `Hybrid 3D` / `Dynamic 3D` drawing objects, reusable Drawing States, GLSL turf keying shader, Stop-Frame hold clips, interactive canvas gizmos.
- **Phase 5 - Classical Vision & Optional DirectML AI:** 0-VRAM OpenCV tracker and pitch homography pipeline, optional ONNX Runtime DirectML detector plugin loader with safe CPU/classical fallback.
- **Phase 6 - 2D Tactical Board & Timeline Composition:** Parametric blueprints (`FIFA_105x68`, `Futsal_40x20`), animated board sequences, direct insert into master video timeline, standalone `.png`/`.mp4` board export.
- **Phase 7 - Dual-Screen Presenter & PDF Report Studio:** Shared-context Extend Display presenter window, `libharu` PDF generator with auto stats, composited storyboards, QR metadata, independent report language selector.
- **Phase 8 - Hardening, Localization & Portable Packaging:** Complete remaining 11 LTR locales, GoogleTest regression suite, 2015 Tier 0/1 memory and VRAM profiling, portable `.zip` packaging script, LGPL compliance bundle verification.

## 9. Explicit v2.0 Non-Goals

The following items are intentionally out of scope for Replaylark v1.0.0 and deferred to v2.0 or later:

- Multi-camera frame synchronization and angle switching
- Live RTSP / SDI / NDI capture and live broadcast telestration
- Arabic / Hebrew RTL text shaping and bidirectional layout
- Cloud sync, team accounts, or mandatory online telemetry
