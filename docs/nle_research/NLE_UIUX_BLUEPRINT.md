# Replaylark v2.0 Pro NLE UI/UX Blueprint (U4 of 4)

> Status: Final Consolidated UI/UX Specification. Synthesizes `docs/nle_research/05_uiux_workspace_media_monitor.md`, `06_uiux_timeline_inspector_curves.md`, and `07_replaylark_v2_uiux_audit.md`, aligned 1-to-1 with execution phases `E1` - `E5` in `docs/NLE_ALGORITHMS_SPEC.md`. All UI patterns are designed for React 19 + Tailwind CSS v4 + Win32/WebView2 + OpenGL 3.30 Core with zero Dear ImGui clutter and strict 2015 PC `child_hwnd_fallback` airspace compliance.

---

## 1. Target Replaylark v2.0 Studio Visual & Interaction Language

### 1.1 Design Principles & Theme Integrity
- **Football-First Clarity**: Keep Replaylark's calm, high-legibility broadcast aesthetic across **Sumi Graphite (Dark)** and **Daylight Paper (Light)** themes with **Indigo (`#5b4ce6`)** primary accent.
- **Accessible Contrast Tokens (`ui-web/src/styles/tokens.css`)**:
  - Never use pastel `--rl-accent-highlight` (`#f8b4cb` Lark Pink) as foreground text on light backgrounds (`1.7:1` contrast). Introduce `--rl-accent-text`: `#f8b4cb` in Dark Mode and `#331d8a` (Indigo Deep, `10.8:1` on `#ffffff`) in Light Mode.
  - Raise `--rl-text-muted` to pass WCAG AA `>= 4.5:1`: `#8b93a5` on `#17191e` (Dark) and `#575f6e` on `#ffffff` / `#eeeeea` (Light).
  - Resolve `System Auto` theme once in `useAppStore()` (`resolvedTheme: "dark" | "light"`) and pass it to `StudioHeader`, `ProTimeline` Canvas2D, and `TacticsPitchCanvas` so Light Mode never leaks dark colors or dark SVG logos.
- **Single-Line Dead-Center Header (`StudioHeader.tsx`)**:
  - Preserve the 3-column grid (`1fr auto 1fr`) at `50 px` height: Left (Logo + Menu + Project Pill), Center (single-line 4-workspace pill switcher with localized short keys so `de`/`ru`/`id`/`fr` never fall back to English), Right (Background Jobs status pill + `Ctrl+K` Search + `F11` Presenter + Settings).
- **Zero Dear ImGui Clutter**: No mutually exclusive tabs hiding the video monitor, no Blueprint node-graph editors, no raw FFmpeg bps/GOP forms at top level, no OS desktop notification spam (`pfd::notify`), and no blocking delete confirmation modals (instant undoable delete + Toast `"Undo"`).

### 1.2 2015 PC Tier-0 & `child_hwnd_fallback` Airspace Contract
1. **Centralized Airspace Lock (`useAppStore`)**:
   - Replace ad-hoc `viewport.setVisible` calls in individual modals (`ExportModal.tsx`) with a single ref-counted `activeAirspaceLocks: Set<string>` in `appStore.ts` (`menu`, `palette`, `settings`, `export`, `jobsDrawer`, `timelinePopover`, `inlineTextModal`).
   - `App.tsx` is the **sole caller** of `viewport.setVisible({ visible: isVideoWorkspace && activeProject && activeAirspaceLocks.size === 0 })`. Closing one overlay can never prematurely unhide `gl_hwnd_` over another open modal.
2. **Spatial Containment Rule**:
   - Fixed outer panels (`StudioHeader`, Left Collapsible Drawer, Right `EditorInspector`, Right-docked Stereo VU Meter, Bottom `ProTimeline`, and `TransportBar` when docked in `child_hwnd_fallback`) sit strictly **outside** the native `gl_hwnd_` cutout rect.
   - Any popover triggered from `ProTimeline` (`+ Add`, Stop-Frame Presets, Speed Ramp, Transition, Keyframe) must either render **strictly inside** the timeline bounds (anchored downward/horizontally with viewport clamping) OR acquire the `timelinePopover` airspace lock while open in `child_hwnd_fallback`.
