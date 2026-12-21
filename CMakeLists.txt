cmake_minimum_required(VERSION 3.24)

# Static CRT linking (/MT for Release, /MTd for Debug) must be configured before project()
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

project(SmoothGas VERSION 0.1.0 LANGUAGES C CXX)

include(CTest)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(WIN32 AND NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
    message(FATAL_ERROR "SmoothGas targets Windows x64 only. Configure with -A x64.")
endif()

# MinHook v1.3.3 static library (x64 uses HDE64 disassembler)
add_library(minhook STATIC
    third_party/minhook/src/buffer.c
    third_party/minhook/src/hook.c
    third_party/minhook/src/trampoline.c
    third_party/minhook/src/hde/hde64.c
)

target_include_directories(minhook PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/minhook/include
)

if(MSVC)
    target_compile_options(minhook PRIVATE /W0 /utf-8)
endif()

# Dear ImGui v1.91.8 static library (Win32 + DirectX 12 backend).
add_library(imgui STATIC
    third_party/imgui/imgui.cpp
    third_party/imgui/imgui_draw.cpp
    third_party/imgui/imgui_tables.cpp
    third_party/imgui/imgui_widgets.cpp
    third_party/imgui/backends/imgui_impl_win32.cpp
    third_party/imgui/backends/imgui_impl_dx12.cpp
)

target_include_directories(imgui PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui/backends
)

if(MSVC)
    target_compile_options(imgui PRIVATE /W0 /utf-8)
endif()

# SmoothGas plugin sources (DirectX 12 render backend).
set(SMOOTHGAS_SOURCES
    src/dllmain.cpp
    src/config.cpp
    src/gas_logic.cpp
    src/input_hook.cpp
    src/render_hook.cpp
    src/trainer_menu.cpp
    src/overlay_skins.cpp
    src/vehicle_detection.cpp
)

set(SMOOTHGAS_HEADERS
    src/config.h
    src/gas_logic.h
    src/gameinput_state.h
    src/input_hook.h
    src/render_hook.h
    src/trainer_menu.h
    src/overlay_skins.h
    src/vehicle_control_gate.h
    src/vehicle_detection.h
)

add_library(SmoothGas SHARED
    ${SMOOTHGAS_SOURCES}
    ${SMOOTHGAS_HEADERS}
)

# Rename output dynamic library to .asi for ASI loaders
set_target_properties(SmoothGas PROPERTIES
    OUTPUT_NAME "SmoothGas"
    PREFIX ""
    SUFFIX ".asi"
)

target_include_directories(SmoothGas PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/simpleini
)

target_link_libraries(SmoothGas PRIVATE
    minhook
    imgui
)

target_compile_definitions(SmoothGas PRIVATE
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    UNICODE
    _UNICODE
    SI_NO_CONVERSION
    SMOOTHGAS_VERSION_STR="${PROJECT_VERSION}"
)

if(MSVC)
    target_compile_options(SmoothGas PRIVATE
        /W4
        /permissive-
        /utf-8
        /EHsc
        /MP
    )
    target_link_libraries(SmoothGas PRIVATE
        kernel32
        user32
        d3d12
        dxgi
        dwmapi
    )
endif()

if(BUILD_TESTING)
    add_executable(SmoothGasGasInputTests
        src/gas_logic.cpp
        tests/gas_input_tests.cpp
    )
    target_include_directories(SmoothGasGasInputTests PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src
    )
    add_test(NAME SmoothGasGasInputTests COMMAND SmoothGasGasInputTests)
endif()
