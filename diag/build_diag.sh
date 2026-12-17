#!/bin/sh
# Builds ../hantek_diag.exe (64-bit Windows, needs nothing but Windows).
# Linux/WSL: apt install gcc-mingw-w64-x86-64; MSYS2 MINGW64 shell: CC64=gcc
set -e
cd "$(dirname "$0")"
CC64=${CC64:-x86_64-w64-mingw32-gcc}
"$CC64" -O2 -s -Wall -Wextra -static-libgcc -o ../hantek_diag.exe hantek_diag.c -lsetupapi -lcfgmgr32
echo "Built hantek_diag.exe"
