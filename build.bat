@echo off
setlocal
cd /d "%~dp0"

powershell -NoProfile -ExecutionPolicy Bypass -File scripts\fetch.ps1 || goto :fail

set "VSWHERE=%ProgramFiles(x86)%\Microsoft Visual Studio\Installer\vswhere.exe"
set "VS="
for /f "usebackq delims=" %%i in (`"%VSWHERE%" -latest -products * -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath`) do set "VS=%%i"
if not defined VS (
    echo Visual Studio 2022 Build Tools with the C++ workload are required.
    goto :fail
)
set "CMAKE=%VS%\Common7\IDE\CommonExtensions\Microsoft\CMake\CMake\bin\cmake.exe"
if not exist "%CMAKE%" set "CMAKE=cmake"

"%CMAKE%" -S . -B build -A x64 || goto :fail
"%CMAKE%" --build build --config Release || goto :fail
echo.
echo Build OK: build\Release\FaceRestore.exe
exit /b 0

:fail
echo Build FAILED.
exit /b 1
