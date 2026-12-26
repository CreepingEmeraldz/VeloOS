#!/bin/sh
# Builds app.c -> app.wasm using tools/wasm/build.sh and auto-detects wasi-sdk (including MSYS2 CLANG64 /clang64).
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
src=${1:-"$here/app.c"}
out=${2:-"${src%.c}.wasm"}

if [ -z "$WASI_SDK" ]; then
    if [ -d /clang64/share/wasi-sysroot/lib/wasm32-wasip1 ] && [ -x /clang64/bin/clang ]; then
        WASI_SDK=/clang64
    fi
fi

if [ -n "$WASI_SDK" ]; then
    export WASI_SDK
fi

sh "$root/tools/wasm/build.sh" "$src" "$out"
