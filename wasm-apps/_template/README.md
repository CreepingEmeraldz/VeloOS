# figOS WASM App Template (CMF Watch Pro 2)

Reusable ABI 1 WebAssembly app template targeting **WAMR 2.4.5** on the CMF Watch Pro 2 (`boards/wp2`).
Extra apps placed here keep the base firmware lean and add **0 bytes** to the OS's 15 KB static RAM ceiling.

> **Try it on the computer first**, Windows too: `python tools/watch-sim.py` opens the watch with every module of `wasm-apps/` installed (Windows: double-click `tools/watch-sim.cmd`); `python tools/watch-sim.py <id>` opens straight in yours.

## 1. Copy & Customize
1. Duplicate this folder to `wasm-apps/<your_app>/`.
2. Edit `FIG_APP("id", "Name", "RRGGBB", "icon")` in `app.c` (`id`: `a-z 0-9 _ -`, max 15 chars).
3. Keep linear memory within 64–256 KB (stack 8 KB) and callbacks under 250 ms / 1.5M ops.

## 2. Build (MSYS2 CLANG64 or Linux/macOS)
```bash
# Inside MSYS2 CLANG64 (with mingw-w64-clang-x86_64-wasi-sdk installed):
cd /f/CMFfigos/figOS/wasm-apps/_template
WASI_SDK=/clang64 sh ./build.sh
```
Output: `app.wasm` (sandboxed WebAssembly module).

## 3. Deploy to Watch over BLE (`wasm.py`)
```bash
uv run --project boards/wp2/firmware/cmf-watch-sdk python boards/wp2/firmware/wasm.py --address <BT_ADDR> install wasm-apps/_template/app.wasm
uv run --project boards/wp2/firmware/cmf-watch-sdk python boards/wp2/firmware/wasm.py --address <BT_ADDR> list
uv run --project boards/wp2/firmware/cmf-watch-sdk python boards/wp2/firmware/wasm.py --address <BT_ADDR> remove my_app
```
(Add `--hci-port N` when targeting the emulator.)

## 4. Package as Store App (`.wp2app` / `KIND_WASM`)
```bash
uv run --project boards/wp2/firmware/cmf-watch-sdk wp2apps pack wasm-apps/_template/app.wasm --kind wasm --version 1 --output my_app.wp2app
uv run --project boards/wp2/firmware/cmf-watch-sdk wp2apps install my_app.wp2app --address <BT_ADDR>
```

## 5. Runtime Management & Uninstall
- **On the watch:** `Settings › System › Memory & storage` shows installed WASM slots, loaded runtimes, and allows safe runtime unloading or uninstalling with a confirmation dialog.
- **Persistent storage:** Modules are stored in `FSTORE.bin` under owner `figos.apps` and survive reboots.
