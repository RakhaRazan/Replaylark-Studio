# Replaylark

**"A play button that takes flight."**

Replaylark is a portable, local-first football tactical video analysis studio and non-linear video editor (NLE) for Windows 10/11 (x64). Powered by a **Hybrid C++20 + OpenGL 3.30 Core + Windows WebView2** architecture, Replaylark delivers native zero-copy GPU video playback, real-time GLSL 3.30 shaders, and 3D pitch-anchored telestration beneath a modern studio interface—engineered from the ground up to run smoothly on 2015-era 8 GB RAM laptops as well as modern workstations.

---

## Core Workspaces & Presenter Mode

1. **Tagging Studio**
   - Customizable JSON coding boards (`Pro_Tactical.json`, `Simple_Youth.json`) with single-key hotkeys, pre/post-roll and toggle recording, team/player qualifiers, auto-moment suggestions, and instant clip review.
   - Multi-column filter/sorter and Sportscode-compatible `.xml` / `.csv` import and export.
2. **Video Editor, Pro NLE & 3D Telestration**
   - **3D Tactical Telestration:** `Static`, `Hybrid 3D` (pitch-anchored perspective), and `Dynamic 3D` (camera-motion and player-tracked) drawing modes with GLSL 3.30 **Turf Keying** so pitch graphics sit naturally beneath players. Includes Player Rings, Spotlights, Curved Arrows, Zones, Distance Rulers, Offside Lines, Connected Lines, styled Text Callouts, Magnifier Loupe, Scene Dimming, Pro Color Picker (SV/Hue/Alpha/Hex + Eyedropper), Lower-Thirds, and Club Watermarks.
   - **Pro NLE Playback & Multi-Track Timeline:** Audio-master playback clock with J-K-L shuttle, active-window decoder pooling, live Stereo Audio VU meter, collapsible Media Bin with hover-scrubbing, 4-level hierarchical waveform LOD, magnetic snapping with hysteresis, Razor (`C`), Ripple/Rolling/Slip/Slide edits, auto-crossfade overlaps, Stop-Frame holds, Exportable Speed Ramping, In/Out (`I`/`O`) range markers, and Track Mute/Solo/Lock controls.
   - **Effects, Keyframes, Audio Mastering & 0-VRAM Stabilization:** Declarative flat `EffectStack` with `O(log K)` Bezier & Monotonic Hermite keyframe curves, on-canvas Transform/Crop/Rotate gizmo, single-pass GLSL 3.30 Uber Color Grade, 9-tap CAS Sharpen, 2-pass Separable Gaussian Blur, 5 broadcast transitions (`Dissolve`, `Dip to Black`, `Wipe`, `Slide`, `Push`), 32-bit float `AudioMasterBus` (per-sample equal-power fades, VO Auto-Ducking, post-mix limiter), and non-destructive 2-pass OpenCV + GLSL **Sideline Stabilization** (zero GPL `libvidstab`, zero extra VRAM during playback).
   - **Unified Background Jobs & Preset-First Export:** Non-blocking background queue for proxies, waveforms, auto-suggest, stabilization, and video renders with delivery presets (`WhatsApp / Coach 720p`, `Match HD 1080p`, `Broadcast 4K`, `Custom`).
3. **2D Tactical Board**
   - Parametric FIFA (`105x68m`) and Futsal (`40x20m`) pitch blueprints with multi-step animated player tokens, formation presets, ball trajectories, passing lanes, and shaded zones.
   - Insert animated board clips directly onto the video timeline, capture snapshots into the PDF Report storyboard, or export standalone `.mp4` and `.png` diagrams.
4. **Auto PDF Report Studio**
   - Automatically aggregates match statistics, phase charts, annotated storyboard frames, 2D board snapshots, and optional QR metadata into clean A4 PDF reports (`Minimalist Light` and `Dark Brief` templates).
5. **Dual-Screen Presenter Mode (`F11`)**
   - Shared-OpenGL-context borderless/fullscreen clean program output for external monitors or projectors ("Extend Display") without editor chrome, with safe hot-unplug recovery.

---

## Quickstart (Zero-Install Portable)

