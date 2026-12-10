#!/usr/bin/env python3
"""
Arturia BeatStep (Original, USB 1c75:0206) Open Linux Configurator via SysEx.
Zero Arturia MIDI Control Center required! Uses native ALSA aseqsend/aseqdump.

Presets:
  vanilla   Clean universal controller: Big Dial=CC14, Enc 1-16=CC20-35 (Absolute,
            Smooth Linear accel), Pads 1-16=Notes 36-51 (Gate), Stop=CC117, Play=CC118.
  relative  Same clean CCs, with Big Dial + Enc 1-16 in Relative #1 (64 +/- delta)
            for zero parameter jumps in DAWs / AethelGroove.
"""

from __future__ import annotations

import argparse
import json
import re
import subprocess
import sys
import time
from pathlib import Path

SYSEX_PREFIX = "F0 00 20 6B 7F 42"

MODE_NAMES = {
    0x00: "Off",
    0x01: "CC",
    0x04: "RPN/NRPN",
    0x07: "MMC",
    0x08: "SwitchedCC",
    0x09: "Note",
    0x0B: "ProgChg",
}

ENC_BEHAV_NAMES = {0: "Absolute", 1: "Rel#1(64±)", 2: "Rel#2(2sC)", 3: "Rel#3(16±)"}
PAD_BEHAV_NAMES = {0: "Toggle", 1: "Gate(Mom)"}
ACCEL_NAMES = {0: "Slow(Linear)", 1: "Medium", 2: "Fast"}


def find_beatstep_port() -> str:
    out = subprocess.check_output(["aconnect", "-l"], text=True)
    cur_client = None
    for line in out.splitlines():
        m = re.match(r"^client\s+(\d+):\s+'([^']+)'", line)
        if m:
            cur_client = (m.group(1), m.group(2))
        elif cur_client and "beatstep" in cur_client[1].lower():
            pm = re.match(r"^\s+(\d+)\s+'", line)
            if pm:
                return f"{cur_client[0]}:{pm.group(1)}"
    raise RuntimeError("Arturia BeatStep not found in `aconnect -l`. Is it plugged in via USB?")


def send_sysex(port: str, body_bytes: list[int], delay: float = 0.014) -> None:
    hx = SYSEX_PREFIX + " " + " ".join(f"{b:02X}" for b in body_bytes) + " F7"
    subprocess.run(["aseqsend", "-p", port, hx], check=True)
    if delay > 0:
        time.sleep(delay)


def write_param(port: str, param: int, ctrl: int, val: int) -> None:
    send_sysex(port, [0x02, 0x00, param, ctrl, val])


def set_pad_led(port: str, pad_idx_0_15: int, color: int) -> None:
    # color: 0x00=Off, 0x01=Red, 0x10=Blue, 0x11=Pink/Purple
    send_sysex(port, [0x02, 0x00, 0x10, 0x70 + pad_idx_0_15, color], delay=0.012)


def store_to_slot(port: str, slot_1_16: int) -> None:
    if not (1 <= slot_1_16 <= 16):
        raise ValueError("Slot must be 1..16")
    send_sysex(port, [0x06, slot_1_16], delay=0.25)


def recall_slot(port: str, slot_1_16: int) -> None:
    if not (1 <= slot_1_16 <= 16):
        raise ValueError("Slot must be 1..16")
    send_sysex(port, [0x05, slot_1_16], delay=0.20)


