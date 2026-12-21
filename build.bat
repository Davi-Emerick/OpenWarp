@echo off
rem Builds OpenWarp ReShade 6.8.0 Add-on: build\bin\Release\OpenWarp.addon64
setlocal

cd /d "%~dp0"
cmake -S . -B build -G "Visual Studio 17 2022" -A x64 || exit /b 1
cmake --build build --config Release || exit /b 1

echo.
echo Built %~dp0build\bin\Release\OpenWarp.addon64
echo Copy OpenWarp.addon64 and nvngx_latewarp.dll next to ReShade 6.8.0 dxgi.dll in your game folder.