1. **Download & Extract** the latest `Replaylark-*-Windows-x64-Portable.zip` archive from the **GitHub Releases** page anywhere on your PC (desktop, USB drive, or `Program Files`). No installer or administrator rights required.
2. **Launch** by double-clicking `Replaylark.exe`.
   - If the folder is writable, projects, cache, settings, WebView2 profile (`./data/webview2_cache/`), and logs stay fully portable inside `./data/` and `./logs/`.
   - If placed in a read-only folder (such as `Program Files`), Replaylark automatically redirects all writable data to `%LOCALAPPDATA%\Replaylark\`.
3. **Try Immediately Without Match Footage:** Click **Try Interactive 3D Demo** on the Start Screen to explore 3D pitch calibration, telestration, and timeline editing right away.
4. **Optional AI Tracking Weights:** Place optional `.onnx` models (`yolo11n_football.onnx` and/or `pitch_keypoints_lite.onnx`) inside `./models/` (or import them via **Settings -> Tracking**). Replaylark works out of the box without them using 0-VRAM classical OpenCV tracking.

---

## Tutorials & Workflows

### Tutorial 1: Importing Match Footage & Tagging Moments
1. **Create a Project:** Drag and drop a match video (`.mp4`, `.mkv`, `.mov`, etc.) onto the Start Screen dropzone, or click **Import Match Video...** (`Ctrl+I`).
   - For high-bitrate 1080p60/4K or HEVC footage on older laptops, Replaylark can automatically build a lightweight 720p edit proxy in the background (trackable from the top-right **Jobs** pill).
2. **Choose a Coding Board:** Open the **Tagging** workspace and select a board preset (`Pro_Tactical.json` or `Simple_Youth.json`).
3. **Tag Live During Playback:**
   - Press `Space` to play/pause or use `J` / `K` / `L` to shuttle backwards, pause, and fast-forward (`1x`, `2x`, `4x`).
   - Tap coding hotkeys (for example `Q` Buildup, `W` Progression, `E` Final Third, `S` Shot, `1/2/3` Press/Block) to create pre/post-roll clips automatically.
4. **Filter & Share Data:** Filter tagged clips by phase, team, or player in the right panel, or export the event list to Sportscode `.xml` / `.csv`. Click any tagged clip to jump straight into the **Editor** for tactical breakdown.

---

### Tutorial 2: 3D Pitch Calibration, Turf Keying & Tactical Telestration
1. **Calibrate the Pitch (Optional for 3D Perspective):**
   - In the **Editor** workspace, click the pitch calibration control in the monitor header and align the reference points to visible pitch lines (penalty box corners, halfway line, touchlines).
   - Once calibrated, rings, arrows, zones, and distance rulers project cleanly onto the 3D grass plane.
2. **Enable Turf Keying:** Toggle **Turf Keying** in the monitor header so pitch overlays automatically mask behind players' bodies and kits instead of covering them.
3. **Draw Tactical Graphics (`1`–`9`):**
   - Select tools from the left rail or press number keys (`1`–`9`): Player Ring, Spotlight, Curved Arrow, Shaded Zone, Distance Ruler, Offside Line, Connected Line, **Text Callout (`8`)**, and **Magnifier Loupe (`9`)**.
   - **Text Callouts:** Select Tool `8`, click once anywhere on the pitch, type your note, and press `Enter` to commit (`Shift+Enter` for a new line). Double-click any text callout to edit it again.
   - **Custom Colors:** Click the rainbow swatch in the floating MiniToolbar or the right Inspector to open the **Pro Color Picker** (SV square, Hue, Opacity, `#HEX` input, broadcast presets, and **Eyedropper** to sample jersey colors directly from the video).
   - **Transform & Rotate:** Drag corner/edge handles to resize, drag the top rotation stalk (`Shift` snaps in `15°` steps), or drag vertex points directly on arrows, rulers, and polygons.
4. **Highlight Key Players:** Toggle **Scene Dimming** in the monitor header to subtly darken the background pitch while keeping Spotlights and Player Rings bright and sharp.

---

### Tutorial 3: Pro NLE Timeline Editing, Stop-Frames & Audio Mastering
1. **Manage Assets with the Media Bin:** Click the **Media Bin** tab on the left Editor rail to hover-scrub thumbnails and drag additional angles, music, or graphics onto the timeline tracks.
2. **Cut & Arrange Clips:**
   - Press `S` to split at the playhead, or switch to the **Razor Tool (`C`)** and click directly on any clip.
   - Hold `Ctrl` + Mouse Wheel anywhere over the timeline to zoom anchored to your cursor, or drag the left/right caps of the horizontal zoom bar.
   - Drag one clip slightly over an adjacent clip on the same track to automatically create a **Crossfade Overlap** (click the overlap badge to switch between `Dissolve`, `Dip to Black`, `Wipe`, `Slide`, or `Push`).
   - Use **Track Headers** on the left to **Mute (`M`)**, **Solo (`S`)**, **Lock**, **Hide**, or adjust per-track gain.
3. **Insert Tactical Stop-Frames (Freeze & Explain):**
   - Move the playhead to the exact tactical moment and press `H` (or click **Stop-Frame** on the timeline toolbar).
   - Choose a duration preset (`1s`–`10s`) or type a custom duration (`0.5s`–`60s`), or drag the right edge of the Stop-Frame strip directly on the timeline.
