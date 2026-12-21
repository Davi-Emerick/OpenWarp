cmake_minimum_required(VERSION 3.20)
project(OpenWarp VERSION 1.0.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
    _CRT_SECURE_NO_WARNINGS
)

set(RESHADE_INC "${CMAKE_SOURCE_DIR}/deps/reshade/include")
set(IMGUI_INC   "${CMAKE_SOURCE_DIR}/deps/imgui")
set(NGX_DIR     "${CMAKE_SOURCE_DIR}/deps/ngx-sdk")

if(NOT EXISTS "${RESHADE_INC}/reshade.hpp")
    message(FATAL_ERROR "Missing ReShade 6.8.0 SDK headers at ${RESHADE_INC}/reshade.hpp")
endif()
if(NOT EXISTS "${IMGUI_INC}/imgui.h")
    message(FATAL_ERROR "Missing Dear ImGui 1.92.5 headers at ${IMGUI_INC}/imgui.h")
endif()
if(NOT EXISTS "${NGX_DIR}/include/nvsdk_ngx.h")
    message(FATAL_ERROR "Missing NVIDIA NGX SDK at ${NGX_DIR}/include/nvsdk_ngx.h")
endif()

add_library(OpenWarp SHARED
    src/openwarp.cpp
    src/latewarp.cpp
)

target_include_directories(OpenWarp PRIVATE
    "${CMAKE_SOURCE_DIR}/src"
    "${RESHADE_INC}"
    "${IMGUI_INC}"
    "${NGX_DIR}/include"
)

if(MSVC)
    target_compile_options(OpenWarp PRIVATE /W3 /permissive- /EHsc /O2)
endif()

target_link_libraries(OpenWarp PRIVATE
    "${NGX_DIR}/lib/Windows_x86_64/nvsdk_ngx_d.lib"
    d3d12
    d3dcompiler
    dxgi
    dxguid
    gdi32
    user32
    advapi32
    version
)

set_target_properties(OpenWarp PROPERTIES
    OUTPUT_NAME "OpenWarp"
    SUFFIX ".addon64"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