def read_all(port: str) -> dict[str, dict[str, int]]:
    dump = subprocess.Popen(["aseqdump", "-p", port], stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    time.sleep(0.22)
    ctrls = [0x30] + list(range(0x20, 0x30)) + list(range(0x70, 0x80)) + [0x58, 0x59]
    for c in ctrls:
        for p in (0x01, 0x02, 0x03, 0x04, 0x05, 0x06):
            send_sysex(port, [0x01, 0x00, p, c], delay=0.012)
    for p, c in [(0x40, 0x06), (0x41, 0x03), (0x41, 0x04)]:
        send_sysex(port, [0x01, 0x00, p, c], delay=0.02)
    time.sleep(0.35)
    dump.terminate()
    out, _ = dump.communicate(timeout=3)

    pat = re.compile(r"F0 00 20 6B 7F 42 02 00 ([0-9A-F]{2}) ([0-9A-F]{2}) ([0-9A-F]{2}) F7")
    state: dict[str, dict[str, int]] = {}
    for line in out.splitlines():
        m = pat.search(line)
        if m:
            p, c, v = int(m.group(1), 16), int(m.group(2), 16), int(m.group(3), 16)
            state.setdefault(f"0x{c:02X}", {})[f"0x{p:02X}"] = v
    return state


def apply_preset(port: str, relative: bool = False, drum_order: bool = False) -> None:
    enc_behav = 0x01 if relative else 0x00

    # Global: Channel 1 (0x00), Pad Velocity Curve = Linear (0), Knob Accel = Slow/Linear (0)
    write_param(port, 0x40, 0x06, 0x00)
    write_param(port, 0x41, 0x03, 0x00)
    write_param(port, 0x41, 0x04, 0x00)

    # Big Main Dial (0x30) -> CC 14, Global Ch (0x41)
    for p, v in [(0x01, 0x01), (0x02, 0x41), (0x03, 14), (0x04, 0), (0x05, 127), (0x06, enc_behav)]:
        write_param(port, p, 0x30, v)

    # Encoders 1..16 (0x20..0x2F) -> CC 20..35, Global Ch (0x41)
    for i in range(16):
        ctrl = 0x20 + i
        cc = 20 + i
        for p, v in [(0x01, 0x01), (0x02, 0x41), (0x03, cc), (0x04, 0), (0x05, 127), (0x06, enc_behav)]:
            write_param(port, p, ctrl, v)

    # Pads 1..16 (0x70..0x7F) -> MIDI Notes 36..51 (Gate/Momentary), Global Ch (0x41)
    for i in range(16):
        ctrl = 0x70 + i
        if drum_order:
            # Bottom row (Pads 9-16) = 36..43, Top row (Pads 1-8) = 44..51
            note = (44 + i) if i < 8 else (36 + (i - 8))
        else:
            # Intuitive sequential Pad 1..16 = Notes 36..51 (C2..D#3)
            note = 36 + i
        for p, v in [(0x01, 0x09), (0x02, 0x41), (0x03, note), (0x04, 0), (0x05, 127), (0x06, 0x01)]:
            write_param(port, p, ctrl, v)

    # Transport STOP (0x58) -> Switched CC 117 (Momentary 0/127), PLAY (0x59) -> Switched CC 118
    for ctrl, cc in [(0x58, 117), (0x59, 118)]:
        for p, v in [(0x01, 0x08), (0x02, 0x41), (0x03, cc), (0x04, 0), (0x05, 127), (0x06, 0x01)]:
            write_param(port, p, ctrl, v)


def led_sweep(port: str) -> None:
    colors = [0x10, 0x11, 0x01]  # Blue -> Purple -> Red
    for i in range(16):
        set_pad_led(port, i, colors[i % len(colors)])
    time.sleep(0.28)
    for i in range(16):
        set_pad_led(port, i, 0x00)


def print_summary(state: dict[str, dict[str, int]]) -> None:
    g_ch = state.get("0x06", {}).get("0x40", 0) + 1
    accel = ACCEL_NAMES.get(state.get("0x04", {}).get("0x41", -1), "?")
    print(f"Global: MIDI Ch {g_ch} | Knob Accel: {accel}")
    d = state.get("0x30", {})
    print(f"Big Dial : {MODE_NAMES.get(d.get('0x01', -1), '?')} CC {d.get('0x03', '?')} ({ENC_BEHAV_NAMES.get(d.get('0x06', -1), '?')})")
    encs = [state.get(f"0x{0x20+i:02X}", {}) for i in range(16)]
    enc_ccs = [e.get("0x03", -1) for e in encs]
    enc_b = ENC_BEHAV_NAMES.get(encs[0].get("0x06", -1), "?")
    print(f"Enc 1-16 : CCs {enc_ccs} ({enc_b})")
    pads = [state.get(f"0x{0x70+i:02X}", {}) for i in range(16)]
    pad_notes = [p.get("0x03", -1) for p in pads]
    pad_b = PAD_BEHAV_NAMES.get(pads[0].get("0x06", -1), "?")
    print(f"Pads 1-16: Notes {pad_notes} ({pad_b})")
    for lbl, cid in [("STOP", "0x58"), ("PLAY", "0x59")]:
        b = state.get(cid, {})
        print(f"{lbl:9s}: {MODE_NAMES.get(b.get('0x01', -1), '?')} #{b.get('0x03', '?')} ({PAD_BEHAV_NAMES.get(b.get('0x06', -1), '?')})")


def main() -> int:
    ap = argparse.ArgumentParser(description="Arturia BeatStep Open Linux SysEx Configurator")
    ap.add_argument("cmd", choices=["vanilla", "relative", "setup-dual-slots", "verify", "led-sweep", "restore"])
    ap.add_argument("arg", nargs="?", help="Optional backup JSON path for 'restore'")
    ap.add_argument("--drum-order", action="store_true", help="Map bottom row Pads 9-16 to 36..43 and top row to 44..51")
    args = ap.parse_args()

    port = find_beatstep_port()
    print(f"Connected to Arturia BeatStep on ALSA port {port}")

    if args.cmd == "vanilla":
        apply_preset(port, relative=False, drum_order=args.drum_order)
        led_sweep(port)
        print_summary(read_all(port))
    elif args.cmd == "relative":
        apply_preset(port, relative=True, drum_order=args.drum_order)
        led_sweep(port)
        print_summary(read_all(port))
    elif args.cmd == "setup-dual-slots":
        # Save Relative Endless to Slot 2, then Vanilla Universal to Slot 1 (and leave Slot 1 active!)
        print("Programming Slot 2 (RECALL + Pad 2): Relative Endless (CC 14, CC 20-35, 64±)...")
        apply_preset(port, relative=True, drum_order=args.drum_order)
        store_to_slot(port, 2)
        print("Programming Slot 1 (RECALL + Pad 1): Vanilla Universal (CC 14, CC 20-35, Absolute 0-127)...")
        apply_preset(port, relative=False, drum_order=args.drum_order)
        store_to_slot(port, 1)
        recall_slot(port, 1)
        led_sweep(port)
        print("\nVerified live BeatStep state (Slot 1 active):")
        print_summary(read_all(port))
    elif args.cmd == "verify":
        print_summary(read_all(port))
    elif args.cmd == "led-sweep":
        led_sweep(port)
    elif args.cmd == "restore":
        if not args.arg:
            print("Provide backup JSON path", file=sys.stderr)
            return 1
        data = json.loads(Path(args.arg).read_text(encoding="utf-8"))
        for ck, params in data.items():
            c = int(ck, 16)
            for pk, v in params.items():
                write_param(port, int(pk, 16), c, int(v))
        print("Restored backup to BeatStep RAM:")
        print_summary(read_all(port))
    return 0


if __name__ == "__main__":
    sys.exit(main())
