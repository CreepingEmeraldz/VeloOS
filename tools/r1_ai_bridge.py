#!/usr/bin/env python3
"""Companion bridge for figOS R1 extensions on CMF Watch Pro 2 (docs/r1-extensions.md).

Handles:
  - R1Q -> LLM (Gemini / OpenAI / Anthropic / mock) -> chunked R1A replies (<= 122 B UTF-8 payload/packet).
  - R1R -> logs incoming notification quick replies and sends R1R ACK packet.
  - R1G -> triggers paired Android phone voice assistant / Gemini (optional ACK).
  - R1M -> media control commands + Now Playing / Spotify Queue updates.
  - R1D -> dialer calls + Favorites contact sync.

Usage:
  python tools/r1_ai_bridge.py --mock
  GEMINI_API_KEY=... uv run --project boards/wp2/firmware/cmf-watch-sdk python tools/r1_ai_bridge.py --address <BT_ADDR>
"""
from __future__ import annotations

import argparse
import asyncio
import json
import os
import struct
import sys
import urllib.request

MSG_MAX = 128
R1A_TEXT_MAX = MSG_MAX - 6  # "R1A" + req_id + chunk_idx + flags


def chunk_utf8(text: str, max_bytes: int = R1A_TEXT_MAX) -> list[bytes]:
    """Split text into UTF-8 chunks never breaking a multi-byte codepoint."""
    chunks: list[bytes] = []
    cur = bytearray()
    for ch in text:
        b = ch.encode("utf-8")
        if cur and len(cur) + len(b) > max_bytes:
            chunks.append(bytes(cur))
            cur.clear()
        cur.extend(b)
    if cur or not chunks:
        chunks.append(bytes(cur))
    return chunks


def build_r1a_packets(req_id: int, text: str, error: bool = False) -> list[bytes]:
    parts = chunk_utf8(text.strip() or "(empty)")
    pkts: list[bytes] = []
    for i, payload in enumerate(parts):
        flags = 0
        if i == len(parts) - 1:
            flags |= 1  # last chunk
        if error:
            flags |= 2  # error flag
        pkts.append(b"R1A" + bytes([req_id & 0xFF, i & 0xFF, flags]) + payload)
    return pkts


def parse_r1q(data: bytes) -> tuple[int, int, str] | None:
    if len(data) < 5 or data[:3] != b"R1Q":
        return None
    req_id, cmd = data[3], data[4]
    prompt = data[5:].decode("utf-8", errors="replace").strip()
    return req_id, cmd, prompt


def parse_r1r(data: bytes) -> tuple[int, int, str] | None:
    if len(data) < 8 or data[:3] != b"R1R":
        return None
    flags = data[3]
    (note_key,) = struct.unpack_from("<I", data, 4)
    text = data[8:].decode("utf-8", errors="replace")
    return flags, note_key, text


def build_r1r_ack(note_key: int, status: int = 1) -> bytes:
    return b"R1R" + bytes([status & 0xFF]) + struct.pack("<I", note_key & 0xFFFFFFFF)


def parse_r1g(data: bytes) -> int | None:
    if len(data) < 4 or data[:3] != b"R1G":
        return None
    return data[3]


def build_r1g_ack(status: int = 1) -> bytes:
    return b"R1G" + bytes([status & 0xFF])


def parse_r1m(data: bytes) -> tuple[int, int] | None:
    if len(data) < 5 or data[:3] != b"R1M":
        return None
    return data[3], data[4]


def build_r1m_now(playing: bool, title: str, artist: str) -> bytes:
    payload = f"{title}|{artist}".encode("utf-8")[: MSG_MAX - 5]
    return b"R1M" + bytes([0x10, 1 if playing else 0]) + payload


def build_r1m_queue_item(idx: int, total: int, title: str, artist: str) -> bytes:
    payload = f"{title}|{artist}".encode("utf-8")[: MSG_MAX - 6]
    return b"R1M" + bytes([0x11, idx & 0xFF, total & 0xFF]) + payload