3. **Tier-0 Solid Mode (`data-reduced-effects="true"`)**:
   - All glass panels use `.rl-glass` (never raw Tailwind `backdrop-blur-*`), automatically degrading to crisp solid surfaces (`--rl-bg-glass-solid` + `--rl-border-strong`, zero blur cost) on Tier-0 GPUs or `prefers-reduced-transparency: reduce`.
4. **On-Canvas Gizmo Dual-Mode Contract**:
   - `direct_composition`: `CanvasHud.tsx` renders crisp SVG handles + floating HTML numeric readout pill.
   - `child_hwnd_fallback`: `V2HostWindow` renders the identical gizmo geometry in a lightweight OpenGL 3.30 Core 2D overlay pass, routes `glChildWndProc` pointer events into `Transform2D`, and mirrors live numeric readouts into `PitchModeHeader` / `EditorInspector` (outside `gl_hwnd_`).

---

## 2. Phase E0: P0 & P1 Immediate Fix Backlog (Quick Wins Before E1-E5)

Execute these targeted, low-risk fixes first to clear all 11 `P0` defects from `07_replaylark_v2_uiux_audit.md`:

| ID | Priority | Target Files | Exact Fix |
| :--- | :---: | :--- | :--- |
| **QW-1** | **P0** | `appStore.ts`, `App.tsx`, `ExportModal.tsx`, `ProTimeline.tsx`, `CanvasHud.tsx` | Centralize `viewport.setVisible` behind `acquireAirspaceLock(id)` / `releaseAirspaceLock(id)`. Clamp `ProTimeline` popovers (`+ Add`, Stop-Frame presets, Speed Ramp, Transition, Keyframe) inside timeline bounds or acquire lock in `child_hwnd_fallback`. Dock inline `text_callout` input in `PitchModeHeader` when `isChildHwnd` is true. |
| **QW-2** | **P0** | `tokens.css`, `StartScreen.tsx`, `CommandPalette.tsx`, `GuidedTour.tsx`, `ExportModal.tsx`, `TaggedClipsPanel.tsx`, `MiniToolbar.tsx` | Add `--rl-accent-text` (`#331d8a` Light / `#f8b4cb` Dark), raise `--rl-text-muted` to `>= 4.5:1`, replace hardcoded `rgba(255,255,255,...)` / `bg-black/...` with semantic tokens, and fix `App.tsx` `resolvedTheme` for `System Auto`. |
| **QW-3** | **P0** | `ProTimeline.tsx` | Read Canvas2D ruler/lane/waveform palette from `getComputedStyle(document.documentElement)` on theme change (fixing Light Mode). Replace `setHoldStatus()` inside `telemetry.playhead` with an imperative `holdBadgeRef` DOM update (**0 React re-renders during Stop-Frame holds**). Remove `waveforms` from its own `useEffect` dependency array. |
| **QW-4** | **P0** | `EditorWorkspace.tsx`, `App.tsx`, `TransportBar.tsx`, `ProTimeline.tsx` | Make `Ctrl+Z` / `Ctrl+Shift+Z` / `Ctrl+Y` context-aware (track last-focused/mutated domain: Timeline vs. Telestration). Wire the 6 missing advertised shortcuts (`Ctrl+I`, `Ctrl+O`, `Ctrl+S`, `Ctrl+,`, `J`/`L`, `H` Stop-Frame). |
| **QW-5** | **P1** | `ExportModal.tsx`, `CommandPalette.tsx`, `StudioHeader.tsx`, `StartScreen.tsx`, `GuidedTour.tsx`, `ProTimeline.tsx`, `EditorInspector.tsx`, `appStore.ts` | Add `Escape` close + `role="dialog"` + `aria-modal="true"` + focus trap to `ExportModal` and `CommandPalette`. Add `aria-label` to all icon-only/`x`/`+`/`-` buttons. Replace remaining hardcoded English strings with `t(...)` keys and add concise localized workspace short labels (`<= 12` chars) across all 13 `assets/locales/*.json` files. |
| **QW-6** | **P1** | `ProTimeline.tsx`, `StudioHeader.tsx` | Keep `ProTimeline` toolbar strictly single-row (move secondary actions into `+ Add` or overflow menu) so `1280x720 @ 125%-150%` never wraps into 2-3 rows. Confirm Stop-Frame custom duration input (`0.5s - 60s`), quick chips (`1s/2s/3s/5s/10s`), right-edge drag handle, and imperative live `HOLD` countdown pill stay visible without clipping. |

