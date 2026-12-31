# Clean-Room UI/UX Research U1: Workspace Layout, Media Bank, Preview Monitor, Export & Feedback

> Scope: Read-only clean-room UI/UX analysis of MediaEditor Community (MEC v0.9.9) extracted directly from `MediaEditor.cpp` (and shortcut bindings in `MediaTimeline.cpp` + task cards in `BgtaskVidstab.cpp`). No MEC source code or Dear ImGui widgets are copied. Every workflow is classified into **Adopt (Clean-Room for React/Tailwind v4)** vs. **Reject / Simplify** for Replaylark's football-tactics NLE and 2015 PC `child_hwnd_fallback` airspace rules.

---

## 1. Workspace Architecture & Panel Docking (`MediaEditor_Frame`)

### 1.1 Observed MEC v0.9.9 Implementation
- **Fixed 3-region splitter shell (no free docking)**: Explicitly passes `ImGuiWindowFlags_NoDocking` on the root window. Layout is driven by two persistent ratios (`TopViewHeight`/`BottomViewHeight` and `ControlPanelWidth`/`MainViewWidth`):
  1. **Top Title Bar (`32 px`)**: App icon, `Project: <name>*` dirty indicator, and optional right-aligned performance telemetry (`ms/frame`, `FPS`, Vulkan VRAM usage, texture/vertex counts).
  2. **Top Workspace**:
     - **Far-left vertical tool rail (`32 px`)**: `About`, `Open`, `New`, `Save`, `Save As`, `Configure`, `Quit`.
     - **Left Control Panel** (`4` tabs): `0: Media Bank` (with sub-tabs `Media Bank` vs. embedded `Media Finder` file browser + collapsible bottom 1/3 inline source player), `1: Filter Bank`, `2: Transition Bank`, `3: Media Output`. Below the left panel sits a collapsible/detachable `256 px` **Video Scope** drawer (Histogram, Waveform, CIE, Vectorscope; spreads 2-up when wide).
     - **Right Main Stage** (`4` mutually exclusive tabs): `MAIN_PAGE_PREVIEW` (Program Monitor + Stereo VU Meter), `MAIN_PAGE_MIXING` (Audio Mixer), `MAIN_PAGE_BGTASK` (Background Tasks), `MAIN_PAGE_CLIP_EDITOR` (Clip Inspector/Blueprint Editor, adding a `64x36` thumbnail strip of open clip tabs at the bottom).
  3. **Bottom Timeline Panel**: Resizable vertical splitter with an `ExpandButton` collapse toggle (collapses to `60 px` strip).
- **Multi-monitor output (`MonitorButton`)**: Monitor `#1..#9` dropdown sends clean fullscreen Program preview to a secondary display (automatically disabling any monitor already occupied by detached Scopes).

### 1.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for React/Tailwind v4) | Reject / Simplify |
| :--- | :--- |
| - **Fixed, predictable 3-zone NLE shell** (Left Library/Tools, Center Native GL Preview, Right Context Inspector, Bottom Resizable Timeline) - naturally protects `child_hwnd_fallback` airspace without arbitrary floating dock windows colliding with the native `HWND`.<br>- **Collapsible Timeline & Scopes** with persistent splitter ratios.<br>- **Dirty-project indicator (`*`)** in top bar + clean secondary **Presenter Monitor** picker (building on Replaylark's `F11` Presenter window). | - **Mutually exclusive Main Stage tabs** that hide the Preview Monitor whenever you open Audio Mixer or Background Tasks.<br>- **Per-clip bottom thumbnail sub-tabs (`mEditingItems`)** that spawn separate editing contexts instead of live selection-driven inspection.<br>- **Far-left 32 px file-menu icon rail** (use Replaylark's clean top header menu/actions instead). |

---

## 2. Media Bank / Asset Library UX (`ShowMediaBankWindow`, `InsertMediaIcon`, `ShowMediaPlayWindow`)

### 2.1 Observed MEC v0.9.9 Implementation
- **Import flow**:
  - First grid tile is always a dedicated `+` add-media card (`InsertMediaAddIcon`).
  - OS drag-and-drop (`MediaEditor_DropFromSystem` -> `"FILES"` payload) imports directly onto the Media Bank grid.
  - Secondary vertical tab `"Media Finder"` embeds `ImGuiFileDialog` directly inside the left panel for browsing disk folders and auditioning files before adding them via a plug icon.
