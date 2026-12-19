#!/bin/bash
# Build the Linux terminal edition of MiniOS Chat.
set -e
cd "$(dirname "$0")"
gcc -O2 -s -Wall -Wextra -o chat_linux chat_linux.c
ls -l chat_linux