4. **Audio Fades & Voice-Over Auto-Ducking:**
   - Drag the top-left / top-right corner handles on Video, Music, or Voice-Over clips to add smooth **Equal-Power** audio fades without clicks.
   - Record commentary via WASAPI (`+ Add -> Record VO`); enable **VO Auto-Ducking** so match crowd noise and background music dip smoothly whenever you speak.

---

### Tutorial 4: Sideline Stabilization, Color Grading & Keyframe Animation
1. **Stabilize Handheld Sideline Footage (0-VRAM Playback):**
   - Select your video clip on the timeline and open the **Sideline Stabilization** card in the right Inspector (or select it from the left **FX & Transitions** drawer).
   - Click **Analyze Sideline Motion** to run Pass 1 in the background (powered by cleanroom OpenCV optical flow + 4-DOF RANSAC tuned to ignore moving players).
   - Once finished, adjust **Mode** (`Football Pan`, `Gaussian Smooth`, or `Tripod Lock`), **Smoothing**, and **Max Auto-Zoom Cap** (`100%`–`125%`) with instant live preview and zero black borders.
2. **Color Grading & Sharpening:**
   - Open the left **FX & Transitions** drawer and click **Uber Color Grade**, **CAS Sharpen**, or **Gaussian Blur** to apply it to the selected clip (or drag it onto any clip).
   - Scrub numeric fields horizontally (`Shift+Drag` for fine precision) to dial in Exposure, Contrast, Saturation, White Balance, or Sharpening in real time.
3. **Animate Any Parameter with Keyframes & Transform Gizmo:**
   - Click the **Diamond** icon beside any effect or transform parameter to set keyframes at the current playhead, then expand the inline **Keyframe Curve Drawer** to pick `Linear`, `Hold`, `Monotonic Hermite`, or drag `Cubic Bezier` easing handles.
   - Toggle **Transform** in the monitor header to pan, crop, rotate, or zoom into tactical pockets directly on the video canvas.

---

### Tutorial 5: 2D Tactical Boards, Auto PDF Reports & Exporting
1. **Build Animated 2D Set-Pieces:**
   - Switch to the **Tactics** workspace, pick a FIFA or Futsal pitch and starting formation, reposition player tokens, and add animation steps to visualize passing sequences or pressing traps.
   - Click **Insert Into Timeline** to place the animated clip directly into your video breakdown, or **Save to Report** to attach a clean diagram snapshot.
2. **Generate an Auto PDF Match Report:**
   - Open the **Report** workspace, choose **Minimalist Light** or **Dark Brief**, and pick an output language (independent of your UI language).
   - Review the live A4 preview (match stats, phase distribution, annotated telestration frames, and 2D diagrams) and export to `.pdf`.
3. **Export Video (Non-Blocking) & Present Live:**
   - Optionally press `I` and `O` on the timeline to mark an export range.
   - Open **Export**, choose a preset (`WhatsApp / Coach 720p`, `Match HD 1080p`, `Broadcast 4K`, or `Custom`), verify the estimated file size, and click **Start Render**. You can close the modal immediately and monitor or cancel the render from the top-right **Jobs** drawer while continuing to work.
   - Press `F11` anytime during team meetings to send a clean, HUD-free fullscreen feed to a secondary monitor or projector.

---

## Essential Keyboard Shortcuts

> All shortcuts can be customized in **Settings -> Shortcuts** (`Ctrl+,`), and every action is searchable via the **Command Palette (`Ctrl+K`)**.

| Scope | Shortcut | Action |
| :--- | :--- | :--- |
| **Global** | `Ctrl+K` / `Ctrl+,` | Open Command Palette / Open Studio Settings |
| **Project** | `Ctrl+I` / `Ctrl+O` / `Ctrl+S` | Import Match Video / Open Project / Save Project |
| **History** | `Ctrl+Z` / `Ctrl+Shift+Z` (`Ctrl+Y`) | Context-Aware Undo / Redo (Editor or Timeline) |
| **Presenter** | `F11` | Toggle Dual-Screen Clean Presenter Output |
| **Playback** | `Space` / `J` `K` `L` | Play-Pause / Shuttle Reverse, Pause, Forward (`-4x..+4x`) |
| **Stepping** | `Left` / `Right` | Step Backward / Forward 1 Frame |
| **Range** | `I` / `O` | Set Timeline Export In / Out Point |
| **Timeline** | `V` / `C` / `S` / `H` | Select Tool / Razor Cut / Split at Playhead / Insert Stop-Frame |
| **Timeline** | `Delete` / `Shift+Delete` / `Ctrl+Wheel` | Delete Clip / Ripple Delete / Cursor-Anchored Zoom |
| **Telestration** | `1`–`9` | Switch Drawing Tool (`8` = Text Callout, `9` = Magnifier) |

---

## System Requirements & 2015 PC Compatibility

