#!/bin/sh
# Thin wrapper around the project-local QEMU build (tools/qemu-root).
# Keeps working even when the VM image rolls back and apt packages vanish.
# Usage: tools/qemu.sh <tool> [args...]   e.g. tools/qemu.sh qemu-img convert ...
DIR=$(cd "$(dirname "$0")" && pwd)
ROOT="$DIR/qemu-root"
export LD_LIBRARY_PATH="$ROOT/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export QEMU_MODULE_DIR="$ROOT/lib/qemu"
TOOL="$1"
shift
BIN="$ROOT/bin/$TOOL"
if [ ! -x "$BIN" ]; then
    echo "qemu.sh: no such tool: $TOOL" >&2
    exit 127
fi
case "$TOOL" in
    qemu-img)
        exec "$BIN" "$@"
        ;;
    *)
        exec "$BIN" -L "$ROOT/share/qemu" "$@"
        ;;
esac