---

## 3. Pro NLE UI/UX Architecture Mapped 1-to-1 to Execution Phases (`E1` - `E5`)

### Phase E1 UI: Pro Monitor, Transport & Stereo VU Meter
- **Auto-Hide Frosted Transport (`TransportBar.tsx`)**:
  - Keep existing imperative 60 Hz DOM refs (`timecodeRef`, `scrubberFillRef`, `scrubberThumbRef`) + auto-hide in `direct_composition` / docked below stage in `child_hwnd_fallback`.
  - Add **J-K-L shuttle** with live speed pill (`-2x .. +4x`), **In/Out (`I`/`O`)** set/jump buttons, and audio-scrub probe feedback.
- **Slim Right-Docked Stereo Audio VU Meter (`AudioVuMeter.tsx`)**:
  - `28 px` vertical strip docked immediately right of the video cutout (outside `gl_hwnd_`), driven by an imperative `requestAnimationFrame` / Canvas2D telemetry subscriber (`telemetry.audioLevels`, 0 React re-renders): dual L/R segmented bars (`0` to `-60 dB`), peak-hold tick, and red clip LED (`> -0.3 dBFS`).
- **Compact Monitor Chips (`PitchModeHeader.tsx`)**:
  - Add `Fit / 50% / 100% / 200%` viewport zoom selector, `16:9` aspect/resolution pill, and toggleable **Safe-Area (90%/80%) & Rule-of-Thirds** grid (rendered in GLSL/CanvasHud).

### Phase E2 UI: Pro Timeline UX & Collapsible Media Bin
- **Track Headers (`ProTimeline.tsx`)**:
  - Expand left track column to `148 px` (collapsible to `96 px` on narrow screens) with per-track **Lock**, **Mute (`M`)**, **Solo (`S`)**, **Hide/Show** (video/overlay tracks), **Collapse/Expand**, and compact track-gain popover. Attempting to edit a locked track triggers a non-blocking Toast (`"Track is locked"`) + brief lock-icon pulse.
- **Edit Modes & Micro-UX (`ProTimeline.tsx`)**:
  - Compact tool toggle in timeline bar: **Select (`V`)**, **Razor (`C`)**, plus modifier-driven **Ripple (`Shift`)**, **Rolling**, **Slip (`Alt`)**, and **Slide** with crisp directional CSS cursors.
  - **Magnetic Snap Guides**: `2 px` full-height vertical accent line on snap (`20 px` attract / `4 px` break-free) + floating timecode pill during drag/trim/drop.
  - **Overlap / Auto-Crossfade Pill**: Clean bowtie/pill badge on 2-clip overlaps; single-click opens an inline transition popover (type, duration, equal-power curve) strictly inside timeline bounds.
  - **Audio Fade Handles & Waveforms**: Drag-able top-left/top-right fade-in/out corner handles on Track 0/5/6 strips; 4-level hierarchical LOD waveform rendering (`timeline.getWaveformLod`) crisp at every zoom level.
  - **In/Out Range (`I`/`O`) & Dual-Thumb Zoom Scrollbar**: Ruler In/Out bar with draggable end handles and `50%` dimming curtains outside `[mark_in, mark_out]`; horizontal scrollbar with draggable left/right zoom caps + cursor-anchored `Ctrl+Wheel` zoom.
  - **Context Menus & Marquee Multi-Select**: Dedicated right-click menus for Clip, Overlap, Track Header, and Ruler; rubber-band marquee box selection across unlocked tracks.