| Component | Minimum (2015 Baseline - Tier 0/1) | Recommended (Modern - Tier 2) |
| :--- | :--- | :--- |
| **OS** | Windows 10 / 11 (64-bit) + Microsoft Edge WebView2 Evergreen Runtime | Windows 10 / 11 (64-bit) |
| **CPU** | Dual/Quad-Core x64 (SSE4.2) | 4+ Physical Cores x64 (AVX2) |
| **RAM** | 8 GB | 16 GB+ |
| **GPU** | OpenGL 3.3 Core (GTX 950/1050 2 GB, RX 460, Intel HD 530, or CPU-only fallback) | DirectX 12 / OpenGL 3.3+ GPU with 6 GB+ VRAM (NVENC / AMF / QSV) |
| **Storage** | ~250 MB for app + project media space | SSD recommended for 1080p60 / 4K media |

- **2015 PC Guardrails:**
  - **Automatic 3-Tier Adaptation:** Hardware decode (`D3D11VA`/`DXVA2`), hardware encode (`NVENC`/`AMF`/`QSV`), and DirectML AI automatically fall back to CPU software decode, LGPL `libopenh264` encode, and 0-VRAM classical OpenCV tracking when hardware acceleration is unavailable.
  - **Tier-0 Reduced Effects:** Systems classified as Tier 0 (or launched with `--force-cpu`) automatically disable `backdrop-filter: blur` overhead in favor of crisp solid surfaces.
  - **Child-HWND Airspace Fallback:** Legacy GPUs (or `--force-child-hwnd`) automatically fall back from DirectComposition to a Child-HWND OpenGL 3.3 surface with coordinated modal/popover airspace locks.
  - **V8 Memory Cap & Bounded Decoding:** WebView2 runs with `--js-flags=--max-old-space-size=1024` and the C++20 `DecoderPool` suspends distant clip decoders outside `±1000 ms` of the playhead to stay comfortably under an 850 MB process RAM budget.
  - **Evergreen WebView2 Runtime:** Built into Windows 11 and modern Windows 10; on air-gapped Windows 10 LTSC machines, install the official [Microsoft Edge WebView2 Evergreen Standalone Installer](https://developer.microsoft.com/microsoft-edge/webview2/).

### Useful Launch Flags (Troubleshooting Legacy Hardware)
- `Replaylark.exe --force-child-hwnd` — Force legacy OpenGL 3.3 Child-HWND viewport mode on older GPU drivers.
- `Replaylark.exe --force-cpu` — Force software decode/encode and Tier-0 solid UI effects without hardware acceleration.

---

## Supported Media & Export Formats

- **Video Inputs:** `.mp4`, `.mov`, `.mkv`, `.avi`, `.ts`, `.m2ts`, `.mts`, `.mxf`, `.webm` (H.264, H.265/HEVC, VP9, AV1, ProRes; VFR-safe frame-accurate seeking via `PacketIndex` + optional 720p Auto-Proxy).
- **Tactical Data Interop:** Sportscode `.xml` (import/export), RFC-4180 `.csv` (export).
- **Exports:** `.mp4` / `.mkv` / `.mov` (H.264/H.265 + AAC audio), `.png` (annotated stills & 2D boards), `.pdf` (multi-page A4 tactical reports).

---

## Localization (13 Languages, English Default)

Replaylark launches in **English (`en`)** by default on a clean cold start regardless of host OS locale, and ships with complete UI and report localization across 13 LTR languages:

- English (`en` - default)
- Bahasa Indonesia (`id`)
- Espanol (`es`)
- Francais (`fr`)
- Deutsch (`de`)
- Italiano (`it`)
- Portugues (`pt`)
- Nederlands (`nl`)
- Russkiy (`ru`)
- Tieng Viet (`vi`)
- Nihongo (`ja`)
- Hangugeo (`ko`)
- Zhongwen (`zh`)

**Independent PDF Output Language:** The PDF Report Studio lets you choose a report output language independently from the active UI language (for example, edit in English and export a match report in Bahasa Indonesia or Japanese).

---

## Licensing

- **Replaylark Core:** Released under the [MIT License](LICENSE).
- **Cleanroom License Policy:** 100% MIT + Apache-2.0 + permissive libraries + dynamically linked LGPL-2.1+ FFmpeg shared DLLs in `./runtime/`. **ZERO** GPL components (`libvidstab`, `libx264`, `libx265`) and **ZERO** LGPL-3.0 (`MediaCore`) components are linked or bundled. Frontend assets in `./runtime/web_ui/` are built from MIT/BSD-licensed libraries (React, Tailwind CSS, Vite, Microsoft Edge WebView2 SDK). See [THIRD_PARTY_NOTICES.txt](THIRD_PARTY_NOTICES.txt) for full third-party license notices.
