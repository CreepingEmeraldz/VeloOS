# AI Assistant (`wasm-apps/ai`)

Lightweight Gemini / Claude / OpenAI client for CMF Watch Pro 2 (`R1Q` / `R1A`, see `docs/r1-extensions.md`).
Runs in WAMR 2.4.5 sandbox — **0 bytes** added to the OS's 15 KB static RAM budget, and updatable over BLE in seconds.

## Build
```bash
cd /f/CMFfigos/figOS/wasm-apps/ai
WASI_SDK=/clang64 sh ./build.sh
```

## Deploy to Watch over BLE
```bash
uv run --project boards/wp2/firmware/cmf-watch-sdk python boards/wp2/firmware/wasm.py --address <BT_ADDR> install wasm-apps/ai/app.wasm
```

## Run the Companion Bridge
```bash
# Local smoke test (no watch needed):
python tools/r1_ai_bridge.py --mock

# Live BLE with Gemini API:
GEMINI_API_KEY=your_key uv run --project boards/wp2/firmware/cmf-watch-sdk python tools/r1_ai_bridge.py --address <BT_ADDR>
```
Supports `GEMINI_API_KEY`, `OPENAI_API_KEY`, or `ANTHROPIC_API_KEY` (zero extra dependencies — stdlib `urllib`).
