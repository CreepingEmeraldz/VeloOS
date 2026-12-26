#!/bin/sh
# Builds wasm-apps/ai/app.c -> app.wasm using tools/wasm/build.sh (auto-detects MSYS2 CLANG64 /clang64).
set -e
here=$(cd "$(dirname "$0")" && pwd)
root=$(cd "$here/../.." && pwd)
if [ -z "$WASI_SDK" ] && [ -d /clang64/share/wasi-sysroot/lib/wasm32-wasip1 ] && [ -x /clang64/bin/clang ]; then
    export WASI_SDK=/clang64
fi
sh "$root/tools/wasm/build.sh" "$here/app.c" "$here/app.wasm"
