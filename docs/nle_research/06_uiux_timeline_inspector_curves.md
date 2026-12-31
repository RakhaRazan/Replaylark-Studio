# Clean-Room UI/UX Research U2: Timeline Micro-UX, Inspector, Keyframe Curves, Transform Gizmo & Effect Browsers

> Scope: Read-only clean-room UI/UX analysis of MediaEditor Community (MEC v0.9.9) extracted directly from `MediaTimeline.cpp`, `MediaEditor.cpp` (`DrawClipEventWindow`, Filter/Transition Banks), `imgui/addon/ImNewCurve/ImNewCurve.cpp`, and `VideoTransformFilterUiCtrl.cpp`. No MEC source code is copied. Every finding is classified into **Adopt (Clean-Room for Replaylark)** vs. **Reject / Simplify**, with explicit airspace verification for both `direct_composition` and 2015 PC `child_hwnd_fallback` modes.

---

## 1. Timeline Visual Anatomy, Track Headers, Overlaps & Context Menus (`MediaTimeline.cpp`)

### 1.1 Observed MEC v0.9.9 Implementation
- **Track Header Controls (`MediaTrack::DrawTrackControlBar`)**:
  - Contains: Lock (`ICON_LOCKED`/`ICON_UNLOCK`), Mute (`ICON_SPEAKER`/`ICON_SPEAKER_MUTE` for audio) or Hide/Visible (`ICON_VIEW`/`ICON_VIEW_DISABLE` for video/text), Zip/Unzip collapse toggle (`ICON_TRACK_ZIP`/`ICON_TRACK_UNZIP`, plus double-clicking the track legend toggles expand), rolling track name (`AddTextRolling`), and a large translucent media-type background glyph.
  - **Missing in MEC**: Solo (`S`), track volume fader/gain knob, and drag-resizable per-track height.
- **Clip Visual Anatomy (`DrawTrack`)**:
  - Top clip header bar colored by `ClipGroup` (`GetGroupColor(mGroupID)`) or default muted green, with inverted-color filter-event range bars painted directly inside the title bar.
  - Expanded body renders filmstrip thumbnails (`VideoClip::DrawContent`) or min/max waveform (`AudioClip::DrawContent`).
  - Selection uses a `2 px` red outline; hover uses a `2 px` white outline.
  - **Missing in MEC**: Speed-ramp badge, compact FX pill, audio fade-in/out corner drag handles, and distinct trim-edge hover cursors.
- **Magnetic Snap Guides & Drag-Drop Feedback (`DrawTimeLine`)**:
  - Draws a full-height `2 px` vertical alignment line at `mConnectedPoints` - bright green (`RGBA(128, 255, 128, 255)`) when snapped (`mClipConnected == true`), muted gray when approaching.
  - During Media Bank drag-and-drop over tracks, draws a `2 px` bright yellow drop cursor line plus a floating timecode pill (`MM:SS.cc`) at `mouseTime`.
- **Overlap / Transition Pill (`DrawTrack`)**:
  - Renders a translucent dark-red bar with a black diagonal `X` across the overlap header and a `1 px` yellow border around the expanded overlap span. Brightens on hover, displays a centered Blueprint status glyph (`ICON_BP_VALID` / `ICON_BP_EDITING`), and opens the separate Transition Editor tab on **double-click** (no inline popover and no right-click menu).
- **In/Out Range (`mark_in`/`mark_out`) & Dual-Thumb Zoom Scrollbar**:
  - Ruler right-click (`##timeline-header-context-menu`): `Add mark in`, `Add mark out`, `Delete mark point`.
  - Active In/Out range draws an `8 px` top bar with draggable `4 px` circular end handles, a draggable middle span, and `50%` black dimming curtains over the excluded left/right timeline regions.
  - Horizontal scrollbar (`HorizonScrollBar`) includes draggable left/right thumb caps (`MovingHorizonScrollBar = 1 / 2`) that zoom the timeline smoothly from either end, alongside a compact `MM:SS.mmm / N tracks` summary.
