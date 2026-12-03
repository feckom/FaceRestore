@echo off
cd /d "%~dp0"
if not exist build\Release\FaceRestore.exe (
    call "%~dp0build.bat" || exit /b 1
)
start "" build\Release\FaceRestore.exe %*
