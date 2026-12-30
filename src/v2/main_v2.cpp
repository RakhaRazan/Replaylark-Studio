#include "bridge/RpcDispatcher.hpp"
#include "core/HardwareCapabilities.hpp"
#include "core/PortablePaths.hpp"
#include "v2/V2HostWindow.hpp"

#include <Windows.h>
#include <objbase.h>
#include <shellapi.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <optional>
#include <sstream>
#include <string>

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

    // Preserve any existing settings.json so the self-test leaves zero persistent side effects
    std::error_code ec;
    const auto settings_file = paths.settingsPath();
    std::optional<std::string> prev_settings_bytes;
    if (std::filesystem::exists(settings_file, ec)) {
        std::ifstream ifs(settings_file, std::ios::binary);
        if (ifs.is_open()) {
            std::ostringstream ss;
            ss << ifs.rdbuf();
            prev_settings_bytes = ss.str();
        }
        std::filesystem::remove(settings_file, ec);
    }

    V2HostWindow host(paths, hw_caps, config);
    bridge::RpcDispatcher rpc;
    host.registerAllRpcMethods(rpc);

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

    // 2. Verify system.getBootstrap (clean cold-start default ui_language == "en" + valid hardwareTier)
    const auto boot_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":2,"method":"system.getBootstrap","params":{}})")
    );
    const bool boot_ok = boot_resp.value("ok", false) &&
                         boot_resp["result"].value("appVersion", std::string{}) == "2.0.0" &&
                         boot_resp["result"].contains("hardwareTier") &&
                         boot_resp["result"]["settings"].value("ui_language", std::string{}) == "en" &&
                         boot_resp["result"]["settings"].value("report_language", std::string{}) == "en";

    // 3. Mutate languages to non-English, then verify settings.resetTab("language") resets BOTH to "en"
    (void)rpc.dispatchJson(
        R"({"id":3,"method":"settings.save","params":{"ui_language":"id","report_language":"ja"}})"
    );
    const auto reset_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":4,"method":"settings.resetTab","params":{"tab":"language"}})")
    );
    const bool reset_lang_ok = reset_resp.value("ok", false) &&
                               reset_resp["result"].value("ui_language", std::string{}) == "en" &&
                               reset_resp["result"].value("report_language", std::string{}) == "en";

    // 4. Verify viewport.setRect & viewport.setVisible(false/true) airspace guard
    const auto rect_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":5,"method":"viewport.setRect","params":{"x":0,"y":50,"width":1280,"height":720,"dpr":1.25}})")
    );
    const auto vis_false_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":6,"method":"viewport.setVisible","params":{"visible":false}})")
    );
    const auto vis_true_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":7,"method":"viewport.setVisible","params":{"visible":true}})")
    );
    const bool viewport_ok = rect_resp.value("ok", false) &&
                             vis_false_resp.value("ok", false) &&
                             vis_false_resp["result"].value("visible", true) == false &&
                             vis_true_resp.value("ok", false) &&
                             vis_true_resp["result"].value("visible", false) == true;

    // 5. Verify system.getDiagnostics & system.runQuickSystemTest
    const auto diag_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":8,"method":"system.getDiagnostics","params":{}})")
    );
    const auto qtest_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":9,"method":"system.runQuickSystemTest","params":{}})")
    );
    const bool diag_ok = diag_resp.value("ok", false) &&
                         diag_resp["result"].contains("gpuName") &&
                         diag_resp["result"].contains("storageMode");
    const bool qtest_ok = qtest_resp.value("ok", false) &&
                          qtest_resp["result"].value("passed", false) &&
                          qtest_resp["result"].contains("checks");

    // 6. Verify Phase 3A tagging.getState + playback.setRate / playback.setVolume RPCs
    const auto tag_state_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":10,"method":"tagging.getState","params":{}})")
    );
    const bool tagging_ok = tag_state_resp.value("ok", false) &&
                            tag_state_resp["result"].contains("board") &&
                            tag_state_resp["result"]["board"].contains("buttons") &&
                            tag_state_resp["result"].contains("clips") &&
                            tag_state_resp["result"].contains("suggestions");

    const auto rate_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":11,"method":"playback.setRate","params":{"rate":1.5}})")
    );
    const auto vol_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":12,"method":"playback.setVolume","params":{"volume":0.5,"muted":true}})")
    );
    const bool playback_ok = rate_resp.value("ok", false) &&
                             std::abs(rate_resp["result"].value("rate", 0.0) - 1.5) < 0.01 &&
                             vol_resp.value("ok", false) &&
                             std::abs(vol_resp["result"].value("volume", 0.0) - 0.5) < 0.02 &&
                             vol_resp["result"].value("muted", false) == true;

    // 7. Verify Phase 3B telestration.createObject (including magnifier), setSceneDimming, branding.setWatermark
    const auto create_mag_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":13,"method":"telestration.createObject","params":{"type":"magnifier","coords":{"x":0.5,"y":0.5,"zoomFactor":2.5},"timeMs":1000}})")
    );
    const auto dim_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":14,"method":"telestration.setSceneDimming","params":{"enabled":true,"opacity":0.5,"featherPx":40}})")
    );
    const auto wm_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":15,"method":"branding.setWatermark","params":{"enabled":true,"corner":"top_right","opacity":0.7,"scalePct":12}})")
    );
    const bool editor_ok = create_mag_resp.value("ok", false) &&
                           create_mag_resp["result"]["object"].value("object_type", std::string{}) == "magnifier" &&
                           dim_resp.value("ok", false) &&
                           dim_resp["result"]["dimming"].value("enabled", false) == true &&
                           wm_resp.value("ok", false) &&
                           wm_resp["result"]["watermark"].value("enabled", false) == true;

    // 8. Verify Phase 3C timeline.getSequence, timeline.setAudioDucking, timeline.setTransition
    const auto tl_seq_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":16,"method":"timeline.getSequence","params":{}})")
    );
    const auto tl_duck_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":17,"method":"timeline.setAudioDucking","params":{"enabled":true,"duckDb":-14,"attackMs":100,"releaseMs":300}})")
    );
    const auto tl_trans_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":18,"method":"timeline.setTransition","params":{"clipId":"demo_strip","edge":"in","type":"crossfade","durationMs":400}})")
    );
    const bool timeline_ok = tl_seq_resp.value("ok", false) &&
                             tl_seq_resp["result"].contains("tracks") &&
                             tl_seq_resp["result"]["tracks"].size() == 7 &&
                             tl_duck_resp.value("ok", false) &&
                             tl_duck_resp["result"].value("enabled", false) == true &&
                             tl_trans_resp.value("ok", false) &&
                             tl_trans_resp["result"]["transition"].value("type", std::string{}) == "crossfade";

    // 9. Verify Phase 4A board2d.getState, createDocument -> duplicateDocument -> deleteDocument (min-1 guard), applyFormation
    const auto b2d_get = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":19,"method":"board2d.getState","params":{}})")
    );
    const auto b2d_create = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":20,"method":"board2d.createDocument","params":{"titlePrefix":"Play"}})")
    );
    const auto b2d_dup = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":21,"method":"board2d.duplicateDocument","params":{}})")
    );
    const auto b2d_del1 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":22,"method":"board2d.deleteDocument","params":{}})")
    );
    const auto b2d_del2 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":23,"method":"board2d.deleteDocument","params":{}})")
    );
    const auto b2d_del_refused = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":24,"method":"board2d.deleteDocument","params":{}})")
    );
    const auto b2d_form = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":25,"method":"board2d.applyFormation","params":{"team":"home","preset":"4-3-3"}})")
    );
    const bool board2d_ok =
        b2d_get.value("ok", false) &&
        b2d_get["result"]["boards"].size() == 1 &&
        b2d_create.value("ok", false) &&
        b2d_create["result"]["boards"].size() == 2 &&
        b2d_dup.value("ok", false) &&
        b2d_dup["result"]["boards"].size() == 3 &&
        b2d_del1.value("ok", false) &&
        b2d_del1["result"]["boards"].size() == 2 &&
        b2d_del2.value("ok", false) &&
        b2d_del2["result"]["boards"].size() == 1 &&
        !b2d_del_refused.value("ok", true) &&
        b2d_del_refused["error"].value("code", std::string{}) == "MIN_BOARDS_REQUIRED" &&
        b2d_form.value("ok", false) &&
        b2d_form["result"]["activeBoard"]["steps"][0]["tokens"].size() >= 11;

    // 10. Verify Phase 4B report.getState ("en" default), report.updateConfig, and board2d.captureForReport -> storyboard increment
    const auto rep_get0 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":26,"method":"report.getState","params":{}})")
    );
    const size_t sb_before = rep_get0["result"]["storyboard"].size();
    const auto rep_upd = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":27,"method":"report.updateConfig","params":{"patch":{"matchTitle":"UCL Final","template":"dark_brief","outputLanguage":"id"}}})")
    );
    const auto b2d_cap = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":28,"method":"board2d.captureForReport","params":{}})")
    );
    const auto rep_get1 = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":29,"method":"report.getState","params":{}})")
    );
    const bool report_ok =
        rep_get0.value("ok", false) &&
        rep_get0["result"]["config"].value("outputLanguage", std::string{}) == "en" &&
        rep_upd.value("ok", false) &&
        rep_upd["result"]["config"].value("matchTitle", std::string{}) == "UCL Final" &&
        rep_upd["result"]["config"].value("template", std::string{}) == "dark_brief" &&
        rep_upd["result"]["config"].value("outputLanguage", std::string{}) == "id" &&
        b2d_cap.value("ok", false) &&
        rep_get1.value("ok", false) &&
        rep_get1["result"]["storyboard"].size() == (sb_before + 1);

    // 11. Verify METHOD_NOT_FOUND error handling
    const auto err_resp = nlohmann::json::parse(
        rpc.dispatchJson(R"({"id":30,"method":"nonexistent.method","params":{}})")
    );
    const bool err_ok = !err_resp.value("ok", true) &&
                        err_resp["error"].value("code", std::string{}) == "METHOD_NOT_FOUND";

    // 12. Verify --force-child-hwnd fallback selection logic explicitly
    V2HostConfig fallback_cfg = config;
    fallback_cfg.force_child_hwnd = true;
    const CompositionMode fallback_mode = V2HostWindow::selectCompositionMode(hw_caps, fallback_cfg);
    const bool fallback_ok = (fallback_mode == CompositionMode::ChildHwndFallback);

    // Restore original settings.json state
    if (prev_settings_bytes.has_value()) {
        (void)PortablePaths::atomicWriteText(settings_file, *prev_settings_bytes);
    } else {
        std::filesystem::remove(settings_file, ec);
    }

    const bool all_ok = wv2_present && ping_ok && boot_ok && reset_lang_ok &&
                        viewport_ok && diag_ok && qtest_ok && tagging_ok && playback_ok &&
                        editor_ok && timeline_ok && board2d_ok && report_ok && err_ok && fallback_ok;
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
                {"bootstrap_en_default", boot_ok},
                {"reset_language_tab", reset_lang_ok},
                {"viewport_rect_and_visible", viewport_ok},
                {"diagnostics", diag_ok},
                {"quick_system_test", qtest_ok},
                {"tagging_get_state", tagging_ok},
                {"playback_rate_and_volume", playback_ok},
                {"editor_telestration_magnifier_dimming_branding", editor_ok},
                {"timeline_sequence_ducking_transition", timeline_ok},
                {"board2d_crud_guard_and_formation", board2d_ok},
                {"report_default_en_config_and_storyboard", report_ok},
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
