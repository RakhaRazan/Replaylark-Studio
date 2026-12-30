#pragma once

#include "core/PortablePaths.hpp"

#include <filesystem>

namespace replaylark {

struct AnalystShowcaseOptions {
    std::filesystem::path target_path;
    bool explicit_target_path = false;
    std::filesystem::path output_dir;
    bool explicit_output_dir = false;
    bool force_cpu = false;
};

// Executes the full Social-Media Football Analyst Workflow Simulation (--demo-analyst)
// across all supported videos in <master_root>/samples/ (or opts.target_path),
// writing watchable IG/X-ready deliverables into <master_root>/samples/output/<video_stem>/.
// Exit codes:
//   0 = all discovered videos completed 100% of workflow stages cleanly
//   1 = one or more videos failed a stage
//   2 = explicit target_path does not exist
int runAnalystShowcase(
    const PortablePaths& paths,
    const AnalystShowcaseOptions& opts
);

// Executes the Full, Comprehensive 5-Chapter Broadcast Match Tactical Breakdown
// (--full-breakdown) covering the entire duration of each video in <master_root>/samples/
// (or opts.target_path), cleanly overwriting <output_dir>/<video_stem>/ with all deliverables.
// Exit codes:
//   0 = all discovered videos completed 100% of stages cleanly
//   1 = one or more videos failed a stage
//   2 = explicit target_path does not exist
int runFullTacticalBreakdown(
    const PortablePaths& paths,
    const AnalystShowcaseOptions& opts
);

// Executes the Detailed Full-Game Tactical Analysis (--full-game) engineered specifically
// for full-length ~90-minute match recordings (e.g. ~2 hours), using streaming audio RMS
// peak detection, zero full-file audio/proxy buffering, coarse-to-fine 1st Half / Half-Time /
// 2nd Half auto-segmentation, 8 chronological tactical chapters, 2 animated 2D boards,
// 24 tagged moments, dual-language 10-slide A4 PDFs, and full_match_analysis.json.
// Exit codes:
//   0 = all matched videos completed 100% of stages cleanly
//   1 = one or more videos failed a stage
//   2 = explicit target_path/pattern matched no video
int runFullGameAnalysis(
    const PortablePaths& paths,
    const AnalystShowcaseOptions& opts
);

} // namespace replaylark
