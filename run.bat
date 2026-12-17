@echo off
setlocal
cd /d "%~dp0"
if not exist minivm.exe (
    call build.bat
    if errorlevel 1 (
        pause
        exit /b 1
    )
)
if not exist guest\Image (
    python scripts\prepare_guest.py --mem 64
    if errorlevel 1 (
        pause
        exit /b 1
    )
)
minivm.exe --kernel guest\Image --dtb guest\rv32.dtb --mem 64
if errorlevel 1 pause
