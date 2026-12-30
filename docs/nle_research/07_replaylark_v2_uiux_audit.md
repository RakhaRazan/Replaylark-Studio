# Replaylark v2.0 Full UI/UX Audit (U3 of 4)

> Scope: Read-only audit of all UI files under `ui-web/src/` and all 13 locale files under `assets/locales/` against the clean-room benchmarks in `docs/nle_research/05_uiux_workspace_media_monitor.md` and `06_uiux_timeline_inspector_curves.md` and Replaylark's 7 UX gates. Every defect cites exact `file:line` coordinates and severity (`P0` Blocker / Broken UX, `P1` Major Pro-NLE Gap, `P2` Polish & Consistency).

---

## 1. Executive Defect Scorecard

| Workspace / Area | P0 (Blocker / Broken UX) | P1 (Major Pro-NLE Gap) | P2 (Polish & Consistency) | Total |
| :--- | :---: | :---: | :---: | :---: |
| **Core Shell & Shared (`App`, `Header`, `Start`, `Transport`, `Palette`, `Tour`, `Toast`, `Settings`)** | 3 | 6 | 5 | **14** |
| **Editor & Canvas (`EditorWorkspace`, `CanvasHud`, `EditorInspector`, `MiniToolbar`, `DrawingRail`, `PitchModeHeader`)** | 2 | 5 | 3 | **10** |
| **Timeline & Export (`ProTimeline`, `ExportModal`)** | 5 | 8 | 3 | **16** |
| **Tagging (`TaggingWorkspace`, `CodingBoardPanel`, `TaggedClipsPanel`)** | 1 | 2 | 2 | **5** |
| **Tactics 2D & PDF Report (`TacticsWorkspace`, `BoardSidebar`, `ReportWorkspace`, `ReportA4Preview`)** | 0 | 2 | 3 | **5** |
| **Total** | **11** | **23** | **16** | **50** |

---

## 2. Gate-by-Gate Audit Findings (with `file:line` Citations)

### Gate 1: NLE Editing Usability & Missing Micro-UX (vs. `05` & `06`)
- **[P1] Missing Track Header Controls (`ProTimeline.tsx:965-975`)**: Track headers render only plain text labels (`tr.label`) inside `112 px` column - zero Mute (`M`), Solo (`S`), Lock, Visible/Hide, or Collapse controls, and zero per-track audio gain controls.
- **[P1] Missing Clip Context Menus, Trim Handles, Snap Guides & Fade Handles (`ProTimeline.tsx:266-352, 405-490`)**:
  - No right-click context menu on clips, overlaps, track headers, or ruler.
  - No magnetic snap guide line (`2 px` vertical alignment indicator) or floating timecode pill during clip move/trim.
  - No drag-able audio fade-in/out corner handles on Video/Music/VO tracks.
  - No Razor (`C`), Ripple, Rolling, Slip, or Slide editing tools; no marquee multi-select box; no In/Out (`I`/`O`) export range bar with dimming curtains; no dual-thumb horizontal zoom scrollbar.
- **[P1] Fixed 96-bin Waveform Fetch (`ProTimeline.tsx:125-146`)**: Fetches only `bins: 96` once per strip regardless of timeline zoom, causing blocky waveforms when zoomed in and re-triggering the effect on every `waveforms` state update (`[sequence.strips, waveforms]` dependency loop).
- **[P1] Missing Media Bin / Asset Library (`EditorWorkspace.tsx:480-590`)**: No Media Bank / Asset Library panel with hover-scrubbing thumbnails, resolution/FPS/proxy badges, in-timeline usage indicators, or drag-and-drop onto tracks.
- **[P1] Missing Live Stereo Audio VU Meter & Monitor Zoom/Safe-Area (`TransportBar.tsx:311-450`, `EditorWorkspace.tsx:480-590`)**: No slim vertical Stereo VU meter with peak hold + clip indicator, no `Fit / 50% / 100% / 200%` monitor zoom selector, no Safe-Area / Grid overlay toggle, and no `16:9` aspect/resolution badge.
- **[P1] Missing On-Canvas 2x3 Affine Transform/Crop/Rotate Gizmo (`CanvasHud.tsx:157-390`)**: `CanvasHud.tsx` handles telestration objects only; there is no interactive bounding-box gizmo with 4-corner opposite-pinned scale, 4 rotated edge-midpoint crop handles, top-stalk rotation, or live numeric drag readout pill.
- **[P1] Missing Declarative Effect Stack, Keyframe Curve Editor & Effects Browser (`EditorInspector.tsx:169-400`)**: Inspector only edits telestration styles, scene dimming, turf keying, and branding; no ordered video/audio `EffectStack` cards (bypass/reorder/reset), no `< / Diamond / >` keyframe parameter controls or inline curve graph, and no searchable Effects & Transitions browser.
- **[P1] Missing Unified Background Job Queue Drawer (`App.tsx:118-247`, `ExportModal.tsx:300-355`, `TaggingWorkspace.tsx:76-125`)**: Proxy builds, Auto-Suggest scans, player tracking, 2D board export, PDF export, and video export each have disconnected inline progress bars/toasts; no non-blocking top-bar job pill + queue drawer with Pause/Resume/Cancel.
- **[P1] Export Modal Missing Presets, In/Out Range & Estimated File Size (`ExportModal.tsx:229-297`)**: Offers raw container/resolution/FPS dropdowns with no one-click football presets (e.g., `Coach 720p`, `Match HD 1080p`, `Broadcast 4K`), no `"Export In/Out Range"` toggle, and no estimated output file size readout.

