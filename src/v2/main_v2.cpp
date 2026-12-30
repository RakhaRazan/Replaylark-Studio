#include "bridge/RpcDispatcher.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/PortablePaths.hpp"
#include "v2/V2HostWindow.hpp"

#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <iostream>
#include <string>
#include <vector>

namespace {

void attachParentConsoleIfPresent() {
    const HANDLE h_out = GetStdHandle(STD_OUTPUT_HANDLE);
    const bool stdout_redirected =
        (h_out != nullptr && h_out != INVALID_HANDLE_VALUE && GetFileType(h_out) != FILE_TYPE_UNKNOWN);
    if (stdout_redirected) {
        return;
    }
    if (AttachConsole(ATTACH_PARENT_PROCESS)) {
        FILE* fp = nullptr;
        freopen_s(&fp, "CONOUT$", "w", stdout);
        freopen_s(&fp, "CONOUT$", "w", stderr);
    }
}

int runHeadlessBridgeSelfTest(
    const replaylark::PortablePaths& paths,
    const replaylark::HardwareCapabilities& hw_caps,
    const replaylark::v2::V2HostConfig& config
) {
    using namespace replaylark;
    using namespace replaylark::v2;

    const auto t_start = std::chrono::steady_clock::now();

    V2HostWindow host(paths, hw_caps, config);
    bridge::RpcDispatcher rpc;
    host.registerPhase0RpcMethods(rpc);

    const std::string wv2_version = host.webView2Version();
    const bool wv2_present = !wv2_version.empty();

    // 1. Measure system.ping RPC round-trip latency
    const auto ping_t0 = std::chrono::steady_clock::now();
    const std::string ping_resp_str = rpc.dispatchJson(
        R"({"id":1,"method":"system.ping","params":{"client_ts_ms":123456}})"
    );
    const auto ping_t1 = std::chrono::steady_clock::now();
    const double rpc_latency_us = std::chrono::duration<double, std::micro>(ping_t1 - ping_t0).count();

    const auto ping_resp = nlohmann::json::parse(ping_resp_str);
    const bool ping_ok = ping_resp.value("ok", false) &&
                         ping_resp["result"].value("pong", false) &&
                         ping_resp["result"].value("echo_client_ts_ms", int64_t{0}) == 123456;

    // 2. Verify system.getHardwareInfo
    const auto hw_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":2,"method":"system.getHardwareInfo","params":{}})")
    );
    const bool hw_ok = hw_resp.value("ok", false) &&
                       hw_resp["result"].contains("hardware_tier") &&
                       hw_resp["result"].contains("composition_mode");

    // 3. Verify viewport.setRect
    const auto rect_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":3,"method":"viewport.setRect","params":{"x":0,"y":44,"width":1280,"height":720,"dpr":1.25}})")
    );
    const bool rect_ok = rect_resp.value("ok", false) &&
                         rect_resp["result"].value("applied", false) &&
                         rect_resp["result"].value("width", 0) == 1280;

    // 4. Verify viewport.toggleTestPattern
    const auto pat_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":4,"method":"viewport.toggleTestPattern","params":{}})")
    );
    const bool pat_ok = pat_resp.value("ok", false) &&
                        pat_resp["result"].value("pattern_mode", std::string{}) == "demo_bars";

    // 5. Verify METHOD_NOT_FOUND error handling
    const auto err_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":5,"method":"nonexistent.method","params":{}})")
    );
    const bool err_ok = !err_resp.value("ok", true) &&
                        err_resp["error"].value("code", std::string{}) == "METHOD_NOT_FOUND";

    // 6. Verify --force-child-hwnd fallback selection logic explicitly
    V2HostConfig fallback_cfg = config;
    fallback_cfg.force_child_hwnd = true;
    const CompositionMode fallback_mode = V2HostWindow::selectCompositionMode(hw_caps, fallback_cfg);
    const bool fallback_ok = (fallback_mode == CompositionMode::ChildHwndFallback);

    const bool all_ok = wv2_present && ping_ok && hw_ok && rect_ok && pat_ok && err_ok && fallback_ok;
    const auto total_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - t_start
    ).count();

    const int effective_tier = config.force_cpu ? 0 : static_cast<int>(hw_caps.tier);
    const nlohmann::json report = {
        {"test", "self-test-v2-bridge"},
        {"status", all_ok ? "pass" : "fail"},
        {"tier", effective_tier},
        {"duration_ms", total_ms},
        {"details", {
            {"webview2_runtime_present", wv2_present},
            {"webview2_version", wv2_version},
            {"gpu_name", hw_caps.selected_gpu.name},
            {"composition_mode", compositionModeToString(host.compositionMode())},
            {"child_hwnd_fallback_verified", fallback_ok},
            {"rpc_ping_latency_us", rpc_latency_us},
            {"checks", {
                {"ping", ping_ok},
                {"hardware_info", hw_ok},
                {"viewport_set_rect", rect_ok},
                {"toggle_test_pattern", pat_ok},
                {"method_not_found", err_ok}
            }}
        }}
    };

    std::cout << report.dump() << std::endl;
    return all_ok ? 0 : 1;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE, PWSTR, int) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);

    const HRESULT com_hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_owned = SUCCEEDED(com_hr);

    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);

    bool self_test_bridge = false;
    replaylark::v2::V2HostConfig config;

    if (argv) {
        for (int i = 1; i < argc; ++i) {
            const std::wstring arg(argv[i]);
            if (arg == L"--self-test-v2-bridge") {
                self_test_bridge = true;
            } else if (arg == L"--force-child-hwnd") {
                config.force_child_hwnd = true;
            } else if (arg == L"--force-cpu") {
                config.force_cpu = true;
            }
        }
        LocalFree(argv);
    }

    replaylark::PortablePaths paths;
    (void)paths.initialize();
    const replaylark::HardwareCapabilities hw_caps = replaylark::HardwareProbe::detect();

    int exit_code = 0;
    if (self_test_bridge) {
        attachParentConsoleIfPresent();
        exit_code = runHeadlessBridgeSelfTest(paths, hw_caps, config);
    } else {
        replaylark::v2::V2HostWindow host(paths, hw_caps, config);
        if (!host.create(hInstance)) {
            exit_code = 2;
        } else {
            exit_code = host.runMessageLoop();
        }
    }

    if (com_owned) {
        CoUninitialize();
    }
    return exit_code;
}
