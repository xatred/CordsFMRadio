@echo off
setlocal
echo === Building CordsFMRadio.asi (x64 Release) ===

where cmake >nul 2>&1
if errorlevel 1 (
    echo [ERROR] CMake not found. Install Visual Studio Build Tools with C++ and CMake.
    exit /b 1
)

cmake -B build -A x64 -DCMAKE_BUILD_TYPE=Release
if errorlevel 1 exit /b 1

cmake --build build --config Release
if errorlevel 1 exit /b 1

echo.
echo Done! Copy these into VODKA's mods\ folder:
echo   build\Release\CordsFMRadio.asi
echo   build\Release\CordsFMRadio.ini
echo   build\Release\CordsFMRadio\music\  ^(drop your .mp3 files here^)
pause