---

### Gate 2: Layout Density, Centering & Viewport Overflow (`1280x720`, `1366x768`, `1920x1080` at `80% - 150%`)
- **[P1] Timeline Toolbar Multi-Row Wrapping (`ProTimeline.tsx:582-950`)**: 6 toolbar groups use `flex-wrap` inside a panel whose default height is `224 px` (minimum `150 px`). At `1280x720` or `125%-150%` UI Scale, wrapping into 2-3 rows crushes the 7-track canvas viewport to `< 60 px` usable height.
- **[P1] Fixed-Width Inspector Squeezes Video Stage at 150% Scale (`EditorInspector.tsx:80`, `DrawingRail.tsx:138`)**: `w-77.5` (`310 px`) + `w-13` (`52 px`) leaves `~491 px` logical width for the center video stage at `1280x720 @ 150%` (`853 px` logical width), causing `PitchModeHeader.tsx:41` (`flex-wrap`) and `TransportBar.tsx:311` (`flex-wrap`) to wrap vertically and eat video height.
- **[P2] Workspace Switcher Silently Drops Long Translations (`StudioHeader.tsx:254-255`)**: `displayLabel = localized && localized.length <= 14 ? localized : ws.shortLabel` prevents overflow by silently reverting longer locales (`de`, `ru`, `id`, `fr`) to English instead of using concise localized short keys.
- **[P2] Clip Labels & Track Headers Lack Hover Tooltips (`ProTimeline.tsx:323-331, 965-975`)**: Narrow strips (`<= 28 px`) hide labels completely with no hover tooltip; truncated track names have no `title` attribute.

---

### Gate 3: Visual Hierarchy, Dark & Light Mode Integrity (`Daylight Paper`)
- **[P0] Illegible Lark Pink (`--rl-accent-highlight`) Text in Light Mode**: `#f8b4cb` on light surfaces (`#ffffff` / `#f7f7f5`) produces **`1.7:1` contrast** (fails WCAG AA `4.5:1` catastrophically!) across 7 files:
  - `StartScreen.tsx:52-56` (hero tier pill)
  - `CommandPalette.tsx:266` (command group prefix)
  - `GuidedTour.tsx:66, 121` (`0/5` badge and `"Show me"` button)
  - `ExportModal.tsx:194` (active feature summary badges)
  - `TaggedClipsPanel.tsx:215, 300` (AI suggested count badge & highlight text)
- **[P0] `System Auto` Theme Passes Wrong `resolvedTheme` to `StudioHeader` (`App.tsx:114-115`)**: `store.settings.theme === "light" ? "light" : "dark"` ignores `settings.theme === "system"` when Windows is in Light Mode, rendering the dark-mode SVG logo on a light `Daylight Paper` header.
- **[P0] Timeline Canvas2D Hardcoded Dark Colors (`ProTimeline.tsx:218-260, 324`)**: Ruler background (`rgba(15, 16, 18, 0.72)`), tick lines (`rgba(255,255,255,0.16)`), tick text (`#a1a7b5`), lane striping (`rgba(255,255,255,0.025)`), and waveform bars (`rgba(255,255,255,0.34)`) are hardcoded dark-only values instead of reading resolved CSS theme variables (`getComputedStyle`).
- **[P1] Muted Text Contrast Below WCAG AA 4.5:1 (`tokens.css:47, 62`)**: `--rl-text-muted: #707786` on `#17191e` (~`3.8:1`) in Dark Mode and `#737a89` on `#ffffff` (`4.25:1`) / `#eeeeea` (`3.6:1`) in Light Mode fail `4.5:1`.
- **[P2] Hardcoded Dark-Only Borders & Tracks**: `MiniToolbar.tsx:82` (`rgba(255,255,255,0.35)` invisible on white swatch in Light Mode), `ExportModal.tsx:314` (`bg-black/30`), `TaggedClipsPanel.tsx:192` (`bg-black/25`), `PitchModeHeader.tsx:92` (`rgba(52, 211, 153, 0.16)`), and non-uniform arbitrary utilities (`TransportBar.tsx:464` `bottom-[14px]`, `ToastStack.tsx:25` `z-[80]`).