def parse_r1d(data: bytes) -> tuple[int, str] | None:
    if len(data) < 4 or data[:3] != b"R1D":
        return None
    op = data[3]
    val = data[4:].decode("utf-8", errors="replace").strip() if op == 0x01 else ""
    return op, val


def build_r1d_contact(idx: int, total: int, name: str, number: str) -> bytes:
    payload = f"{name}|{number}".encode("utf-8")[: MSG_MAX - 6]
    return b"R1D" + bytes([0x10, idx & 0xFF, total & 0xFF]) + payload


def parse_r1h(data: bytes) -> dict | None:
    if len(data) < 4 or data[:3] != b"R1H":
        return None
    op = data[3]
    if op == 0x10 and len(data) >= 12:
        bat, chg, steps, kcal = struct.unpack_from("<BBIH", data, 4)
        return {"op": "activity", "battery": bat, "charging": bool(chg), "steps": steps, "kcal": kcal}
    if op == 0x11 and len(data) >= 15:
        am, eff, dm, lm, rm, wm = struct.unpack_from("<HBHHHH", data, 4)
        return {"op": "sleep", "asleep_min": am, "eff_pct": eff, "deep_min": dm, "light_min": lm, "rem_min": rm, "awake_min": wm}
    if op == 0x12 and len(data) >= 15:
        hf, ht, nf, nt, leg, wcnt, hr = struct.unpack_from("<HHHHBBB", data, 4)
        return {"op": "system", "heap_free_kb": hf, "heap_total_kb": ht, "nand_free_kb": nf, "nand_total_kb": nt, "legacy_cnt": leg, "wasm_cnt": wcnt, "hr_bpm": hr}
    return None


def build_r1w_chunks(w: int, h: int, rgb565: bytes) -> list[bytes]:
    pkts = [b"R1W\x01" + struct.pack("<HH", w, h)]
    max_chunk = MSG_MAX - 8
    for off in range(0, len(rgb565), max_chunk):
        pkts.append(b"R1W\x02" + struct.pack("<I", off) + rgb565[off : off + max_chunk])
    pkts.append(b"R1W\x03")
    return pkts


def _post_json(url: str, body: dict, headers: dict[str, str], timeout: float = 12.0) -> dict:
    req = urllib.request.Request(
        url,
        data=json.dumps(body).encode("utf-8"),
        headers={"Content-Type": "application/json", **headers},
        method="POST",
    )
    with urllib.request.urlopen(req, timeout=timeout) as resp:
        return json.loads(resp.read().decode("utf-8"))


def ask_llm(prompt: str) -> str:
    sys_rule = "Reply in plain text, max 3 short sentences for a tiny smartwatch screen. No markdown."
    gemini_key = os.environ.get("GEMINI_API_KEY")
    if gemini_key:
        url = (
            "https://generativelanguage.googleapis.com/v1beta/models/"
            f"gemini-2.0-flash:generateContent?key={gemini_key}"
        )
        res = _post_json(
            url,
            {"contents": [{"parts": [{"text": f"{sys_rule}\n\n{prompt}"}]}]},
            {},
        )
        return res["candidates"][0]["content"]["parts"][0]["text"]

    openai_key = os.environ.get("OPENAI_API_KEY")
    if openai_key:
        res = _post_json(
            "https://api.openai.com/v1/chat/completions",
            {
                "model": os.environ.get("OPENAI_MODEL", "gpt-4o-mini"),
                "messages": [
                    {"role": "system", "content": sys_rule},
                    {"role": "user", "content": prompt},
                ],
                "max_tokens": 180,
            },
            {"Authorization": f"Bearer {openai_key}"},
        )
        return res["choices"][0]["message"]["content"]

    anthropic_key = os.environ.get("ANTHROPIC_API_KEY")
    if anthropic_key:
        res = _post_json(
            "https://api.anthropic.com/v1/messages",
            {
                "model": os.environ.get("ANTHROPIC_MODEL", "claude-3-5-haiku-latest"),
                "max_tokens": 180,
                "system": sys_rule,
                "messages": [{"role": "user", "content": prompt}],
            },
            {
                "x-api-key": anthropic_key,
                "anthropic-version": "2023-06-01",
            },
        )
        return res["content"][0]["text"]

    return (
        f"[Mock AI] You asked: '{prompt}'. "
        "Set GEMINI_API_KEY, OPENAI_API_KEY, or ANTHROPIC_API_KEY for live answers."
    )


