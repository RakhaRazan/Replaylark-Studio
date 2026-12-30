#pragma once

#include "core/PortablePaths.hpp"

#include <filesystem>

namespace replaylark {

struct SamplesSelfTestOptions {
    std::filesystem::path target_path;
    bool explicit_target_path = false;
    int slice_sec = 5;
    std::filesystem::path keep_artifacts_dir;
    bool force_cpu = false;
};

// Executes the 7-stage end-to-end sample video verification pipeline across all
// supported videos in <master_root>/samples/ (or opts.target_path).
// Exit codes:
//   0 = all discovered videos passed all 7 stages (or default samples/ skipped safely)
//   1 = one or more videos failed a stage
//   2 = explicit custom target_path does not exist
int runSamplesSelfTest(
    const PortablePaths& paths,
    const SamplesSelfTestOptions& opts
);

} // namespace replaylark