---

### Gate 4: 2015 PC Guardrails (`Tier 0` Solid Mode & `child_hwnd_fallback` Airspace)
- **Verified GOOD**: `tokens.css:158-181` properly disables `backdrop-filter: blur` when `[data-reduced-effects="true"]` or `prefers-reduced-transparency: reduce` is active; zero unguarded Tailwind `backdrop-blur-*` classes exist in any `.tsx` file.
- **[P0] `+ Add v` Dropdown Punches Behind Native GL Child-HWND (`ProTimeline.tsx:762`)**: Uses `absolute bottom-8 left-0 z-40` inside the top toolbar of `ProTimeline`, opening **upward directly over the native `gl_hwnd_` rect** without calling `viewport.setVisible(false)`. On 2015 PCs in `child_hwnd_fallback`, the video HWND clips the entire menu, making `Add Title Card`, `Add Lower Third`, `Add Music`, and `Record VO` unusable.
- **[P0] Stop-Frame Quick Preset Popover Punches Behind `gl_hwnd_` (`ProTimeline.tsx:680`)**: Uses `absolute bottom-7 left-0 z-40` inside the top toolbar, opening **upward into `gl_hwnd_`** with no airspace guard.
- **[P0] Speed Ramp, Transition & Keyframe Popovers Overflow Into `gl_hwnd_` (`ProTimeline.tsx:1013, 1066, 1113`)**: Anchored `bottom-12` (`48 px` above bottom). When `heightPx` is resized near its `150 px` minimum, these ~`140 px` popovers extend above the timeline top edge into `gl_hwnd_`.
- **[P0] Inline Text Callout `<input>` Hidden Behind `gl_hwnd_` (`CanvasHud.tsx:208, 410+`)**: In `child_hwnd_fallback`, creating/editing a `text_callout` spawns an HTML `<input>` over the video stage without hiding `gl_hwnd_` or docking an inline input bar above the cutout.
- **[P0] `ExportModal` Unmount Race Restores `gl_hwnd_` Over Other Modals (`ExportModal.tsx:52-56` vs. `App.tsx:23-35`)**: `ExportModal` manages `viewport.setVisible` independently instead of contributing to `App.tsx`'s centralized `anyOverlayOpen` flag; closing `ExportModal` while `SettingsModal` or `CommandPalette` is open forces `visible: true` and punches `gl_hwnd_` over the active modal.
- **[P1] `GuidedTour` & `ToastStack` Fixed Positioning Risk (`GuidedTour.tsx:58`, `ToastStack.tsx:25`)**: `fixed bottom-16 right-4` / `fixed bottom-4 right-4` are not registered with the airspace manager and can intersect `gl_hwnd_` when right-hand sidebars are narrow/collapsed.

---

### Gate 5: 60Hz React Render Performance Hygiene
- **Verified GOOD**: `TransportBar.tsx:96-116` updates timecode, scrubber fill, and thumb via imperative DOM refs (zero React re-renders during playback).
- **[P0] `ProTimeline` Re-Renders Entire 1,165-Line Tree & Repaints Full Canvas at ~12.5 Hz During Stop-Frame Holds (`ProTimeline.tsx:157-177`)**: Inside `subscribeTelemetry("telemetry.playhead", ...)`, `setHoldStatus(...)` updates React state every `80 ms` during any active Stop-Frame hold, re-rendering the entire `ProTimeline` component and triggering the Canvas2D paint `useEffect` on every tick. Must be replaced with an imperative `holdBadgeRef` DOM update (0 React re-renders).
- **[P1] `ProTimeline` Waveform `useEffect` Loop (`ProTimeline.tsx:125-146`)**: Includes `waveforms` in its own dependency array while calling `setWaveforms(...)` inside a loop over strips, causing redundant effect passes on every strip completion.
- **[P2] `TacticsWorkspace` / `ReportWorkspace` / `TaggingWorkspace` Progress State**: Background scan/export progress events (`TaggingWorkspace.tsx:80`, `TacticsWorkspace.tsx:57`, `ReportWorkspace.tsx:46`) call top-level `setState` on every progress packet; throttling or isolating progress to the unified `BackgroundJobsDrawer` avoids full workspace tree re-renders.

