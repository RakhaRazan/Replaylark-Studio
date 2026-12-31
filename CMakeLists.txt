cmake_minimum_required(VERSION 3.25)

project(Replaylark VERSION 2.0.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "Replaylark v2.0.0 targets Windows 10/11 x64 MSVC.")
endif()

option(REPLAYLARK_BUILD_LEGACY_IMGUI "Build legacy Dear ImGui desktop shell into ReplaylarkCore" OFF)
option(REPLAYLARK_BUILD_V2 "Build standalone ReplaylarkV2 dev host target" OFF)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Phase 1 dependencies
include(FetchContent)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(glfw3 CONFIG REQUIRED)
find_package(glad CONFIG REQUIRED)
if(REPLAYLARK_BUILD_LEGACY_IMGUI)
    find_package(imgui CONFIG REQUIRED)
endif()
find_package(Freetype REQUIRED)
find_package(FFMPEG REQUIRED)
find_package(OpenCV CONFIG REQUIRED)
find_path(HPDF_INCLUDE_DIR NAMES hpdf.h REQUIRED)
find_library(HPDF_LIBRARY NAMES hpdf libhpdf hpdfs libhpdfs REQUIRED)

# Phase 7: Prebuilt ONNX Runtime DirectML + DirectML Redistributable (NuGet .nupkg = .zip)
FetchContent_Declare(
    onnxruntime_directml
    URL "https://www.nuget.org/api/v2/package/Microsoft.ML.OnnxRuntime.DirectML/1.24.4"
    DOWNLOAD_NAME "Microsoft.ML.OnnxRuntime.DirectML.1.24.4.zip"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_Declare(
    directml_redist
    URL "https://www.nuget.org/api/v2/package/Microsoft.AI.DirectML/1.15.4"
    DOWNLOAD_NAME "Microsoft.AI.DirectML.1.15.4.zip"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_Declare(
    webview2_sdk
    URL "https://www.nuget.org/api/v2/package/Microsoft.Web.WebView2/1.0.4443.33"
    DOWNLOAD_NAME "Microsoft.Web.WebView2.1.0.4443.33.zip"
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
FetchContent_MakeAvailable(onnxruntime_directml directml_redist webview2_sdk)

set(REPLAYLARK_ORT_INCLUDE_DIR "${onnxruntime_directml_SOURCE_DIR}/build/native/include")
set(REPLAYLARK_ORT_LIB "${onnxruntime_directml_SOURCE_DIR}/runtimes/win-x64/native/onnxruntime.lib")
set(REPLAYLARK_ORT_DLL "${onnxruntime_directml_SOURCE_DIR}/runtimes/win-x64/native/onnxruntime.dll")
set(REPLAYLARK_DML_DLL "${directml_redist_SOURCE_DIR}/bin/x64-win/DirectML.dll")
set(REPLAYLARK_WV2_INCLUDE_DIR "${webview2_sdk_SOURCE_DIR}/build/native/include")
set(REPLAYLARK_WV2_STATIC_LIB "${webview2_sdk_SOURCE_DIR}/build/native/x64/WebView2LoaderStatic.lib")

function(replaylark_apply_common_options target_name)
    target_compile_definitions(${target_name} PRIVATE
        UNICODE
        _UNICODE
        NOMINMAX
        WIN32_LEAN_AND_MEAN
        WINVER=0x0A00
        _WIN32_WINNT=0x0A00
    )

    if(MSVC)
        target_compile_options(${target_name} PRIVATE
            /utf-8
            /W4
            /EHsc
            /permissive-
            $<$<CONFIG:Release>:/O2;/GL;/DNDEBUG>
        )
        target_link_options(${target_name} PRIVATE
            $<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF>
        )
    endif()
endfunction()

# ---------------------------------------------------------------------------
# Shared Core + Data Static Library (linked by ReplaylarkCore and unit tests)
# ---------------------------------------------------------------------------
add_library(ReplaylarkCoreLib STATIC
    src/core/Clock.cpp
    src/core/PortablePaths.cpp
    src/core/HardwareCapabilities.cpp
    src/core/ThreadPool.cpp
    src/core/BackgroundJobManager.cpp
    src/core/CommandStack.cpp
    src/core/SettingsManager.cpp
    src/core/LocalizationManager.cpp
    src/core/Logger.cpp
    src/data/ProjectDatabase.cpp
    src/data/ProjectMigrator.cpp
    src/data/CodingBoardSerializer.cpp
    src/data/StatePresetStore.cpp
    src/data/XmlInterchange.cpp
    src/data/ProjectSession.cpp
    src/tagging/CodingBoardModel.cpp
    src/tagging/HotkeyRouter.cpp
    src/tagging/ClipManager.cpp
    src/tagging/ClipSorterFilter.cpp
    src/media/MediaProbe.cpp
    src/media/PacketIndex.cpp
    src/media/HwAccelContext.cpp
    src/media/FrameRingBuffer.cpp
    src/media/PlaybackClock.cpp
    src/media/VideoDecoder.cpp
    src/media/AudioDecoder.cpp
    src/media/AudioEngine.cpp
    src/media/AudioMasterBus.cpp
    src/media/DecoderPool.cpp
    src/media/VoiceOverRecorder.cpp
    src/media/ProxyGenerator.cpp
    src/media/ThumbnailStripGen.cpp
    src/media/WaveformExtractor.cpp
    src/vision/PitchModel.cpp
    src/vision/HomographySolver.cpp
    src/vision/PitchAutoDetector.cpp
    src/vision/CameraMotionTracker.cpp
    src/vision/VideoStabilizer.cpp
    src/vision/TurfSegmentation.cpp
    src/vision/ClassicalTracker.cpp
    src/vision/ByteTracker.cpp
    src/vision/OnnxDetectorTracker.cpp
    src/vision/TrackKeyframeEditor.cpp
    src/telestration/AnimationEvaluator.cpp
    src/telestration/SnappingGuides.cpp
    src/telestration/SceneGraph.cpp
    src/telestration/objects/PlayerRingObject.cpp
    src/telestration/objects/SpotlightObject.cpp
    src/telestration/objects/ArrowPathObject.cpp
    src/telestration/objects/ZonePolygonObject.cpp
    src/telestration/objects/RulerMeasureObject.cpp
    src/telestration/objects/OffsideLineObject.cpp
    src/telestration/objects/ConnectedLineObject.cpp
    src/telestration/objects/TextCalloutObject.cpp
    src/telestration/objects/MagnifierObject.cpp
    src/timeline/SequenceModel.cpp
    src/effects/KeyframeCurve.cpp
    src/effects/EffectStack.cpp
    src/timeline/TimeRemapper.cpp
    src/timeline/TimelineOperations.cpp
    src/timeline/TimelineSnapIndex.cpp
    src/timeline/EditAlgebra.cpp
    src/timeline/TitleCardBuilder.cpp
    src/render/Transform2D.cpp
    src/render/VideoEncoder.cpp
    src/board2d/BoardDocument.cpp
    src/board2d/BoardAnimator.cpp
    src/board2d/BoardExporter.cpp
    src/third_party/qrcodegen/qrcodegen.cpp
    src/report/ReportDataAggregator.cpp
    src/report/ReportSnapshotter.cpp
    src/report/PdfReportWriter.cpp
)

replaylark_apply_common_options(ReplaylarkCoreLib)

target_compile_definitions(ReplaylarkCoreLib PUBLIC
    REPLAYLARK_HAS_ONNXRUNTIME=1
)

target_include_directories(ReplaylarkCoreLib PUBLIC
    "${CMAKE_SOURCE_DIR}/src"
)

target_include_directories(ReplaylarkCoreLib SYSTEM PUBLIC
    ${FFMPEG_INCLUDE_DIRS}
    ${OpenCV_INCLUDE_DIRS}
    ${HPDF_INCLUDE_DIR}
    "${REPLAYLARK_ORT_INCLUDE_DIR}"
)

target_link_libraries(ReplaylarkCoreLib PUBLIC
    nlohmann_json::nlohmann_json
    spdlog::spdlog
    unofficial::sqlite3::sqlite3
    Freetype::Freetype
    ${FFMPEG_LIBRARIES}
    ${OpenCV_LIBS}
    ${HPDF_LIBRARY}
    "${REPLAYLARK_ORT_LIB}"
    dxgi
    dwmapi
    shell32
    ole32
    shlwapi
    user32
    gdi32
    dbghelp
)

add_custom_command(TARGET ReplaylarkCoreLib POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/runtime"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${REPLAYLARK_ORT_DLL}"
        "${REPLAYLARK_DML_DLL}"
        "${CMAKE_SOURCE_DIR}/runtime"
    COMMENT "Copying ONNX Runtime and DirectML DLLs to ./runtime/"
)

# ---------------------------------------------------------------------------
# Target 1: Thin Root Launcher -> <master_root>/Replaylark.exe
# ---------------------------------------------------------------------------
add_executable(Replaylark WIN32
    src/launcher/launcher.cpp
    assets/app.rc
)

replaylark_apply_common_options(Replaylark)

target_link_libraries(Replaylark PRIVATE
    kernel32
    user32
    shell32
)

set_target_properties(Replaylark PROPERTIES
    OUTPUT_NAME "Replaylark"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}"
)

# ---------------------------------------------------------------------------
# Target 2: Core Application (v2.0.0 Hybrid WebView2 + OpenGL 3.3 Studio)
#           -> <master_root>/runtime/ReplaylarkCore.exe
# ---------------------------------------------------------------------------
set(REPLAYLARK_CORE_SOURCES
    src/main.cpp
    src/bridge/RpcDispatcher.cpp
    src/bridge/V2SessionBridge.cpp
    src/v2/V2HostWindow.cpp
    src/core/AnalystShowcase.cpp
    src/core/DemoAssetGenerator.cpp
    src/core/MatchMomentScanner.cpp
    src/core/SamplesSelfTest.cpp
    src/render/GlContextManager.cpp
    src/render/ShaderLibrary.cpp
    src/render/FrameCompositor.cpp
    src/render/OffscreenRenderer.cpp
    src/render/ExportJobQueue.cpp
    src/render/DualScreenPresenter.cpp
    assets/app.rc
)

if(REPLAYLARK_BUILD_LEGACY_IMGUI)
    list(APPEND REPLAYLARK_CORE_SOURCES
        src/ui/ThemeManager.cpp
        src/ui/ToastManager.cpp
        src/ui/HardwareStatusBar.cpp
        src/ui/StudioSettingsModal.cpp
        src/ui/QuickStartModal.cpp
        src/ui/CommandPaletteModal.cpp
        src/ui/StartScreenPanel.cpp
        src/ui/GuidedTourOverlay.cpp
        src/ui/ViewportCanvas.cpp
        src/ui/CodingBoardPanel.cpp
        src/ui/ClipListPanel.cpp
        src/ui/LineupOverlayPanel.cpp
        src/ui/DrawingToolbar.cpp
        src/ui/InspectorPanel.cpp
        src/ui/TimelinePanel.cpp
        src/ui/RenderExportDialog.cpp
        src/ui/Board2DPanel.cpp
        src/ui/PdfReportPanel.cpp
        src/ui/AppShell.cpp
    )
endif()

add_executable(ReplaylarkCore WIN32
    ${REPLAYLARK_CORE_SOURCES}
    assets/app.rc
)

replaylark_apply_common_options(ReplaylarkCore)

target_compile_definitions(ReplaylarkCore PRIVATE
    REPLAYLARK_HAS_ONNXRUNTIME=1
    $<$<BOOL:${REPLAYLARK_BUILD_LEGACY_IMGUI}>:REPLAYLARK_BUILD_LEGACY_IMGUI=1>
)

target_include_directories(ReplaylarkCore SYSTEM PRIVATE
    "${REPLAYLARK_WV2_INCLUDE_DIR}"
)

target_link_libraries(ReplaylarkCore PRIVATE
    ReplaylarkCoreLib
    glfw
    glad::glad
    $<$<BOOL:${REPLAYLARK_BUILD_LEGACY_IMGUI}>:imgui::imgui>
    Freetype::Freetype
    "${REPLAYLARK_WV2_STATIC_LIB}"
    dcomp
    d3d11
    opengl32
    windowscodecs
    comdlg32
    version
    shlwapi
    psapi
)

set_target_properties(ReplaylarkCore PROPERTIES
    OUTPUT_NAME "ReplaylarkCore"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/runtime"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/runtime"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/runtime"
)

# Copy FFmpeg and LGPL codec runtime DLLs into ./runtime/ on build.
if(DEFINED _VCPKG_INSTALLED_DIR)
    set(_REPLAYLARK_VCPKG_BIN "${_VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
elseif(DEFINED VCPKG_INSTALLED_DIR)
    set(_REPLAYLARK_VCPKG_BIN "${VCPKG_INSTALLED_DIR}/${VCPKG_TARGET_TRIPLET}/bin")
endif()

if(DEFINED _REPLAYLARK_VCPKG_BIN AND EXISTS "${_REPLAYLARK_VCPKG_BIN}")
    file(GLOB _REPLAYLARK_FFMPEG_DLLS
        "${_REPLAYLARK_VCPKG_BIN}/avcodec*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/avformat*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/avutil*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/avfilter*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/swscale*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/swresample*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/openh264*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/dav1d*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/opencv_*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/hpdf*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/zlib*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/jpeg*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/libpng*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/libprotobuf*.dll"
        "${_REPLAYLARK_VCPKG_BIN}/abseil_dll.dll"
    )
    if(_REPLAYLARK_FFMPEG_DLLS)
        add_custom_command(TARGET ReplaylarkCore POST_BUILD
            COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_SOURCE_DIR}/runtime"
            COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${_REPLAYLARK_FFMPEG_DLLS}
                "${CMAKE_SOURCE_DIR}/runtime"
            COMMENT "Copying FFmpeg and OpenCV runtime DLLs to ./runtime/"
        )
    endif()
endif()

# ---------------------------------------------------------------------------
# Unit Tests (CTest / GoogleTest)
# ---------------------------------------------------------------------------
enable_testing()

add_executable(test_coding_board_xml
    tests/test_coding_board_xml.cpp
)

replaylark_apply_common_options(test_coding_board_xml)

target_link_libraries(test_coding_board_xml PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_coding_board_xml
    COMMAND test_coding_board_xml
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_packet_index_vfr
    tests/test_packet_index_vfr.cpp
)

replaylark_apply_common_options(test_packet_index_vfr)

target_link_libraries(test_packet_index_vfr PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_packet_index_vfr
    COMMAND test_packet_index_vfr
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_tagging_engine
    tests/test_tagging_engine.cpp
)

replaylark_apply_common_options(test_tagging_engine)

target_link_libraries(test_tagging_engine PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_tagging_engine
    COMMAND test_tagging_engine
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_homography_accuracy
    tests/test_homography_accuracy.cpp
)

replaylark_apply_common_options(test_homography_accuracy)

target_link_libraries(test_homography_accuracy PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_homography_accuracy
    COMMAND test_homography_accuracy
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_telestration_scene
    tests/test_telestration_scene.cpp
)

replaylark_apply_common_options(test_telestration_scene)

target_link_libraries(test_telestration_scene PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_telestration_scene
    COMMAND test_telestration_scene
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_time_remapper_stopframe
    tests/test_time_remapper_stopframe.cpp
)

replaylark_apply_common_options(test_time_remapper_stopframe)

target_link_libraries(test_time_remapper_stopframe PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_time_remapper_stopframe
    COMMAND test_time_remapper_stopframe
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_board2d_and_report
    tests/test_board2d_and_report.cpp
)

replaylark_apply_common_options(test_board2d_and_report)

target_link_libraries(test_board2d_and_report PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_board2d_and_report
    COMMAND test_board2d_and_report
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_onnx_bytetrack
    tests/test_onnx_bytetrack.cpp
)

replaylark_apply_common_options(test_onnx_bytetrack)

target_link_libraries(test_onnx_bytetrack PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

# Copy pinned ONNX Runtime + DirectML DLLs next to the test binary so Windows
# loader resolves our 1.24.4 DLL before C:\Windows\System32\onnxruntime.dll.
add_custom_command(TARGET test_onnx_bytetrack POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${REPLAYLARK_ORT_DLL}"
        "${REPLAYLARK_DML_DLL}"
        "$<TARGET_FILE_DIR:test_onnx_bytetrack>"
    COMMENT "Copying ONNX Runtime and DirectML DLLs next to test_onnx_bytetrack"
)

add_test(
    NAME test_onnx_bytetrack
    COMMAND test_onnx_bytetrack
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_i18n_parity
    tests/test_i18n_parity.cpp
)

replaylark_apply_common_options(test_i18n_parity)

target_link_libraries(test_i18n_parity PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_i18n_parity
    COMMAND test_i18n_parity
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_hw_fallback_probe
    tests/test_hw_fallback_probe.cpp
)

replaylark_apply_common_options(test_hw_fallback_probe)

target_link_libraries(test_hw_fallback_probe PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_custom_command(TARGET test_hw_fallback_probe POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${REPLAYLARK_ORT_DLL}"
        "${REPLAYLARK_DML_DLL}"
        "$<TARGET_FILE_DIR:test_hw_fallback_probe>"
    COMMENT "Copying ONNX Runtime and DirectML DLLs next to test_hw_fallback_probe"
)

add_test(
    NAME test_hw_fallback_probe
    COMMAND test_hw_fallback_probe
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_v2_broadcast_visuals
    tests/test_v2_broadcast_visuals.cpp
)

replaylark_apply_common_options(test_v2_broadcast_visuals)

target_link_libraries(test_v2_broadcast_visuals PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_v2_broadcast_visuals
    COMMAND test_v2_broadcast_visuals
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_v2_time_camera_audio
    tests/test_v2_time_camera_audio.cpp
)

replaylark_apply_common_options(test_v2_time_camera_audio)

target_link_libraries(test_v2_time_camera_audio PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_v2_time_camera_audio
    COMMAND test_v2_time_camera_audio
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_e1_playback_engine
    tests/test_e1_playback_engine.cpp
)

replaylark_apply_common_options(test_e1_playback_engine)

target_link_libraries(test_e1_playback_engine PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_e1_playback_engine
    COMMAND test_e1_playback_engine
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_e2_timeline_algebra
    tests/test_e2_timeline_algebra.cpp
)

replaylark_apply_common_options(test_e2_timeline_algebra)

target_link_libraries(test_e2_timeline_algebra PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_e2_timeline_algebra
    COMMAND test_e2_timeline_algebra
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_e3_effects_audio
    tests/test_e3_effects_audio.cpp
)

replaylark_apply_common_options(test_e3_effects_audio)

target_link_libraries(test_e3_effects_audio PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_e3_effects_audio
    COMMAND test_e3_effects_audio
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_e4_gizmo_shaders
    tests/test_e4_gizmo_shaders.cpp
)

replaylark_apply_common_options(test_e4_gizmo_shaders)

target_link_libraries(test_e4_gizmo_shaders PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_e4_gizmo_shaders
    COMMAND test_e4_gizmo_shaders
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

add_executable(test_e5_bgtasks_vidstab
    tests/test_e5_bgtasks_vidstab.cpp
)

replaylark_apply_common_options(test_e5_bgtasks_vidstab)

target_link_libraries(test_e5_bgtasks_vidstab PRIVATE
    ReplaylarkCoreLib
    GTest::gtest_main
)

add_test(
    NAME test_e5_bgtasks_vidstab
    COMMAND test_e5_bgtasks_vidstab
    WORKING_DIRECTORY "${CMAKE_SOURCE_DIR}"
)

set_tests_properties(test_coding_board_xml test_packet_index_vfr test_tagging_engine test_homography_accuracy test_telestration_scene test_time_remapper_stopframe test_board2d_and_report test_onnx_bytetrack test_i18n_parity test_hw_fallback_probe test_v2_broadcast_visuals test_v2_time_camera_audio test_e1_playback_engine test_e2_timeline_algebra test_e3_effects_audio test_e4_gizmo_shaders test_e5_bgtasks_vidstab PROPERTIES
    ENVIRONMENT "PATH=${CMAKE_SOURCE_DIR}/runtime;$ENV{PATH}"
)

# ---------------------------------------------------------------------------
# Target 3 (Optional Dev Host): ReplaylarkV2 -> build/<preset>/ReplaylarkV2.exe
# Production v2.0.0 runs directly through Replaylark.exe -> runtime/ReplaylarkCore.exe.
# ---------------------------------------------------------------------------
if(REPLAYLARK_BUILD_V2)

    add_executable(ReplaylarkV2 WIN32
        src/bridge/RpcDispatcher.cpp
        src/bridge/V2SessionBridge.cpp
        src/core/MatchMomentScanner.cpp
        src/render/GlContextManager.cpp
        src/render/ShaderLibrary.cpp
        src/render/FrameCompositor.cpp
        src/render/OffscreenRenderer.cpp
        src/render/ExportJobQueue.cpp
        src/v2/V2HostWindow.cpp
        src/v2/main_v2.cpp
        assets/app.rc
    )

    replaylark_apply_common_options(ReplaylarkV2)

    target_include_directories(ReplaylarkV2 SYSTEM PRIVATE
        "${REPLAYLARK_WV2_INCLUDE_DIR}"
    )

    target_link_libraries(ReplaylarkV2 PRIVATE
        ReplaylarkCoreLib
        glad::glad
        glfw
        "${REPLAYLARK_WV2_STATIC_LIB}"
        dcomp
        d3d11
        opengl32
        version
        shlwapi
        psapi
    )

    add_custom_command(TARGET ReplaylarkV2 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
            "${REPLAYLARK_ORT_DLL}"
            "${REPLAYLARK_DML_DLL}"
            "$<TARGET_FILE_DIR:ReplaylarkV2>"
        COMMENT "Copying ONNX Runtime and DirectML DLLs next to ReplaylarkV2"
    )
endif()
