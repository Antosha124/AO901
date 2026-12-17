@echo off
setlocal
set CC=gcc
set CFLAGS=-std=c11 -O3 -march=native -Wall -Wextra

echo [AO901] Compiling minivm.exe...
%CC% %CFLAGS% src\main.c src\cpu.c src\mmio.c src\console.c -o minivm.exe
if errorlevel 1 (
    echo [AO901] Build failed!
    exit /b 1
)
echo [AO901] Built minivm.exe successfully.
