#pragma once

// Minimal Lucide Icons UTF-8 codepoint table (ISC License, lucide-static 0.469.0).
// Loaded via assets/fonts/lucide.ttf merged into font_body at 16 px.

namespace replaylark::icons {

inline constexpr unsigned short kIconMin = 0xE038;
inline constexpr unsigned short kIconMax = 0xE6FF;

// Workspace & Header Chrome
inline constexpr const char* kTag               = "\xEE\x86\x82"; // U+E182 tag
inline constexpr const char* kFilm              = "\xEE\x83\x94"; // U+E0D4 film
inline constexpr const char* kClapperboard      = "\xEE\x8A\x9A"; // U+E29A clapperboard
inline constexpr const char* kLayoutGrid        = "\xEE\x84\x84"; // U+E104 layout-grid
inline constexpr const char* kFileText          = "\xEE\x83\x90"; // U+E0D0 file-text
inline constexpr const char* kMonitor           = "\xEE\x84\xA0"; // U+E120 monitor
inline constexpr const char* kSettings          = "\xEE\x85\x97"; // U+E157 settings
inline constexpr const char* kActivity          = "\xEE\x80\xB8"; // U+E038 activity
inline constexpr const char* kCpu               = "\xEE\x82\xAD"; // U+E0AD cpu

// Panel Collapse / Expand
inline constexpr const char* kPanelLeftClose    = "\xEE\x88\x9B"; // U+E21B panel-left-close
inline constexpr const char* kPanelLeftOpen     = "\xEE\x88\x9C"; // U+E21C panel-left-open
inline constexpr const char* kPanelRightClose   = "\xEE\x90\xB6"; // U+E436 panel-right-close
inline constexpr const char* kPanelRightOpen    = "\xEE\x90\xB8"; // U+E438 panel-right-open
inline constexpr const char* kChevronLeft       = "\xEE\x81\xB2"; // U+E072 chevron-left
inline constexpr const char* kChevronRight      = "\xEE\x81\xB3"; // U+E073 chevron-right
inline constexpr const char* kChevronDown       = "\xEE\x81\xB1"; // U+E071 chevron-down

// Telestration & Drawing Toolbar
inline constexpr const char* kMousePointer      = "\xEE\x84\xA2"; // U+E122 mouse-pointer
inline constexpr const char* kMousePointer2     = "\xEE\x87\x82"; // U+E1C2 mouse-pointer-2
inline constexpr const char* kCircle            = "\xEE\x81\xBA"; // U+E07A circle
inline constexpr const char* kCircleDot         = "\xEE\x8D\x88"; // U+E348 circle-dot
inline constexpr const char* kSun               = "\xEE\x85\xBB"; // U+E17B sun
inline constexpr const char* kArrowUpRight      = "\xEE\x81\x91"; // U+E051 arrow-up-right
inline constexpr const char* kPentagon          = "\xEE\x94\xAF"; // U+E52F pentagon
inline constexpr const char* kHexagon           = "\xEE\x83\xB6"; // U+E0F6 hexagon
inline constexpr const char* kSquare            = "\xEE\x85\xAA"; // U+E16A square
inline constexpr const char* kRuler             = "\xEE\x85\x8E"; // U+E14E ruler
inline constexpr const char* kSeparatorVertical = "\xEE\x87\x88"; // U+E1C8 separator-vertical
inline constexpr const char* kSpline            = "\xEE\x8E\x8E"; // U+E38E spline
inline constexpr const char* kType              = "\xEE\x86\x97"; // U+E197 type
inline constexpr const char* kCrosshair         = "\xEE\x82\xB0"; // U+E0B0 crosshair
inline constexpr const char* kLayers            = "\xEE\x94\xAD"; // U+E52D layers

// Transport & Timeline Controls
inline constexpr const char* kPlay              = "\xEE\x84\xBF"; // U+E13F play
inline constexpr const char* kPause             = "\xEE\x84\xB1"; // U+E131 pause
inline constexpr const char* kSkipBack          = "\xEE\x85\xA2"; // U+E162 skip-back
inline constexpr const char* kSkipForward       = "\xEE\x85\xA3"; // U+E163 skip-forward
inline constexpr const char* kRewind            = "\xEE\x85\x8A"; // U+E14A rewind
inline constexpr const char* kFastForward       = "\xEE\x83\x81"; // U+E0C1 fast-forward
inline constexpr const char* kVolume2           = "\xEE\x86\xAA"; // U+E1AA volume-2
inline constexpr const char* kVolumeX           = "\xEE\x86\xAB"; // U+E1AB volume-x
inline constexpr const char* kScissors          = "\xEE\x85\x91"; // U+E151 scissors
inline constexpr const char* kMic               = "\xEE\x84\x9B"; // U+E11B mic

// General Actions & Sentiment
inline constexpr const char* kPlus              = "\xEE\x85\x80"; // U+E140 plus
inline constexpr const char* kMinus             = "\xEE\x84\x9F"; // U+E11F minus
inline constexpr const char* kX                 = "\xEE\x86\xB1"; // U+E1B1 x
inline constexpr const char* kCheck             = "\xEE\x81\xB0"; // U+E070 check
inline constexpr const char* kTrash2            = "\xEE\x86\x8D"; // U+E18D trash-2
inline constexpr const char* kCopy              = "\xEE\x82\xA2"; // U+E0A2 copy
inline constexpr const char* kUpload            = "\xEE\x86\x9D"; // U+E19D upload
inline constexpr const char* kDownload          = "\xEE\x82\xB6"; // U+E0B6 download
inline constexpr const char* kFolderOpen        = "\xEE\x89\x86"; // U+E246 folder-open
inline constexpr const char* kRefreshCw         = "\xEE\x85\x88"; // U+E148 refresh-cw
inline constexpr const char* kSlidersHorizontal = "\xEE\x8A\x99"; // U+E299 sliders-horizontal
inline constexpr const char* kSparkles          = "\xEE\x90\x96"; // U+E416 sparkles
inline constexpr const char* kSend              = "\xEE\x85\x95"; // U+E155 send
inline constexpr const char* kArrowRight        = "\xEE\x81\x8D"; // U+E04D arrow-right

// Settings Sidebar, Display Modes, Timeline & Tactics
inline constexpr const char* kPalette           = "\xEE\x87\x9C"; // U+E1DC palette
inline constexpr const char* kGlobe             = "\xEE\x83\xAB"; // U+E0EB globe
inline constexpr const char* kKeyboard          = "\xEE\x8A\x83"; // U+E283 keyboard
inline constexpr const char* kHardDrive         = "\xEE\x83\xB0"; // U+E0F0 hard-drive
inline constexpr const char* kEye               = "\xEE\x82\xBE"; // U+E0BE eye
inline constexpr const char* kScan              = "\xEE\x89\x96"; // U+E256 scan
inline constexpr const char* kBox               = "\xEE\x81\xA5"; // U+E065 box
inline constexpr const char* kCuboid            = "\xEE\x94\xA8"; // U+E528 cuboid
inline constexpr const char* kOrbit             = "\xEE\x8F\xAA"; // U+E3EA orbit
inline constexpr const char* kMusic             = "\xEE\x84\xA5"; // U+E125 music
inline constexpr const char* kVideo             = "\xEE\x86\xA4"; // U+E1A4 video
inline constexpr const char* kUserPlus          = "\xEE\x86\xA1"; // U+E1A1 user-plus
inline constexpr const char* kMoveRight         = "\xEE\x92\x94"; // U+E494 move-right
inline constexpr const char* kTrendingUp        = "\xEE\x86\x90"; // U+E190 trending-up
inline constexpr const char* kCirclePause       = "\xEE\x82\x84"; // U+E084 circle-pause
inline constexpr const char* kMinimize2         = "\xEE\x84\x9E"; // U+E11E minimize-2

} // namespace replaylark::icons
