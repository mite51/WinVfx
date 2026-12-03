cmake_minimum_required(VERSION 3.24)
project(WinVfx LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Link the MSVC C++ runtime statically in Release (/MT) so portable builds run
# on any Windows 11 x64 PC with zero Visual C++ Redistributable dependency.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

enable_testing()

set(WINVFX_COMMON_DEFS
    UNICODE
    _UNICODE
    NOMINMAX
    WIN32_LEAN_AND_MEAN
    WINRT_LEAN_AND_MEAN
)

set(WINVFX_COMMON_OPTS
    /W4
    /utf-8
    /permissive-
    /EHsc
    /bigobj
)

set(WINVFX_COMMON_LIBS
    d3d11
    dxgi
    dcomp
    d3dcompiler
    dwmapi
    windowsapp
    uiautomationcore
    ole32
    oleaut32
    user32
    gdi32
    shell32
    advapi32
    comctl32
    comdlg32
)

# Reusable Core Library
add_library(winvfx_core STATIC
    src/platform/WindowFilter.cpp
    src/platform/WindowMasker.cpp
    src/platform/TaskbarLocator.cpp
    src/platform/WindowTracker.cpp
    src/capture/D3DContext.cpp
    src/capture/FrameCache.cpp
    src/render/OverlayManager.cpp
    src/render/ClothSimulator.cpp
    src/render/EffectRenderer.cpp
    src/app/TransitionOrchestrator.cpp
    src/app/ConfigStore.cpp
    src/app/SettingsDialog.cpp
    src/app/TrayApp.cpp
)

target_include_directories(winvfx_core PUBLIC "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(winvfx_core PUBLIC ${WINVFX_COMMON_DEFS})
target_compile_options(winvfx_core PRIVATE ${WINVFX_COMMON_OPTS})
target_link_libraries(winvfx_core PUBLIC ${WINVFX_COMMON_LIBS})

# Tiny Pure-Win32 WH_CBT Hook DLL (synchronous pre-mask before ShowWindow)
add_library(WinVfxHook64 SHARED
    src/hook/CbtHook.cpp
)
target_include_directories(WinVfxHook64 PRIVATE "${CMAKE_SOURCE_DIR}/src")
target_compile_definitions(WinVfxHook64 PRIVATE ${WINVFX_COMMON_DEFS})
target_compile_options(WinVfxHook64 PRIVATE ${WINVFX_COMMON_OPTS})
target_link_libraries(WinVfxHook64 PRIVATE user32 kernel32)
target_link_options(WinVfxHook64 PRIVATE /SECTION:.shared,RWS)

# Grant ALL APPLICATION PACKAGES (S-1-15-2-1) and ALL RESTRICTED APPLICATION PACKAGES (S-1-15-2-2)
# Read+Execute so WH_CALLWNDPROC/WH_CBT can load into MSIX / AppContainer / LPAC Windows 11 apps
add_custom_command(TARGET WinVfxHook64 POST_BUILD
    COMMAND icacls "$<TARGET_FILE:WinVfxHook64>" /grant "*S-1-15-2-1:(RX)" /Q
    COMMAND icacls "$<TARGET_FILE:WinVfxHook64>" /grant "*S-1-15-2-2:(RX)" /Q
)

# Main Windows Desktop UX Application (System Tray)
add_executable(WinVfx WIN32
    src/app/main.cpp
    app.manifest
)
add_dependencies(WinVfx WinVfxHook64)
target_compile_options(WinVfx PRIVATE ${WINVFX_COMMON_OPTS})
target_link_libraries(WinVfx PRIVATE winvfx_core)

add_custom_command(TARGET WinVfx POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/shaders"
        "$<TARGET_FILE_DIR:WinVfx>/shaders"
)

# Phase 0 Validation Spike
add_executable(vfx_spike
    src/spike/main.cpp
    app.manifest
)
target_compile_definitions(vfx_spike PRIVATE ${WINVFX_COMMON_DEFS})
target_compile_options(vfx_spike PRIVATE ${WINVFX_COMMON_OPTS})
target_link_libraries(vfx_spike PRIVATE ${WINVFX_COMMON_LIBS})

add_custom_command(TARGET vfx_spike POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/shaders"
        "$<TARGET_FILE_DIR:vfx_spike>/shaders"
)

# Automated VSync Filmstrip & Blink Diagnostic Tool
add_executable(vfx_diag
    src/diag/main.cpp
    app.manifest
)
target_compile_definitions(vfx_diag PRIVATE ${WINVFX_COMMON_DEFS})
target_compile_options(vfx_diag PRIVATE ${WINVFX_COMMON_OPTS})
target_link_libraries(vfx_diag PRIVATE d3d11 dxgi dwmapi windowscodecs windowsapp ole32 user32 gdi32)

# Automated Unit & HLSL Shader Compilation Tests
add_executable(winvfx_tests
    tests/winvfx_tests.cpp
    app.manifest
)
target_compile_options(winvfx_tests PRIVATE ${WINVFX_COMMON_OPTS})
target_link_libraries(winvfx_tests PRIVATE winvfx_core)

add_custom_command(TARGET winvfx_tests POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        "${CMAKE_SOURCE_DIR}/shaders"
        "$<TARGET_FILE_DIR:winvfx_tests>/shaders"
)

add_test(NAME WinVfxUnitAndShaderTests COMMAND winvfx_tests)
