#!/bin/bash
# wasm-build.sh app.c [out.wasm]: tools/wasm/build.sh with MSYS2's clang64 (no wasi-sdk on this PC), its flags.
R=$(cd "$(dirname "$0")/../.." && pwd -W); M=/c/msys64/clang64; src=$1; out=${2:-${src%.c}.wasm}
PATH=$M/bin:$PATH clang --target=wasm32-wasip1 --sysroot=C:/msys64/clang64/share/wasi-sysroot -O2 -nostdlib -I"$R/tools/wasm" -I"$(dirname "$src")" \
  -Wl,--no-entry -Wl,--strip-debug -Wl,-z,stack-size=8192 -Wl,--initial-memory=65536 -Wl,--max-memory=262144 \
  -Wl,--export=__heap_base -Wl,--export=__data_end -o "$out" "$src" -LC:/msys64/clang64/share/wasi-sysroot/lib/wasm32-wasip1 -lc && ls -l "$out"