- **Track/Clip Context Menu (`##timeline-context-menu`)**:
  - Always lists `Insert Empty Video/Audio/Text Track` + `Delete Empty Track` at top; appends clip-specific items (`Edit Clip Filter`, `Background Task -> Video Stabilization`, `Delete Clip`, `Ungroup Clip`), multi-selection items (`Delete Selected`, `Group/Ungroup Selected`), or `Add Text` on empty text tracks.
- **Ruler Density**: Powers-of-10 major ticks (`10 ms`, `100 ms`, `1 s`, `10 s`, ...) chosen so major ticks stay `>= 75 px` apart, with half-step minor ticks.

### 1.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for Replaylark) | Reject / Simplify |
| :--- | :--- |
| - **Track headers with Lock + Mute + Solo + Visible + Collapse** and compact per-track audio gain/pan popover.<br>- **Full-height `2 px` snap guide line** (bright accent when snapped) + **floating timecode pill** during drag/trim/drop.<br>- **In/Out range bar with dimming curtains** outside `[mark_in, mark_out]` and draggable handles.<br>- **Dual-thumb horizontal zoom scrollbar** (pan middle, drag left/right caps to zoom) alongside `Ctrl+Wheel`.<br>- **Clean clip anatomy**: group-colored top accent stripe, inline FX & speed-ramp pills, **drag-able audio fade-in/out corner handles**, and clickable overlap transition pill opening an inline popover (no tab switch). | - **Red selection border + diagonal black `X` overlap box** (harsh visual noise; use Replaylark's crisp accent border and clean bowtie/pill transition badge).<br>- **Opening a separate full-screen tab on double-clicking a clip or overlap** (use live selection-driven `EditorInspector.tsx` + inline overlap popover).<br>- **Context menu stuffed with track-creation commands above clip actions** (separate Track Header menu vs. Clip menu vs. Overlap menu). |

- **Airspace Safety (`direct_composition` vs. `child_hwnd_fallback`)**: `ProTimeline.tsx` sits strictly below the native GL viewport rect, so track headers, snap guides, waveforms, In/Out curtains, and dual-thumb scrollbars work identically in both modes. Context menus and inline transition popovers must position strictly inside the timeline rect (anchored downward or flipped left/right) or call `setViewportVisible(false)` only if a tall menu must overlap the viewport in `child_hwnd_fallback`.

---

## 2. Inspector Effect Cards & Keyframe Curves (`MediaEditor.cpp`, `ImNewCurve.cpp`)

### 2.1 Observed MEC v0.9.9 Implementation
- **Attribute / Effect Card Layout (`DrawClipEventWindow`)**:
  - Top `Video Attribute` section has a right-aligned gizmo mode toggle (`ICON_CLIP_ATTRIBUTE`) and `Reset All` (`ICON_RETURN_ALL`).
  - Each parameter group (`Crop`, `Position`, `Scale`, `Rotation`, `Opacity`) has a right-aligned **Keyframe Diamond Toggle (`DiamondButton`)** + **Curve Visibility Eye (`ICON_VIEW`)**; each parameter slider has a per-row **Reset (`ICON_RETURN_DEFAULT`)** icon.
  - Filter **Event Cards** are titled only by time range (`00:01.000 -> 00:05.000`, turning red when outside clip bounds), with a selection dot, `Add Mask` (`ICON_MASK`), `Delete Event` (`ICON_DELETE`, triggering a blocking `MsgBox`), and a nested mask list with per-mask keyframe clock toggle + inline `DrawContourPointKeyFrames` mini-timeline.
  - **Missing in MEC**: Per-effect bypass/mute toggle, drag or up/down reorder controls in Inspector (Z-order is only editable on the separate Event sub-timeline), inline mask thumbnail preview, `Prev / Next Keyframe` jump buttons, and numeric drag-scrub inputs (`SliderFloat` only).
- **Keyframe Scrubber & Curve Graph (`ImNewCurve.cpp`)**:
  - `DrawCurveArraySimpleView`: Compact single-row keyframe timeline strip with `5 px` orange keyframe dots (brighten on hover), green playhead triangle, click dot to jump playhead, and `RemoveKey + click` (minus cursor) to delete a keyframe.
  - `Editor::CurveUiObj`: Plots interpolated curves with diamond keyframe handles, hover stroke thickening, whole-curve vertical drag (`MoveCurveVertically`), and easing preset selection.

### 2.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for Replaylark) | Reject / Simplify |
| :--- | :--- |
| - **Compact Declarative Effect Cards** in `EditorInspector.tsx`: Effect Name, **Bypass Eye toggle**, **Drag/Up-Down reorder**, **Reset All**, and **Delete** (undoable, zero blocking modal!).<br>- **Per-parameter Keyframe Row**: Numeric drag-scrub input (`DragNumber`) + slider + **Reset-to-default** + **`<` Prev / Diamond Add-Toggle / `>` Next Keyframe** micro-cluster.<br>- **Compact inline Keyframe Strip** (`DrawCurveArraySimpleView` concept) directly under animated parameters, with an expandable **Curve Graph Drawer** (Linear, Hold, Cubic Bezier handles, Monotonic Hermite presets). | - **Time-range-only Event titles (`00:01.000 -> 00:05.000`)** that hide which effect is inside.<br>- **Blueprint node-graph pin linking (`addCurve` / `delCurve` wiring EntryNode float pins)** - completely replaced by declarative `EffectStack` parameters.<br>- **Blocking `Delete Event?` / `Delete Node?` confirmation dialogs** (use instant undoable delete + Toast `"Undo"`). |

- **Airspace Safety**: `EditorInspector.tsx` resides in the dedicated right-hand dock column outside the native GL viewport rect, so all sliders, drag-scrub inputs, easing popovers, and inline curve graphs operate at 60 fps with zero airspace conflict in both `direct_composition` and `child_hwnd_fallback`.

---

## 3. On-Canvas Transform / Crop / Rotate Gizmo (`VideoTransformFilterUiCtrl.cpp`)

### 3.1 Observed MEC v0.9.9 Implementation
- **Visual styling**:
  - Bounding box + interior horizontal/vertical center crosshairs drawn in semi-transparent olive-yellow (`RGBA(190, 190, 120, 160)`).
  - **4 corner scale handles**: red filled circles (`RGBA(240, 100, 100, 160)`) with border ring; brighten on hover.
  - **4 edge-midpoint crop handles**: blue filled diamonds (`RGBA(80, 80, 240, 160)`) rotated by `-angle + 45 deg` to stay aligned with rotated edges.
  - **Center rotation handle**: green filled circle (`RGBA(100, 240, 100, 160)`) at `(TL + BR) / 2`; while dragging, draws a green tether line from center to cursor.
  - **Rotated dynamic cursors**: `RenderMouseCursor` rotates arrow glyphs to match `fRotationAngle` and `fRotationAngle - 45 deg`.
- **Missing micro-UX in MEC**:
  - **Zero live numeric readout tooltips** during drag (users cannot see exact `X/Y`, `Scale %`, `Angle deg`, or `Crop px` near the cursor while dragging).
  - Center rotation handle sits directly on top of the interior move region, causing accidental rotations when trying to drag small layers.

### 3.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for Replaylark) | Reject / Simplify |
| :--- | :--- |
| - **Color-coded handle shapes** (white/accent square corner scale handles with opposite-corner re-pin, edge-midpoint crop bars/diamonds aligned to rotation, and a **top-stalk rotation handle** with live tether line + `Shift` 15-degree snap).<br>- **Live floating HUD readout pill** near cursor during drag (`Pos: +120, -40 px` / `Scale: 118%` / `Rot: -4.5 deg` / `Crop L: 8%`).<br>- **Rotated CSS/SVG resize cursors** matching layer rotation angle.<br>- **Sync with 3D Pitch Homography & Turf Keying** so tactical telestration transforms cleanly with cropped/zoomed video. | - **Center-placed rotation circle** competing with interior drag/pivot.<br>- **Full interior crosshair lines** permanently cluttering football pitch footage (show subtle center crosshair only while actively dragging/snapping to canvas center). |

- **Airspace Safety (`direct_composition` vs. `child_hwnd_fallback`)**:
  - In `direct_composition`: `TransformGizmo.tsx` renders directly inside `CanvasHud.tsx` (crisp SVG handles + HTML numeric readout pill) over the transparent WebView2 layer.
  - In `child_hwnd_fallback` (2015 PC): native `gl_hwnd_` sits above WebView2, so **HTML overlays cannot draw over video**. Therefore, when `viewportMode === "child_hwnd_fallback"`, `V2HostWindow` renders the identical gizmo geometry (bounding box, 4 corners, 4 crop bars, rotation stalk) in a lightweight **OpenGL 3.30 Core 2D overlay pass**, handles hit-testing/drag in `glChildWndProc` (calling the exact same `Transform2D` math), and mirrors the live numeric readout into the Inspector header / top status bar (outside `gl_hwnd_`) - guaranteeing 100% glitch-free editing on 2015 laptops!

---

## 4. Filter & Transition Browser UI (`MediaEditor.cpp`, lines 3187-3620)

### 4.1 Observed MEC v0.9.9 Implementation
- **Two layouts (`BankViewStyle`)**:
  - **Icon view** (`ShowTransitionBankIconWindow`, `ShowFilterBankIconWindow`): vertical list of `96x54` transition cards or `48x48` filter cards with 3-layer shadows and animated node logos (`DrawNodeLogo`).
  - **Tree view** (`ShowTransitionBankTreeWindow`, `ShowFilterBankTreeWindow`): hierarchical `ImTree` grouped by `catalog[1] / catalog[2]`.
- **Ergonomic limitations**:
  - **No search input**, **no category filter pills**, **no favorites/recents**, and **no click-to-apply** (drag-and-drop only, and tooltips say `"Drag filter to blue print"`, forcing users to open the Blueprint editor first).

### 4.2 Adopt vs. Reject / Simplify
| Adopt (Clean-Room for Replaylark) | Reject / Simplify |
| :--- | :--- |
| - **Searchable Effects & Transitions Drawer** (in left Library panel) with **Category Tabs** (`Color`, `Sharpen/Blur`, `Stabilize`, `Transitions`, `Audio`) and clean **2-column compact cards** with subtle hover preview.<br>- **Dual Apply Ergonomics**: **Click (or Double-Click) to apply** directly to the currently selected timeline clip/overlap **OR** drag-and-drop directly onto any clip/overlap on `ProTimeline.tsx` (highlighting valid drop targets). | - **Deep nested Blueprint `ImTree` categories** and 69 novelty transitions (`CannabisLeaf`, `Heart`, `PolkaDots`, `Flyeye`). Keep Replaylark focused on broadcast-grade football analysis effects & transitions (`Dissolve`, `Dip to Black`, `Wipe`, `Slide`, `Push`, `Uber Color Grade`, `CAS Sharpen`, `Gaussian Blur`, `2-Pass Stabilize`).<br>- **Drag-to-Blueprint-only workflow**. |

- **Airspace Safety**: Lives in the left Library dock panel (outside `gl_hwnd_`); drag-and-drop onto `ProTimeline.tsx` travels across WebView2 panels cleanly in both `direct_composition` and `child_hwnd_fallback` (in `child_hwnd_fallback`, avoid dragging across the native `gl_hwnd_` gap or use 1-click Apply to Selected Clip as the primary fast path).
