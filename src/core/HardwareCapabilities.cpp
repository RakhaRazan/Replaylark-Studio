#include "core/HardwareCapabilities.hpp"
#include "core/PortablePaths.hpp"
#include "core/Win32Raii.hpp"

#include <windows.h>
#include <dxgi.h>
#include <intrin.h>

#include <algorithm>
#include <cstring>
#include <thread>
#include <vector>

namespace replaylark {

namespace {

GpuVendor classifyVendor(uint32_t vendor_id) noexcept {
    switch (vendor_id) {
        case 0x10DE: return GpuVendor::Nvidia;
        case 0x1002: return GpuVendor::Amd;
        case 0x8086: return GpuVendor::Intel;
        case 0x1414: return GpuVendor::Microsoft;
        default: return GpuVendor::Unknown;
    }
}

void detectCpuInfo(
    std::string& brand_out,
    bool& has_sse42_out,
    bool& has_avx2_out
) {
    int regs[4] = {0, 0, 0, 0};
    __cpuid(regs, 0);
    const int max_leaf = regs[0];

    has_sse42_out = false;
    has_avx2_out = false;

    if (max_leaf >= 1) {
        __cpuid(regs, 1);
        has_sse42_out = (regs[2] & (1 << 20)) != 0;

        const bool has_osxsave = (regs[2] & (1 << 27)) != 0;
        const bool has_avx = (regs[2] & (1 << 28)) != 0;
        if (has_osxsave && has_avx && max_leaf >= 7) {
            const unsigned long long xcr0 = _xgetbv(0);
            const bool os_avx_enabled = (xcr0 & 0x6) == 0x6;
            if (os_avx_enabled) {
                int leaf7[4] = {0, 0, 0, 0};
                __cpuidex(leaf7, 7, 0);
                has_avx2_out = (leaf7[1] & (1 << 5)) != 0;
            }
        }
    }

    int ext_regs[4] = {0, 0, 0, 0};
    __cpuid(ext_regs, static_cast<int>(0x80000000u));
    const unsigned int max_ext = static_cast<unsigned int>(ext_regs[0]);
    if (max_ext >= 0x80000004u) {
        char brand[49] = {};
        for (unsigned int i = 0; i < 3; ++i) {
            int b[4] = {0, 0, 0, 0};
            __cpuid(b, static_cast<int>(0x80000002u + i));
            std::memcpy(brand + i * 16, b, 16);
        }
        brand[48] = '\0';
        std::string s(brand);
        const size_t first = s.find_first_not_of(' ');
        const size_t last = s.find_last_not_of(' ');
        if (first != std::string::npos && last != std::string::npos) {
            brand_out = s.substr(first, last - first + 1);
        }
    }
    if (brand_out.empty()) {
        brand_out = "Unknown x64 CPU";
    }
}

uint32_t detectPhysicalCoreCount(uint32_t logical_fallback) {
    DWORD buffer_bytes = 0;
    ::GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &buffer_bytes);
    if (buffer_bytes == 0 || ::GetLastError() != ERROR_INSUFFICIENT_BUFFER) {
        return std::max(1u, logical_fallback);
    }

    std::vector<uint8_t> buffer(buffer_bytes);
    auto* info = reinterpret_cast<PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX>(buffer.data());
    if (!::GetLogicalProcessorInformationEx(RelationProcessorCore, info, &buffer_bytes)) {
        return std::max(1u, logical_fallback);
    }

    uint32_t physical_cores = 0;
    DWORD offset = 0;
    while (offset < buffer_bytes) {
        const auto* entry = reinterpret_cast<const SYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX*>(
            buffer.data() + offset
        );
        if (entry->Relationship == RelationProcessorCore) {
            ++physical_cores;
        }
        if (entry->Size == 0) {
            break;
        }
        offset += entry->Size;
    }

    return std::max(1u, physical_cores > 0 ? physical_cores : logical_fallback);
}

} // namespace

HardwareTier HardwareProbe::classifyTier(
    const GpuAdapterInfo& gpu,
    uint64_t total_ram_mb
) noexcept {
    if (gpu.is_software || gpu.vendor == GpuVendor::Microsoft || gpu.name.empty()) {
        return HardwareTier::Tier0_LegacyCpu;
    }

    // Tier 2: >= 6 GB VRAM class & >= 16 GB system RAM class (accounting for OS/DXGI reservation).
    if (gpu.dedicated_vram_mb >= 5800 && total_ram_mb >= 15360) {
        return HardwareTier::Tier2_ModernGpu;
    }

    // Tier 1: 2015 baseline (GTX 950/1050 2-4 GB, RX 460/GCN, or Intel HD 530+ with >= 2 GB shared).
    if (gpu.dedicated_vram_mb >= 1536) {
        return HardwareTier::Tier1_Universal2015;
    }
    if ((gpu.vendor == GpuVendor::Intel || gpu.vendor == GpuVendor::Amd) &&
        gpu.shared_mem_mb >= 2048) {
        return HardwareTier::Tier1_Universal2015;
    }

    return HardwareTier::Tier0_LegacyCpu;
}

