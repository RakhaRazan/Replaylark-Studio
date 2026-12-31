# Replaylark v1.5.0

**"A play button that takes flight."**

Replaylark is a portable, local-first football tactical video analysis studio for Windows 10/11 (x64). Powered by a **Hybrid C++20 + OpenGL 3.3 Core + Windows WebView2** architecture, Replaylark delivers native zero-copy GPU video playback and 4-pass GLSL telestration beneath a crisp modern studio interface, while remaining engineered from the ground up for 2015-era 8 GB RAM laptops as well as modern workstations.

---

## Core Workspaces & Presenter Mode

1. **Tagging Studio**
   - Customizable JSON coding boards (`Pro_Tactical.json`, `Simple_Youth.json`) with single-key hotkeys, pre/post-roll and toggle recording, team/player qualifiers, auto-moment suggestions, and instant clip review.
   - Multi-column filter/sorter and Sportscode-compatible `.xml` / `.csv` import and export.
2. **Video Editor, Pro NLE & 3D Telestration (v1.5.0)**
   - `Static`, `Hybrid 3D` (pitch-anchored perspective), and `Dynamic 3D` (camera-motion and player-tracked) drawing modes with GLSL 3.30 turf keying so pitch overlays sit naturally beneath players.
   - **Pro NLE Timeline & Effects:** Multi-track sequence editing, `Exportable Speed Ramping`, `Keyframed Tactical Zoom`, keyframed transform/opacity/motion effects, `Stop-Frame` holds, `Transitions` (crossfade / dip-to-black), `Streaming Audio Waveforms + VO Auto-Ducking`, and WASAPI voice-over recording.
   - **Real-Time GLSL 3.30 Shaders & Video Stabilization:** GPU color grading, LUT/shader pipeline, and cleanroom OpenCV optical-flow video stabilization (zero GPL `libvidstab`).
   - **Broadcast Visuals:** `Scene Dimming` (feathered focus spotlighting), `Magnifier Loupe` (zoomed callout lens), `Inline Text` callouts, `Multi-Select` editing, `Lower-Thirds`, `Club Watermark` branding, and reusable Drawing States.
3. **2D Tactical Board**
   - Parametric FIFA (`105x68m`) and Futsal (`40x20m`) pitch blueprints with multi-step animated player tokens, formation presets, ball trajectories, passing lanes, and shaded zones.
   - Insert animated board clips directly onto the video timeline, capture snapshots into the PDF Report storyboard, or export standalone `.mp4` and `.png` diagrams.
4. **Auto PDF Report Studio**
   - Automatically aggregates match statistics, phase charts, annotated storyboard frames, 2D board snapshots, and optional QR metadata into clean A4 PDF reports (`Minimalist Light` and `Dark Brief` templates).
5. **Dual-Screen Presenter Mode (`F11`)**
   - Shared-OpenGL-context borderless/fullscreen clean program output for external monitors or projectors ("Extend Display") without editor chrome, with safe hot-unplug recovery.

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
  - **Tier-0 Reduced Effects:** Systems classified as Tier 0 (or launched with `--force-cpu`) automatically enable `data-reduced-effects="true"` to disable `backdrop-filter: blur` overhead.
  - **Child-HWND Airspace Fallback:** Legacy GPUs (or `--force-child-hwnd`) automatically fall back from DirectComposition to a Child-HWND OpenGL surface with modal/workspace airspace coordination.
  - **V8 Memory Cap:** WebView2 runs with `--js-flags=--max-old-space-size=1024` to stay comfortably within an 8 GB RAM budget.
  - **Evergreen WebView2 Runtime:** Built into Windows 11 and modern Windows 10; on air-gapped Windows 10 LTSC machines, install the official [Microsoft Edge WebView2 Evergreen Standalone Installer](https://developer.microsoft.com/microsoft-edge/webview2/).

---

## Supported Media & Export Formats

- **Video Inputs:** `.mp4`, `.mov`, `.mkv`, `.avi`, `.ts`, `.m2ts`, `.mts`, `.mxf`, `.webm` (H.264, H.265/HEVC, VP9, AV1, ProRes; VFR-safe frame-accurate seeking via `PacketIndex` + optional 720p Auto-Proxy).
- **Tactical Data Interop:** Sportscode `.xml` (import/export), RFC-4180 `.csv` (export).
- **Exports:** `.mp4` / `.mkv` / `.mov` (H.264/H.265 + AAC audio), `.png` (annotated stills & 2D boards), `.pdf` (multi-page A4 tactical reports).

---

## Quickstart (Zero-Install Portable)

1. **Extract** `Replaylark-v1.5.0-Windows-x64-Portable.zip` anywhere (USB drive, desktop, or `Program Files`). No installer or administrator rights required.
2. **Launch** by double-clicking `Replaylark.exe`.
   - If the folder is writable, projects, cache, settings, WebView2 profile (`./data/webview2_cache/`), and logs stay portable inside `./data/` and `./logs/`.
   - If placed in a read-only folder (such as `Program Files`), Replaylark automatically redirects all writable data (SQLite DBs, logs, settings, and `webview2_cache`) to `%LOCALAPPDATA%\Replaylark\`.
3. **Optional AI Tracking Weights:** Place optional `.onnx` models (`yolo11n_football.onnx` and/or `pitch_keypoints_lite.onnx`) inside `./models/` (see `models/README.txt`). Replaylark works fully out-of-the-box without them using 0-VRAM classical tracking.

---

## Localization (13 Languages, English Default)

Replaylark v1.5.0 launches in **English (`en`)** by default on a clean cold start regardless of host OS locale, and ships with complete UI and report localization across 13 LTR languages:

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
