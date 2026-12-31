# Replaylark v1.5.0 Release Notes

**"A play button that takes flight."**

Replaylark v1.5.0 delivers the complete **Hybrid Studio + Pro NLE** release for Windows 10/11 (x64) in a zero-install portable package, combining native C++20 / OpenGL 3.3 Core video rendering with a modern React + Tailwind v4 WebView2 studio UI and strict 2015-era 8 GB RAM hardware guardrails.

---

## Highlights

### 1. Hybrid Studio Architecture
- **Zero-Copy OpenGL 3.3 Core + WebView2 Composition:** Native GPU video playback and 4-pass GLSL telestration composited directly beneath the studio interface via DirectComposition, with automatic `child_hwnd_fallback` airspace coordination on legacy GPUs (`--force-child-hwnd`).
- **Portable & Read-Only Safe:** Runs out of any extracted directory (`./data/`, `./logs/`) and automatically falls back to `%LOCALAPPDATA%\Replaylark\` when placed in read-only locations such as `Program Files`.
- **13-Language Localization (English Default):** Launches in English (`en`) on a clean cold start regardless of host OS locale, with full UI and independent PDF report language support across 13 LTR languages (`en`, `id`, `es`, `fr`, `de`, `it`, `pt`, `nl`, `ru`, `vi`, `ja`, `ko`, `zh`).

### 2. Pro NLE Timeline, Effects, Shaders & Stabilization
- **Playback Engine (E1):** Frame-accurate VFR-safe seeking via `PacketIndex`, optional 720p Auto-Proxy generation, hardware decode (`D3D11VA`/`DXVA2`) with automatic CPU software fallback, and synchronized audio playback via `miniaudio`.
- **Multi-Track Pro Timeline (E2):** Multi-track video/audio sequence editing, ripple/split/trim operations, exportable speed ramping, stop-frame holds, transitions (crossfade and dip-to-black), streaming audio waveforms, WASAPI voice-over recording, and VO auto-ducking.
- **Keyframed Effects & Broadcast Visuals (E3):** Keyframed tactical zoom, transform/opacity animation curves, scene dimming (feathered spotlight), magnifier loupe, inline text callouts, multi-select editing, lower-thirds, club watermarks, and reusable drawing states.
- **Real-Time GLSL 3.30 Shaders (E4):** Hardware-accelerated GLSL 3.30 color grading, LUT/shader pipeline, and turf chroma-keying so 3D pitch telestration renders cleanly beneath players.
- **Cleanroom Optical-Flow Video Stabilization (E5):** Apache-2.0 OpenCV optical-flow motion estimation and trajectory smoothing with adaptive border cropping and zero GPL dependencies.

### 3. Complete Tactical Analysis Suite
- **Tagging Studio:** Customizable JSON coding boards (`Pro_Tactical.json`, `Simple_Youth.json`), single-key hotkeys, pre/post-roll and toggle recording, team/player qualifiers, auto-moment suggestions, and Sportscode `.xml` / `.csv` import and export.
- **2D Tactical Board:** Parametric FIFA (`105x68m`) and Futsal (`40x20m`) pitch blueprints with multi-step animated player tokens, formations, ball paths, passing lanes, shaded zones, timeline clip insertion, and `.mp4`/`.png` export.
- **Auto PDF Report Studio:** Multi-page A4 tactical reports (`Minimalist Light` and `Dark Brief`) with match stats, phase charts, annotated storyboards, 2D board snapshots, QR metadata, and independent report language selection.
- **Dual-Screen Presenter Mode (`F11`):** Shared-OpenGL-context borderless/fullscreen clean feed for external monitors or projectors with hot-unplug recovery.

### 4. O1 / O2 Performance Optimizations & 2015 PC Guardrails
- **O1 Hot-Path & Render Pipeline Optimization:** Minimized per-frame allocations, bounded ring-buffer frame caching, fast-path GPU texture uploads, and automated `--self-test-perf-budget` verification to keep frame times and RAM within strict budgets.
- **O2 Memory, Bridge & Tier-0 Efficiency:** Automatic 3-tier hardware adaptation (`Tier 0/1/2`), Tier-0 reduced visual effects (`data-reduced-effects="true"`), WebView2 V8 memory cap (`--max-old-space-size=1024`), and 0-VRAM classical OpenCV tracking when no optional `.onnx` model weights or DirectML GPU are present.

---

## Cleanroom License Compliance
- **Core Application:** MIT License.
- **Computer Vision & Stabilization:** OpenCV (Apache-2.0).
- **Media Pipeline:** Dynamically linked LGPL-2.1+ FFmpeg shared DLLs in `./runtime/` (with `libopenh264` and `dav1d`).
- **Strictly Excluded:** Zero GPL components (`libvidstab`, `libx264`, `libx265`) and zero LGPL-3.0 (`MediaCore`) components.
- **Zero Bundled Weights or User Data:** No `.onnx`/`.pt` weights, `.db` databases, `.pdb` symbols, `.log` files, or sample media are bundled in the release archive.

---

## Portable Package
- Archive: `Replaylark-v1.5.0-Windows-x64-Portable.zip`
- Checksum: `Replaylark-v1.5.0-Windows-x64-Portable.zip.sha256` (and `SHA256SUMS.txt`)
- Requirements: Windows 10/11 (x64), OpenGL 3.3 Core, 8 GB RAM minimum, Microsoft Edge WebView2 Evergreen Runtime.
