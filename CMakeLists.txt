cmake_minimum_required(VERSION 3.20)
project(OpenWarp LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
add_compile_definitions(NOMINMAX)

# 1. OpenWarp Drop-In DX12 Proxy DLL (dxgi.dll)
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

# Copy openwarp.ini next to dxgi.dll after build
add_custom_command(TARGET dxgi POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/openwarp.ini"
        "$<TARGET_FILE_DIR:dxgi>/openwarp.ini"
)

# 2. OpenWarp DX12 3D Test Sandbox (OpenWarpSandbox.exe)
add_executable(OpenWarpSandbox WIN32
    src/sandbox/main.cpp
)

target_link_libraries(OpenWarpSandbox PRIVATE d3d12 dxgi d3dcompiler)
set_target_properties(OpenWarpSandbox PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
)
