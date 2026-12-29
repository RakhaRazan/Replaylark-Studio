cmake_minimum_required(VERSION 3.25)

project(Replaylark VERSION 1.0.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "Replaylark v1.0.0 targets Windows 10/11 x64 MSVC.")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Phase 1 dependencies
find_package(nlohmann_json CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(unofficial-sqlite3 CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(glfw3 CONFIG REQUIRED)
find_package(glad CONFIG REQUIRED)
find_package(imgui CONFIG REQUIRED)
find_package(Freetype REQUIRED)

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
    src/core/CommandStack.cpp
    src/core/SettingsManager.cpp
    src/core/LocalizationManager.cpp
    src/core/Logger.cpp
    src/data/ProjectDatabase.cpp
    src/data/ProjectMigrator.cpp
    src/data/CodingBoardSerializer.cpp
    src/data/StatePresetStore.cpp
    src/data/XmlInterchange.cpp
)

replaylark_apply_common_options(ReplaylarkCoreLib)

target_include_directories(ReplaylarkCoreLib PUBLIC
    "${CMAKE_SOURCE_DIR}/src"
)

target_link_libraries(ReplaylarkCoreLib PUBLIC
    nlohmann_json::nlohmann_json
    spdlog::spdlog
    unofficial::sqlite3::sqlite3
    dxgi
    dwmapi
    shell32
    ole32
    shlwapi
    user32
    gdi32
    dbghelp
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
# Target 2: Core Application -> <master_root>/runtime/ReplaylarkCore.exe
# ---------------------------------------------------------------------------
add_executable(ReplaylarkCore WIN32
    src/main.cpp
    src/render/GlContextManager.cpp
    src/ui/ThemeManager.cpp
    src/ui/HardwareStatusBar.cpp
    src/ui/StudioSettingsModal.cpp
    src/ui/AppShell.cpp
    assets/app.rc
)

replaylark_apply_common_options(ReplaylarkCore)

target_link_libraries(ReplaylarkCore PRIVATE
    ReplaylarkCoreLib
    glfw
    glad::glad
    imgui::imgui
    Freetype::Freetype
    opengl32
    windowscodecs
    psapi
)

set_target_properties(ReplaylarkCore PROPERTIES
    OUTPUT_NAME "ReplaylarkCore"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_SOURCE_DIR}/runtime"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_SOURCE_DIR}/runtime"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}/runtime"
)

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