- **Collapsible Left Drawer - Mode 1 & 2 (`EditorLeftDrawer.tsx`)**:
  - In `EditorWorkspace`, evolve the left `52 px` `DrawingRail` into a **3-tab icon rail + collapsible `240 px` drawer** switching cleanly between:
    1. **Drawing Tools** (compact `52 px` rail, drawer closed -> maximum video area on `1280x720`!).
    2. **Media Bin** (card/list toggle, zero-click hover-scrubbing thumbnails, Duration/FPS/**Proxy Ready**/**"In Timeline"** badges, Search/Filter/Sort, Missing-Media 1-click Relocate, drag-and-drop onto `ProTimeline` with drop-line + timecode pill).
    3. **FX & Transitions** (added in E4).

### Phase E3 UI: Adaptive Inspector, Flat `EffectStack` & Keyframe Curve Drawer
- **Declarative `EffectStack` Cards (`EditorInspector.tsx`)**:
  - When a timeline clip is selected, render its ordered `EffectStack` cards auto-generated from `effects.listRegistry`: Effect Name, **Bypass Eye**, **Up/Down / Drag reorder**, **Reset All**, and instant undoable **Delete**.
- **Per-Parameter Keyframe Controls & Inline Curve Drawer (`KeyframeCurveDrawer.tsx`)**:
  - Every animatable parameter row displays: Label, **Numeric Drag-Scrub input** (`DragNumber`), Slider, **Reset-to-default**, and **`<` Prev / Diamond Add-Toggle / `>` Next Keyframe** micro-cluster.
  - Clicking the curve icon reveals a compact single-row **inline keyframe scrubber** (click dot to jump playhead, `Alt+click` to delete) with an expandable **Bezier / Monotonic Hermite Curve Graph** (`Linear`, `Hold`, `Ease In/Out`, interactive cubic Bezier tangent handles).
- **Audio Mastering Inspector**: Per-clip gain slider (`-24 dB .. +12 dB`), fade-in/out ms inputs, and master VO Auto-Ducking visual meter.

### Phase E4 UI: On-Canvas Transform/Crop Gizmo & FX/Transitions Browser
- **Interactive Transform / Crop / Rotate Gizmo (`TransformGizmo.tsx` + GL 3.30 Fallback)**:
  - 4 corner scale handles (opposite-corner re-pinning), 4 rotated edge-midpoint crop bars, top-stalk rotation handle with tether line (`Shift` snaps to `15 deg`), rotated directional cursors, and a **live floating numeric readout pill** (`Pos / Scale / Rot / Crop`).
  - Syncs live with 3D Pitch Homography & Turf Keying; renders via SVG in `direct_composition` and via GL 3.30 2D overlay pass in `child_hwnd_fallback`.
- **Collapsible Left Drawer - Mode 3 (`FX & Transitions`)**:
  - Searchable browser with category pills (`Color`, `Sharpen/Blur`, `Stabilize`, `Transitions`, `Audio`), 2-column compact cards, **1-click Apply to Selected Clip/Overlap**, and direct drag-and-drop onto `ProTimeline.tsx`.
  - Exposes single-pass Uber Color Grade, 9-tap CAS Sharpen, 2-pass Separable Gaussian Blur, and 5 broadcast transitions (`Dissolve`, `Dip to Black`, `Wipe`, `Slide`, `Push`).