---

### Gate 6: Keyboard Ergonomics, Accessibility & Focus Management
- **[P0] `Ctrl+Z` / `Ctrl+Y` Always Undoes Telestration, Never Timeline Edits (`EditorWorkspace.tsx:215-248`)**: Pressing `Ctrl+Z` after splitting a clip or adding a Stop-Frame in `ProTimeline` calls `editor.undo` instead of `timeline.undo`. Undo/redo must be context-aware (or routed through a unified `CommandStack`).
- **[P1] 6 Advertised Shortcuts Are Completely Unwired (`StudioHeader.tsx:148,156,171,215`, `SettingsModal.tsx:99-128`)**: `Ctrl+I` (Import), `Ctrl+O` (Open), `Ctrl+S` (Save), `Ctrl+,` (Settings), `J` / `L` (Jump -/+5s), and `H` (Insert Stop-Frame) are displayed in menus/settings but have zero `keydown` listeners in `App.tsx`, `TransportBar.tsx`, or `ProTimeline.tsx`.
- **[P1] `ExportModal` Missing `Escape` Key Close & Focus Trap (`ExportModal.tsx:159-172`, `CommandPalette.tsx:177`)**: Pressing `Esc` does not close `ExportModal`; neither `ExportModal` nor `CommandPalette` sets `role="dialog"` / `aria-modal="true"` or traps `Tab` focus.
- **[P2] Missing `aria-label` on Icon-Only / Single-Char Buttons**: Close (`x`) and zoom (`-`/`+`) buttons across `StartScreen.tsx:188`, `GuidedTour.tsx:74-86`, `EditorInspector.tsx:152`, `ExportModal.tsx:177`, `ProTimeline.tsx:911-931, 1017, 1070, 1117` lack `aria-label` attributes.
- **Verified GOOD**: `tokens.css:183-195` and `TransportBar.tsx:119-123` properly respect `prefers-reduced-motion: reduce`.

---

### Gate 7: 13-Locale i18n Hygiene
- **Verified GOOD**: All 13 files in `assets/locales/*.json` (`en`, `id`, `es`, `fr`, `de`, `it`, `pt`, `nl`, `ru`, `vi`, `ja`, `ko`, `zh`) contain exact key parity (**1,129 keys, 0 missing keys**).
- **[P1] Widespread Hardcoded English UI Bypassing `useI18n()`**:
  - `StudioHeader.tsx:119, 139-227, 290`: `"Menu"`, entire File/View dropdown (`"Import Match Video..."`, `"Open Project..."`, `"Save Project"`, `"Studio Settings"`, etc.), `"Search"`.
  - `StartScreen.tsx:58-190`: Entire Start Screen hero, dropzone copy, CTA buttons, and `"Recent Projects"` section.
  - `CommandPalette.tsx:39-140, 210, 232`: All 15 command labels, group headers, placeholder, and empty state.
  - `GuidedTour.tsx:4-10, 61, 125`: All 5 tour step labels, `"Quick Tour"`, and `"Show me"`.
  - `ProTimeline.tsx:591, 603, 622, 651, 938, 963, 1020, 1054, 1110, 1140`: `"Undo"`, `"Redo"`, `"Stop-Frame"`, `"Hold:"`, `"Fit"`, `"Tracks"`, `"Speed:"`, `"None"`, `"Crossfade"`, `"Dip to Black"`, `"Zoom:"`.
  - `ExportModal.tsx:214, 244-273`: `"Select output file..."`, `"Source"`, `"1080p (Full HD)"`, `"720p (HD)"`, `"FPS"`.
  - `EditorInspector.tsx:208, 282, 381`: `"Opacity"`, `"Size"`, `"ON"/"OFF"`.
  - `TacticsWorkspace.tsx:70, 141` & `ReportWorkspace.tsx:56, 120, 143`: Hardcoded English loading text and toast strings.
  - `appStore.ts:154-320`: All toast messages (`"Project saved"`, `"Imported ..."`, `"Dual-Screen active"`) are hardcoded English.
- **[P2] Long-Locale Layout Risk (`de`, `ru`, `id`, `fr`)**: Fixed-width `LABEL_COL_W = 112 px` (`ProTimeline.tsx:13`), `14`-char truncation fallback (`StudioHeader.tsx:254`), and `w-64` menus (`StudioHeader.tsx:134`) clip or revert longer translations.