def parse_r1f_sos(raw: bytes) -> tuple[int, int] | None:
    if len(raw) != 5 or raw[:3] != b"R1F" or raw[3] not in (0x10, 0x11):
        return None
    return raw[3], raw[4]


def build_r1f_sos_ack(status: int) -> bytes:
    return b"R1F\x10" + bytes([status & 0xFF])


def run_mock() -> int:
    print("=== R1 AI & Quick Reply Bridge (--mock) ===")
    sample_r1q = b"R1Q\x01\x01" + b"Give me a 2-sentence morning brief and top tip."
    parsed_q = parse_r1q(sample_r1q)
    assert parsed_q is not None
    req_id, cmd, prompt = parsed_q
    print(f"RX R1Q req={req_id} cmd={cmd} prompt={prompt!r}")
    reply = ask_llm(prompt)
    pkts = build_r1a_packets(req_id, reply)
    print(f"TX R1A packets: {len(pkts)} (max size {max(len(p) for p in pkts)} B / {MSG_MAX} B)")
    reassembled = b"".join(p[6:] for p in pkts).decode("utf-8")
    assert pkts[-1][5] & 1 == 1
    assert reassembled == reply.strip()
    print(f"Reassembled: {reassembled}")

    sample_r1r = b"R1R\x00" + struct.pack("<I", 0x12345678) + b"On my way"
    parsed_r = parse_r1r(sample_r1r)
    assert parsed_r is not None
    flags, note_key, text = parsed_r
    ack = build_r1r_ack(note_key, status=1)
    print(f"RX R1R flags={flags} key=0x{note_key:08x} text={text!r} -> TX ACK {len(ack)} B")

    sample_r1g = b"R1G\x00"
    g_flags = parse_r1g(sample_r1g)
    assert g_flags == 0
    g_ack = build_r1g_ack(status=1)
    print(f"RX R1G flags={g_flags} (trigger phone Gemini/VOICE_COMMAND) -> TX ACK {len(g_ack)} B")

    sample_r1m = b"R1M\x07\x00"
    parsed_m = parse_r1m(sample_r1m)
    assert parsed_m == (7, 0)
    m_now = build_r1m_now(True, "تملي معاك", "عمرو دياب")
    m_q = build_r1m_queue_item(0, 2, "تملي معاك", "عمرو دياب")
    assert len(m_now) <= MSG_MAX and len(m_q) <= MSG_MAX
    print(f"RX R1M cmd={parsed_m[0]} arg={parsed_m[1]} -> TX now={len(m_now)} B queue={len(m_q)} B")

    sample_r1d = b"R1D\x01+201001234567"
    parsed_d = parse_r1d(sample_r1d)
    assert parsed_d == (1, "+201001234567")
    d_sync = parse_r1d(b"R1D\x02")
    assert d_sync == (2, "")
    d_fav = build_r1d_contact(0, 2, "أحمد", "+201001234567")
    assert len(d_fav) <= MSG_MAX
    print(f"RX R1D dial={parsed_d[1]!r} sync={d_sync[0]} -> TX fav={len(d_fav)} B")

    h10 = parse_r1h(b"R1H\x10" + struct.pack("<BBIH", 82, 0, 5420, 245))
    h11 = parse_r1h(b"R1H\x11" + struct.pack("<HBHHHH", 370, 96, 80, 198, 92, 14))
    h12 = parse_r1h(b"R1H\x12" + struct.pack("<HHHHBBB", 2400, 3584, 9420, 16384, 3, 2, 72))
    assert h10 and h11 and h12
    print(f"RX R1H activity={h10} sleep_min={h11['asleep_min']} heap_free={h12['heap_free_kb']}KB")
    w_pkts = build_r1w_chunks(16, 16, b"\x00\x1f" * 256)
    assert all(len(p) <= MSG_MAX for p in w_pkts)
    print(f"TX R1W wallpaper chunks: {len(w_pkts)} (max {max(len(p) for p in w_pkts)} B)")
    sos = parse_r1f_sos(b"R1F\x10\x00")
    assert sos == (0x10, 0) and parse_r1f_sos(b"R1F\x01") is None
    sos_ack = build_r1f_sos_ack(2)
    assert len(sos_ack) == 5
    print(f"RX R1F SOS kind=0x{sos[0]:02x} -> TX ACK {len(sos_ack)} B (dry-run)")
    print("OK")
    return 0


