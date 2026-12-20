cmake_minimum_required(VERSION 3.20)
project(OpenWarp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(NOMINMAX)

# 1. OpenWarp ReShade 6.8.0 Add-on (OpenWarp.addon64) — Real NVIDIA Reflex 2 + HLSL Fallback!
set(NGX_SDK_DIR "${CMAKE_SOURCE_DIR}/../reference/reflex2-warp-lab/deps/Streamline/external/ngx-sdk")
if(EXISTS "${CMAKE_SOURCE_DIR}/deps/reshade/include/reshade.hpp" AND
   EXISTS "${CMAKE_SOURCE_DIR}/deps/imgui/imgui.h" AND
   EXISTS "${NGX_SDK_DIR}/include/nvsdk_ngx.h")
    add_library(OpenWarpAddon SHARED
        src/addon/openwarp_addon.cpp
        src/addon/dx12_warp.cpp
        src/addon/hud_ui.cpp
        src/latewarp/latewarp.cpp
        src/input/raw_mouse.cpp
        src/common/logger.cpp
    )
    target_include_directories(OpenWarpAddon PRIVATE
        "${CMAKE_SOURCE_DIR}/deps/reshade/include"
        "${CMAKE_SOURCE_DIR}/deps/imgui"
        "${NGX_SDK_DIR}/include"
    )
    target_link_libraries(OpenWarpAddon PRIVATE
        "${NGX_SDK_DIR}/lib/Windows_x86_64/nvsdk_ngx_d.lib"
        d3d12 dxgi d3dcompiler user32 advapi32
    )
    set_target_properties(OpenWarpAddon PROPERTIES
        OUTPUT_NAME "OpenWarp"
        SUFFIX ".addon64"
        RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
    )
endif()

# 2. Standalone DX12 Proxy DLL (dxgi.dll) — Experimental standalone mode
add_library(dxgi SHARED
    src/common/config.cpp
    src/common/logger.cpp
    src/input/raw_mouse.cpp
    src/warp/warp_pipeline.cpp
    src/proxy/dxgi_proxy.cpp
    src/proxy/dxgi.def
)
target_link_libraries(dxgi PRIVATE d3d12 d3dcompiler)
set_target_properties(dxgi PROPERTIES
    OUTPUT_NAME "dxgi"
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
add_custom_command(TARGET dxgi POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/openwarp.ini"
        "$<TARGET_FILE_DIR:dxgi>/openwarp.ini"
)

# 3. DX12 3D Test Sandbox (OpenWarpSandbox.exe)
add_executable(OpenWarpSandbox WIN32
    src/sandbox/main.cpp
)
target_link_libraries(OpenWarpSandbox PRIVATE d3d12 dxgi d3dcompiler)
set_target_properties(OpenWarpSandbox PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
