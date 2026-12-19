#!/bin/bash
# Build the single self-contained MiniOS Chat Windows client (x86-64 GUI exe).
#
#   ./build.sh            -> chat_win.exe
#
# Only Windows system DLLs are imported (KERNEL32, USER32, msvcrt, WS2_32,
# IPHLPAPI), so the exe runs on any Windows 7+ machine with no runtime to install.
set -e
cd "$(dirname "$0")"

x86_64-w64-mingw32-gcc -O2 -s -municode -Wall -Wextra \
    -o chat_win.exe chat_win.c \
    -lws2_32 -liphlpapi -mwindows

echo "DONE: $(pwd)/chat_win.exe"
x86_64-w64-mingw32-objdump -p chat_win.exe | grep "DLL Name"
ls -l chat_win.exe