- **Asset cards & hover-scrubbing (`InsertMediaIcon`)**:
  - Square `96x96 px` cards in a responsive grid (`cols = floor(width / 120)`). **No compact list/table view toggle** for Media Bank (only Filter/Transition banks toggle icon vs. tree view).
  - **Zero-click hover-scrubbing**: Moving the cursor horizontally across a video card computes `percent = clamp((mouseX - cardX) / cardW, 0, 1)` and displays `mMediaThumbnail[floor(size * percent)]`.
  - **Inline Source Audition**: Double-clicking a card opens `ShowMediaPlayWindow` in the bottom 1/3 of the left panel (play/pause, scrub slider, timecode/duration, full-screen toggle, in-timeline status badge).
- **Badges & tooltips**:
  - Top-left: media type icon + duration (`MM:SS.cc`).
  - Bottom bar: resolution badge (`GetVideoIcon`), `HDR` badge, bit depth (`8bit`/`10bit`), stereo/mono audio icon; hovering reveals a dense technical tooltip (dimensions, bitrate, FPS, codec, pixel format, sample rate, channels).
  - **No proxy status badge** (MEC lacks a proxy workflow).
  - Top-right status/action icon: bolt icon (`"Media in Timeline"`, blocks deletion) vs. trash icon (deletable when unused).
  - **Missing media state**: Red crossed-out card labeled `*Media Missing*` with an inline Relocate (`ICON_ZOOM`) button that opens a filtered file dialog (`ReloadMedia`).
- **Search / Sort / Filter**: `40 px` top toolbar with text search (`ImGuiTextFilter`), Sort combo (`ID`, `Type`, `Name`), and Type Filter combo (`All`, `Video`, `Audio`, `Image`).
- **Timeline drag-and-drop**: `SetDragDropPayload("Media_drag_drop", ...)` with an aspect-correct thumbnail drag ghost.

