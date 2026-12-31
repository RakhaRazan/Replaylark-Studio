Ran list all ui-web/src files
Analyzed tokens.css:L1-287
Analyzed App.tsx:L1-252
Analyzed appStore.ts:L1-392
Analyzed useI18n.tsx:L1-160
Analyzed StudioHeader.tsx:L1-382
Analyzed StartScreen.tsx:L1-207
Analyzed TransportBar.tsx:L1-469
Analyzed CommandPalette.tsx:L1-295
Analyzed ToastStack.tsx:L1-43
Analyzed GuidedTour.tsx:L1-137
Ran scan backdrop-blur, viewport.setVisible, and playhead telemetry
Analyzed EditorWorkspace.tsx:L1-600
Analyzed DrawingRail.tsx:L1-167
Analyzed PitchModeHeader.tsx:L1-139
Analyzed MiniToolbar.tsx:L1-166
Analyzed ExportModal.tsx:L1-414
Analyzed ProTimeline.tsx:L901-1165
Ran check key parity across all 13 locale JSON files
Ran audit contrast, light-mode colors, and modals in remaining workspaces
Analyzed TaggingWorkspace.tsx:L1-200
Analyzed SettingsModal.tsx:L1-160
Analyzed TacticsWorkspace.tsx:L1-160
Analyzed ReportWorkspace.tsx:L1-160
Created 07_replaylark_v2_uiux_audit.md
Ran verify constraints on 07_replaylark_v2_uiux_audit.md

Full UI/UX audit pass U3 is complete and written to [07_replaylark_v2_uiux_audit.md](file:///C:/FILE%20PROYEKAN/Replaylark/docs/nle_research/07_replaylark_v2_uiux_audit.md) (no Replaylark source files were modified).

### Replaylark v2.0 UI/UX Defect Scorecard

| Workspace / Area | P0 (Blocker / Broken UX) | P1 (Major Pro-NLE Gap) | P2 (Polish & Consistency) | Total |
| :--- | :---: | :---: | :---: | :---: |
| **Core Shell & Shared** (`App`, `Header`, `Start`, `Transport`, `Palette`, `Tour`, `Toast`, `Settings`) | 3 | 6 | 5 | **14** |
| **Editor & Canvas** (`EditorWorkspace`, `CanvasHud`, `EditorInspector`, `MiniToolbar`, `DrawingRail`, `PitchModeHeader`) | 2 | 5 | 3 | **10** |
| **Timeline & Export** (`ProTimeline`, `ExportModal`) | 5 | 8 | 3 | **16** |
| **Tagging** (`TaggingWorkspace`, `CodingBoardPanel`, `TaggedClipsPanel`) | 1 | 2 | 2 | **5** |
| **Tactics 2D & PDF Report** (`TacticsWorkspace`, `BoardSidebar`, `ReportWorkspace`, `ReportA4Preview`) | 0 | 2 | 3 | **5** |
| **Total** | **11** | **23** | **16** | **50** |

### Top P0 Highlights Requiring Immediate Fix
- **`child_hwnd_fallback` Airspace Leaks**: `ProTimeline.tsx` `+ Add v` (`:762`), Stop-Frame presets (`:680`), Speed Ramp/Transition/Keyframe popovers (`:1013,:1066,:1113`), and `CanvasHud.tsx` inline text `<input>` (`:208`) pop into/over `gl_hwnd_` without hiding it; `ExportModal.tsx:52-56` can restore `viewport.setVisible(true)` over other open modals.
- **Light Mode Contrast & Theme Bugs**: `--rl-accent-highlight` (`#f8b4cb`) is used as text color on light surfaces (`1.7:1` contrast) across 5 components; `App.tsx:114-115` passes `resolvedTheme="dark"` in System Light Mode; `ProTimeline.tsx:218-260` hardcodes dark Canvas2D colors.
- **60Hz Render & Undo Bugs**: `ProTimeline.tsx:157-177` calls `setHoldStatus()` inside `telemetry.playhead` (~12.5 Hz full timeline re-render during Stop-Frame holds); `EditorWorkspace.tsx:215-248` routes `Ctrl+Z` exclusively to `editor.undo`, never `timeline.undo`.
- **13-Locale Status**: All 13 `assets/locales/*.json` files have **1,129/1,129 exact key parity**, but `StudioHeader`, `StartScreen`, `CommandPalette`, `GuidedTour`, `ProTimeline`, `ExportModal`, and `appStore` still contain hardcoded English UI strings.