RecommendedDefaults HardwareProbe::buildDefaults(
    HardwareTier tier,
    GpuVendor vendor
) {
    RecommendedDefaults d;
    d.default_tracker = "classical_opencv";

    if (tier == HardwareTier::Tier0_LegacyCpu) {
        d.decoder_mode = "sw";
        d.encoder_mode = "libx264";
        d.ring_buffer_frames = 16;
        d.auto_proxy_policy = "mandatory_1080p60_4k";
        return d;
    }

    d.decoder_mode = "d3d11va";
    switch (vendor) {
        case GpuVendor::Nvidia: d.encoder_mode = "nvenc"; break;
        case GpuVendor::Amd: d.encoder_mode = "amf"; break;
        case GpuVendor::Intel: d.encoder_mode = "qsv"; break;
        default: d.encoder_mode = "libx264"; break;
    }

    if (tier == HardwareTier::Tier1_Universal2015) {
        d.ring_buffer_frames = 20;
        d.auto_proxy_policy = "recommended_4k";
    } else {
        d.ring_buffer_frames = 24;
        d.auto_proxy_policy = "optional_4k";
    }
    return d;
}

HardwareCapabilities HardwareProbe::detect() {
    HardwareCapabilities caps;

    // 1. CPU info and core counts.
    caps.cpu_logical_cores = std::max(1u, std::thread::hardware_concurrency());
    caps.cpu_physical_cores = detectPhysicalCoreCount(caps.cpu_logical_cores);
    detectCpuInfo(caps.cpu_brand, caps.has_sse42, caps.has_avx2);

    // 2. System memory via GlobalMemoryStatusEx.
    MEMORYSTATUSEX mem_status{};
    mem_status.dwLength = sizeof(mem_status);
    if (::GlobalMemoryStatusEx(&mem_status)) {
        constexpr uint64_t kBytesPerMb = 1024ull * 1024ull;
        caps.total_ram_mb = mem_status.ullTotalPhys / kBytesPerMb;
        caps.available_ram_mb = mem_status.ullAvailPhys / kBytesPerMb;
    }

    // 3. Enumerate all DXGI 1.1 adapters and pick highest dedicated VRAM hardware GPU.
    ComPtr<IDXGIFactory1> factory;
    if (SUCCEEDED(::CreateDXGIFactory1(__uuidof(IDXGIFactory1), reinterpret_cast<void**>(factory.put()))) && factory) {
        for (UINT idx = 0;; ++idx) {
            ComPtr<IDXGIAdapter1> adapter;
            const HRESULT hr = factory->EnumAdapters1(idx, adapter.put());
            if (hr == DXGI_ERROR_NOT_FOUND) {
                break;
            }
            if (FAILED(hr) || !adapter) {
                continue;
            }

            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(adapter->GetDesc1(&desc))) {
                continue;
            }

            constexpr uint64_t kBytesPerMb = 1024ull * 1024ull;
            GpuAdapterInfo info;
            info.name = PortablePaths::wideToUtf8(std::wstring(desc.Description));
            info.vendor_id = desc.VendorId;
            info.device_id = desc.DeviceId;
            info.vendor = classifyVendor(desc.VendorId);
            info.dedicated_vram_mb = static_cast<uint64_t>(desc.DedicatedVideoMemory) / kBytesPerMb;
            info.shared_mem_mb = static_cast<uint64_t>(desc.SharedSystemMemory) / kBytesPerMb;
            info.is_software = ((desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0) ||
                               (desc.VendorId == 0x1414);

            caps.adapters.push_back(std::move(info));
        }
    }

    // Select best hardware GPU by highest DedicatedVideoMemory (never blindly index 0).
    const GpuAdapterInfo* best_hw = nullptr;
    const GpuAdapterInfo* best_any = nullptr;
    for (const auto& adapter : caps.adapters) {
        if (!best_any || adapter.dedicated_vram_mb > best_any->dedicated_vram_mb) {
            best_any = &adapter;
        }
        if (!adapter.is_software) {
            if (!best_hw ||
                adapter.dedicated_vram_mb > best_hw->dedicated_vram_mb ||
                (adapter.dedicated_vram_mb == best_hw->dedicated_vram_mb &&
                 adapter.shared_mem_mb > best_hw->shared_mem_mb)) {
                best_hw = &adapter;
            }
        }
    }

    if (best_hw != nullptr) {
        caps.selected_gpu = *best_hw;
    } else if (best_any != nullptr) {
        caps.selected_gpu = *best_any;
    } else {
        caps.selected_gpu.name = "Software CPU Fallback";
        caps.selected_gpu.is_software = true;
    }

    caps.tier = classifyTier(caps.selected_gpu, caps.total_ram_mb);
    caps.defaults = buildDefaults(caps.tier, caps.selected_gpu.vendor);
    return caps;
}

} // namespace replaylark