### 2.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for React/Tailwind v4) | Reject / Simplify |
| :--- | :--- |
| - **Zero-click thumbnail hover-scrubbing** on video asset cards (using Replaylark's `ThumbnailStripGen` sprite sheet) + live aspect-ratio drag ghost onto `ProTimeline.tsx`.<br>- **Compact metadata badges** (Duration, Resolution/FPS, **Proxy Ready/Building** pill, **"In Timeline"** usage dot that guards accidental deletion).<br>- **Card Grid / Compact List toggle** + Search / Type Filter / Sort bar.<br>- **Inline Missing-Media card with 1-click Relocate** button. | - **Embedded OS file browser (`Media Finder` tab)** - redundant with native Win32 Open dialog + drag-and-drop, adds visual clutter.<br>- **3-layer faux drop-shadow borders & tiny stacked icon buttons** inside `96x96 px` tiles.<br>- **Auto-hiding Scopes whenever inline player opens** (hidden side-effect coupling). |

---

## 3. Preview Monitor UX (`ShowMediaPreviewWindow`, `ShowVideoWindow`, `MonitorButton`)

### 3.1 Observed MEC v0.9.9 Implementation
- **Transport bar** (`48 px`, shrinks to `32 px` below `600 px` width):
  - Centered 7-button cluster: `To Start`, `Step Prev`, `Reverse`, `Stop`, `Play`, `Step Next`, `To End`.
  - Left side: `MonitorButton` + large digital timecode (`ShowDigitalTime`, yellow while playing, muted gray when paused).
  - Right side: `Loop` toggle + `Magnifying` toggle.
- **Missing pro monitor ergonomics in MEC**:
  - **No J-K-L shuttle** or speed badge (`0.5x`, `1x`, `2x`) on the main Preview Monitor (`Space`/`Left`/`Right`/`Esc` only exist inside the fullscreen `MediaPlay FullScreen` popup!).
  - **No `25%..200%` / `Fit` zoom dropdown**: Always auto-letterboxes (`ShowVideoWindow`); zooming is only a hover-loupe tooltip (`2x..8x` via mouse wheel when `Magnifying` is toggled).
  - **No Safe-Area (Title/Action 90%/80%) or Rule-of-Thirds grid overlays**, and **no aspect-ratio badge** (only draws a semi-transparent `"Preview"` text watermark and red `"Out of range"` text when clip-editor playhead exits clip bounds).
  - **No monitor-bar In/Out (`I`/`O`) controls**: `mark_in`/`mark_out` live only on the timeline ruler and as an `"Encoding in mark range"` checkbox in Export.
- **Live Stereo Audio VU Meter**:
  - Right-docked `70 px` vertical strip inside the Preview Monitor (`0 dB` to `-96 dB`, ticks every `5 dB`, numeric labels every `10 dB`).
  - Dual `12 px` segmented L/R bars (`ImGui::UvMeter`) with peak-hold stack (`left_stack`/`right_stack`, decay `0.2`) and color-coded green/yellow/red clip segments.

### 3.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for React/Tailwind v4) | Reject / Simplify |
| :--- | :--- |
| - **Right-docked slim Stereo Audio VU Meter (`28-36 px`)** adjacent to the Preview Monitor (not overlapping native GL `HWND`!) with `0 to -60 dB` scale, peak-hold line, and red clip indicator.<br>- **Centered transport bar** with **J-K-L shuttle + speed pill (`0.25x..4x`)**, Frame Step (`-1`/`+1`), Loop, In/Out (`I`/`O`) jump/set buttons, and high-contrast tabular monospace timecode.<br>- **Compact Monitor Header/Footer chips**: `Fit / 50% / 100% / 200%` zoom selector, `16:9` aspect/resolution badge, and toggleable **Safe-Area / Grid** overlay (rendered natively in GLSL or CanvasHud so it stays `child_hwnd_fallback`-safe). | - **Hover-tooltip Magnifying Loupe** (conflicts with Replaylark's dedicated tactical Magnifier telestration tool and `child_hwnd_fallback` airspace).<br>- **Semi-transparent `"Preview"` text watermark** baked on top of the video frame.<br>- **Separate `Stop` button instead of unified `Play/Pause` (`Space`) toggle**. |

---

## 4. Export Dialog & Background Task Drawer UX (`ShowMediaOutputWindow`, `ShowBgtaskTab`, `BgtaskVidstab.cpp`)

### 4.1 Observed MEC v0.9.9 Implementation
- **Export configuration (`ShowMediaOutputWindow`)**:
  - Lives permanently as Tab 4 (`Media Output`) in the Left Control Panel; clicking the large green `"Make Video"` button checks overwrite (`MsgBox`) and opens a **blocking** `"Make Media"` modal.
  - Exposes raw FFmpeg internals directly to users: File Name, Path (turns red if non-existent), Container Format, separate Video/Audio checkboxes, Codec Family -> Raw FFmpeg Encoder Name (`libx264`, `libx265`, etc.) -> Profile / Preset / Tune / Compression -> `"as Timeline"` toggle -> Resolution / PAR / FPS / Color Space / Color Transfer / Raw integer Bitrate (bps) / CBR-VBR / GOP Size / B-Frames.
  - **No delivery presets** (e.g., Coach Review 720p, Match HD 1080p, Broadcast 4K) and **no estimated output file size**.
- **Encoding modal (`Make Media`)**:
  - Displays a `640x360` live encoding preview frame, spinner, progress bar (`%1.1f%%`), live encoding speed (`2.45x`), and dynamic remaining-time estimate (`Estimated: MM:SS`).
  - Supports `"Stop encoding"` (no pause) and `"Encoding in mark range"` checkbox (shown only when `mark_in != -1 && mark_out != -1`).
  - Blocks the entire editor while encoding (`BeginPopupModal` disables `"Ok"` until finished or stopped).
- **Background Task Tab (`ShowBgtaskTab` + `BgtaskVidstab::DrawContent`)**:
  - Occupies a full Main Stage tab (`MAIN_PAGE_BGTASK`), forcing the user to navigate away from the Preview Monitor to view task progress.
  - Lists bordered task cards with title, colored state label (`Waiting`/`Processing`/`Done`/`FAILED`/`Cancelled`), percentage (`%.02f%%`), and 3 icon buttons: `Import to Media Bank`, `Pause/Resume`, and `Delete` (with confirmation modal; disabled if output is already imported).

### 4.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for React/Tailwind v4) | Reject / Simplify |
| :--- | :--- |
| - **Preset-first Export Modal** (e.g., `WhatsApp / Coach 720p`, `Match HD 1080p`, `Broadcast 4K`, `Custom`) with `"Export In/Out Range"` toggle, **estimated file size** (`bitrate * duration / 8`), and collapsible `"Advanced Codec Settings"` drawer.<br>- **Non-blocking Background Job Queue Drawer** (top-bar status pill with live progress ring + slide-over drawer or status popover that pauses `gl_hwnd_` cleanly only when open in `child_hwnd_fallback` mode) unifying Export, Proxy, Waveforms, Auto-Suggest, and Stabilization with Pause/Resume/Cancel and live `x` speed + ETA. | - **Blocking modal during export** that locks out the editor and wastes a `640x360` live preview frame.<br>- **Raw FFmpeg jargon** (raw bps integer inputs, GOP size, B-frames, PAR numerator/denominator, `x264_tune`) exposed at top level.<br>- **Dedicated Main Stage tab for Background Tasks** that hides the video preview.<br>- **Manual "Import task output into Media Bank"** button (Replaylark stabilization is non-destructive metadata, not a separate file). |

---

## 5. Global Shortcuts, Undo/Redo History & Error/Toast Feedback

### 5.1 Observed MEC v0.9.9 Implementation
- **Global shortcuts**: Very sparse across the entire app:
  - Timeline: `Ctrl+Z` (Undo), `Ctrl+Shift+Z` (Redo), hold `LeftAlt` (Cut mode), `LeftShift` (append select / overlap swap), `LeftCtrl` (single-clip drag override).
  - Fullscreen Media Player modal only: `Space` (Play/Pause), `Left`/`Right` (Step), `Esc` (Exit).
  - **Missing standard NLE shortcuts**: No `Space` play/pause in main timeline, no `J-K-L`, no `I`/`O`, no `C`/`V` tool switch, no `Ctrl+S` save, no `Delete`/`Backspace` ripple delete.
- **Undo/Redo UX**: Keyboard-only with no visible undo/redo toolbar buttons, no history popover, and no action-description tooltip (`"Undo Trim Clip"`).
- **Error / Toast Feedback**: Fragmented across 4 mechanisms:
  - OS desktop notification (`pfd::notify("Import File Succeed", ...)`).
  - Blocking native OS dialog (`pfd::message("Reload Failed", ...)`).
  - Blocking ImGui modals (`"Failed loading media"`, `"Overwrite Exist File?"`, `"Save Project File"`).
  - Inline red text inside Export modal (`g_encoderConfigErrorMessage`, `mEncodeProcErrMsg`).
  - **Silent failures**: Attempting to drag, trim, or cut a clip on a **locked track** silently does nothing with zero visual feedback.

### 5.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for React/Tailwind v4) | Reject / Simplify |
| :--- | :--- |
| - **Complete standard NLE shortcut map** (guarded when text inputs are focused): `Space` (Play/Pause), `J/K/L` (Shuttle), `Left/Right` (Frame step), `I/O` (In/Out), `V` (Select), `C` (Razor), `S` (Split at playhead), `Delete` / `Shift+Delete` (Delete / Ripple Delete), `Ctrl+Z` / `Ctrl+Shift+Z` (Undo/Redo), `Ctrl+S` (Save).<br>- **Unified non-blocking Toast System** (bottom-right/top-right stack, auto-dismissing info/success, persistent actionable error toasts for corrupt media, export failure, and **"Track is locked"** feedback + brief lock-icon pulse).<br>- **Undo/Redo buttons with action-label tooltips** (`"Undo Move Clip"`). | - **OS desktop notifications (`pfd::notify`)** for routine file imports (noisy, breaks full-screen immersion).<br>- **Blocking native OS message boxes (`pfd::message`)** for media reload errors.<br>- **Silent no-ops** on locked tracks or invalid edits.<br>- **Blueprint node-graph delete confirmations (`Delete Node?`)** - eliminated by Replaylark's flat `EffectStack`. |