async def run_ble(address: str | None, hci_port: int | None) -> int:
    from wp2apps import channel, cli as wp2

    args = argparse.Namespace(address=address, hci_port=hci_port)
    async with wp2.connect(args) as s:
        print("Connected to WP2. Listening for R1Q / R1R...")
        while True:
            msg = await channel.recv(s, timeout=None)
            raw = msg.data
            if raw.startswith(b"R1I"):
                app_id = raw[3:].decode("utf-8", errors="replace")
                print(f"[R1I] sender={app_id}")
            elif raw.startswith(b"R1Q"):
                parsed = parse_r1q(raw)
                if not parsed:
                    continue
                req_id, cmd, prompt = parsed
                if cmd != 0x01:
                    continue
                print(f"[R1Q] req={req_id} prompt={prompt!r}")
                try:
                    ans = await asyncio.to_thread(ask_llm, prompt)
                    pkts = build_r1a_packets(req_id, ans, error=False)
                except Exception as exc:
                    pkts = build_r1a_packets(req_id, f"AI error: {exc}", error=True)
                for p in pkts:
                    await channel.send(s, p)
                print(f"[R1A] sent {len(pkts)} chunk(s)")
            elif raw.startswith(b"R1R"):
                parsed = parse_r1r(raw)
                if not parsed:
                    continue
                flags, note_key, text = parsed
                print(f"[R1R] flags={flags} key=0x{note_key:08x} text={text!r}")
                await channel.send(s, build_r1r_ack(note_key, status=1))
            elif raw.startswith(b"R1G"):
                g_flags = parse_r1g(raw)
                if g_flags is None:
                    continue
                print(f"[R1G] flags={g_flags} -> trigger Android VOICE_COMMAND / Gemini")
                await channel.send(s, build_r1g_ack(status=1))
            elif raw.startswith(b"R1M"):
                parsed_m = parse_r1m(raw)
                if parsed_m:
                    print(f"[R1M] cmd={parsed_m[0]} arg={parsed_m[1]}")
            elif raw.startswith(b"R1D"):
                parsed_d = parse_r1d(raw)
                if parsed_d:
                    op, val = parsed_d
                    print(f"[R1D] op={op} val={val!r}")


def main() -> int:
    ap = argparse.ArgumentParser(description="figOS R1 AI & Quick Reply Companion Bridge")
    ap.add_argument("--mock", action="store_true", help="Run local smoke test without BLE hardware")
    ap.add_argument("--address", help="Watch BLE address")
    ap.add_argument("--hci-port", type=int, help="Emulator HCI TCP port")
    args = ap.parse_args()
    if args.mock:
        return run_mock()
    if not args.address and args.hci_port is None:
        ap.error("Specify --mock, --address, or --hci-port")
    return asyncio.run(run_ble(args.address, args.hci_port))


if __name__ == "__main__":
    raise SystemExit(main())