### Phase E5 UI: Unified Background Jobs Drawer & Preset-First Export Modal
- **Unified Background Jobs Pill & Drawer (`BackgroundJobsDrawer.tsx`)**:
  - Top-right status pill in `StudioHeader` showing active job count + circular progress ring (0 React re-renders on main editor via isolated `telemetry.jobs` subscription).
  - Clicking expands a clean slide-over drawer (acquiring `jobsDrawer` airspace lock in `child_hwnd_fallback`) listing all prioritized jobs (**Proxy**, **Waveforms**, **Auto-Suggest**, **2-Pass Sideline Stabilization**, **Export**) with live `%`, `x` speed, ETA, and **Pause / Resume / Cancel / Dismiss** controls.
- **2-Pass Sideline Stabilization Card (`EditorInspector.tsx`)**:
  - 1-click **"Analyze Sideline Motion"** button (queues Pass 1 in `BackgroundJobsDrawer`), followed by instant `< 5 ms` live sliders: **Mode** (`Football Pan` / `Gaussian Smooth` / `Tripod Lock`), **Smoothing**, **Max Auto-Zoom Cap (`100% - 125%`)**, **Zoom Speed**, and **Bypass** toggle (0-VRAM live preview).
- **Preset-First Export Modal (`ExportModal.tsx`)**:
  - Top-level one-click presets (`WhatsApp / Coach 720p`, `Match HD 1080p`, `Broadcast 4K`, `Custom`), **"Export In/Out Range"** toggle, live **Estimated Output File Size** (`MB`), and collapsible `"Advanced Codec Settings"` drawer. Clicking `"Start Render"` enqueues into `BackgroundJobsDrawer` and allows closing the modal non-blockingly so editing can continue.

---

## 4. Mandatory UI/UX Verification Matrix

Every phase (`E0` through `E5`) must pass ALL applicable rows before merge:

| Check Category | Exact Verification Gate | Pass Criteria |
| :--- | :--- | :--- |
| **Theme & Contrast** | Visual sweep in `Sumi Graphite (Dark)`, `Daylight Paper (Light)`, and `System Auto` | Zero dark-hardcoded Canvas2D/border leaks; WCAG AA `>= 4.5:1` on all text/badges (zero pastel `#f8b4cb` text on light surfaces); correct light/dark logo in `System Auto`. |
| **Responsive Density** | Test at `1280x720`, `1366x768`, and `1920x1080` across `80%`, `100%`, `125%`, `150%` UI Scale | Single-line dead-center `StudioHeader`; single-row `ProTimeline` toolbar; zero clipped buttons/inputs; video stage retains `>= 45%` vertical height at `1280x720 @ 125%`. |
| **2015 PC Guardrails** | Launch `Replaylark.exe --force-child-hwnd --force-cpu` | Zero native `gl_hwnd_` punch-through over any modal, menu, `+ Add` dropdown, timeline popover, or gizmo; zero `backdrop-filter: blur` active when `data-reduced-effects="true"`. |
| **60 Hz Render Hygiene** | React DevTools Profiler during 10s playback + Stop-Frame hold + VU meter active | `0` React commits/sec on `TransportBar`, `ProTimeline`, `AudioVuMeter`, and `EditorWorkspace` during steady playback and Stop-Frame holds. |
| **Keyboard & A11y** | Keyboard-only walkthrough + focus inspection | All advertised shortcuts (`Space`, `J/K/L`, `I/O`, `V/C/S/H`, `Ctrl+Z/Y/S/I/O/K/,`, `Esc`) work reliably; zero `Ctrl+Z` domain mismatch; `role="dialog"` + `aria-modal` + `aria-label` on all modals/icon buttons. |
| **13-Locale i18n** | Automated key parity script + visual spot-check in `en`, `de`, `ru`, `id`, `ja` | `100%` key parity across all 13 `assets/locales/*.json` files; zero hardcoded English UI strings in `.tsx`; zero header tab overflow or silent English fallback. |
| **Build & Lint Gates** | `cd ui-web && npm run lint && npm run build` | `0` ESLint errors/warnings, `0` TypeScript errors, `0` Tailwind CSS v4 canonical utility warnings. |
