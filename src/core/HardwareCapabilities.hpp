#pragma once

#include "core/Types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace replaylark {

enum class GpuVendor : uint32_t {
    Unknown = 0,
    Nvidia = 0x10DE,
    Amd = 0x1002,
    Intel = 0x8086,
    Microsoft = 0x1414
};

inline const char* gpuVendorToString(GpuVendor vendor) noexcept {
    switch (vendor) {
        case GpuVendor::Nvidia: return "NVIDIA";
        case GpuVendor::Amd: return "AMD";
        case GpuVendor::Intel: return "Intel";
        case GpuVendor::Microsoft: return "Microsoft";
        case GpuVendor::Unknown: return "Unknown";
    }
    return "Unknown";
}

struct GpuAdapterInfo {
    std::string name;
    uint32_t vendor_id = 0;
    uint32_t device_id = 0;
    GpuVendor vendor = GpuVendor::Unknown;
    uint64_t dedicated_vram_mb = 0;
    uint64_t shared_mem_mb = 0;
    bool is_software = false;
};

struct RecommendedDefaults {
    std::string decoder_mode = "sw";
    std::string encoder_mode = "libx264";
    int ring_buffer_frames = 16;
    std::string auto_proxy_policy = "mandatory_1080p60_4k";
    std::string default_tracker = "classical_opencv";
};

struct HardwareCapabilities {
    std::vector<GpuAdapterInfo> adapters;
    GpuAdapterInfo selected_gpu;

    std::string cpu_brand;
    uint32_t cpu_logical_cores = 1;
    uint32_t cpu_physical_cores = 1;
    bool has_sse42 = false;
    bool has_avx2 = false;

    uint64_t total_ram_mb = 0;
    uint64_t available_ram_mb = 0;

    HardwareTier tier = HardwareTier::Tier0_LegacyCpu;
    RecommendedDefaults defaults;
};

class HardwareProbe {
public:
    static HardwareCapabilities detect();
    static HardwareTier classifyTier(
        const GpuAdapterInfo& gpu,
        uint64_t total_ram_mb
    ) noexcept;
    static RecommendedDefaults buildDefaults(
        HardwareTier tier,
        GpuVendor vendor
    );
};

} // namespace replaylark
