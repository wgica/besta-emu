#!/usr/bin/env python3
"""
compare_bench.py -- Compare SYSBENCH 1.0 reports across real Besta hardware and emulators.

Usage:
  python tools/compare_bench.py real_ba709/SYSBENCH.TXT emu_1x.txt emu_max.txt
  python tools/compare_bench.py --labels "Real BA709" "Emu 1x" "Emu Max" a.txt b.txt c.txt
"""

from __future__ import annotations

import argparse
import os
import sys
from typing import Dict, List, Optional, Tuple


# (section, key, display_name, unit, higher_is_better)
METRICS: List[Tuple[str, str, str, str, Optional[bool]]] = [
    ("Boot & System", "MODEL", "Device Model", "", None),
    ("Boot & System", "FREE_MEM_BYTES", "Free Heap RAM", "B", True),
    ("Boot & System", "GPU_PRESENT", "Hardware 2D/3D GPU", "", None),
    ("Boot & System", "TIMER0_HZ", "OS Timer0 Rate", "Hz", None),
    ("Boot & System", "SLEEP_10MS_ACTUAL_MS", "Delay(10) Actual", "ms", False),
    ("Boot & System", "SWI_OVERHEAD_KOPS", "SWI Call Overhead", "kops/s", True),
    ("Boot & System", "EMU_BOOT_LOGO_MS", "Cold Boot -> Splash (Emu)", "ms", False),
    ("Boot & System", "EMU_BOOT_INIT_MS", "Cold Boot -> Init Ready (Emu)", "ms", False),
    ("Boot & System", "EMU_BOOT_DESKTOP_LOAD_MS", "Desktop Load -> Ready (Emu)", "ms", False),
    ("Boot & System", "EMU_BOOT_TOTAL_MS", "Total OS+Desktop Boot (Emu)", "ms", False),
    ("Boot & System", "EMU_SYSBENCH_WALL_MS", "SYSBENCH Wall Time (Emu)", "ms", False),

    ("CPU", "CPU_CLOCK_MHZ", "Core Clock (Booth MUL)", "MHz", True),
    ("CPU", "CPU_ADD_MIPS", "ADD Throughput", "MIPS", True),
    ("CPU", "CPU_LOOP_MIPS", "Tight Loop Throughput", "MIPS", True),
    ("CPU", "CPU_ALU_MIX_KOPS", "Mixed ALU+Div+Branch", "kops/s", True),
    ("CPU", "CPU_CRC32_KBS", "CRC32 (512 KB)", "KB/s", True),

    ("RAM (SDRAM)", "RAM_MEMSET32_KBS", "32-bit Memset", "KB/s", True),
    ("RAM (SDRAM)", "RAM_MEMCPY32_KBS", "32-bit Memcpy", "KB/s", True),
    ("RAM (SDRAM)", "RAM_READ32_KBS", "32-bit Seq Read", "KB/s", True),
    ("RAM (SDRAM)", "RAM_RAND_KOPS", "Random Pointer Chase", "kops/s", True),

    ("Graphics (CPU+EBI->ILI9320)", "GFX_CLEARSCREEN_FPS", "ClearScreen Full", "FPS", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_CLEARSCREEN_MS", "ClearScreen Frame Time", "ms", False),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_FILLRECT_FULL_FPS", "FillRect Full", "FPS", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_FILLRECT_MS", "FillRect Full Time", "ms", False),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_FILLRECT_SMALL_OPS", "FillRect 40x30", "rects/s", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_DRAWLINE_OPS", "DrawLine Diagonal", "lines/s", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_TEXT_EN_CHARS_S", "Text Render (ASCII)", "chars/s", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_TEXT_ZH_CHARS_S", "Text Render (CJK)", "chars/s", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_GETIMAGE_FULL_FPS", "GetImage Full Capture", "FPS", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_PUTIMAGE_FULL_FPS", "PutImage Full Blit", "FPS", True),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_PUTIMAGE_MS", "PutImage Full Time", "ms", False),
    ("Graphics (CPU+EBI->ILI9320)", "GFX_SCROLL_FPS", "ScrollLeft 16px", "FPS", True),

    ("Desktop Animation", "ANIM_SLIDE_MAX_FPS", "Page Slide Unpaced", "FPS", True),
    ("Desktop Animation", "ANIM_SLIDE_FRAME_MS", "Page Slide Frame Time", "ms", False),
    ("Desktop Animation", "ANIM_SLIDE_PACED_MS", "16-Step Paced Slide", "ms", False),
    ("Desktop Animation", "ANIM_UI_CARD_FPS", "6-Card Grid Redraw", "FPS", True),

    ("Video Decode & Playback", "VIDEO_DEC_160_FPS", "160x120 Decode+YUV+Audio", "FPS", True),
    ("Video Decode & Playback", "VIDEO_PLAY_160_FPS", "160x120 Full Playback", "FPS", True),
    ("Video Decode & Playback", "VIDEO_PLAY_160_MS", "160x120 Frame Time", "ms", False),
    ("Video Decode & Playback", "VIDEO_DEC_240_FPS", "240x176 Decode+YUV+Audio", "FPS", True),
    ("Video Decode & Playback", "VIDEO_PLAY_240_FPS", "240x176 Full Playback", "FPS", True),
    ("Video Decode & Playback", "VIDEO_PLAY_240_MS", "240x176 Frame Time", "ms", False),

    ("Storage I/O & Boot Sim", "IO_NAND_SEQ_KBS", "B: NAND Seq Read (1 MB)", "KB/s", True),
    ("Storage I/O & Boot Sim", "IO_NAND_RAND4K_KBS", "B: NAND Rand 4K Read", "KB/s", True),
    ("Storage I/O & Boot Sim", "IO_NAND_RAND4K_IOPS", "B: NAND Rand 4K IOPS", "IOPS", True),
    ("Storage I/O & Boot Sim", "IO_BOOT_SIM_MS", "Simulated Cold-Boot Pipeline", "ms", False),
    ("Storage I/O & Boot Sim", "IO_SD_SEQ_KBS", "A: SD Seq Read (256 KB)", "KB/s", True),
]


def parse_report(path: str) -> Dict[str, str]:
    data: Dict[str, str] = {}
    with open(path, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("#") or "=" not in line:
                continue
            k, v = line.split("=", 1)
            data[k.strip()] = v.strip()
    return data


def to_float(s: Optional[str]) -> Optional[float]:
    if not s:
        return None
    try:
        return float(s)
    except ValueError:
        return None


def fmt_val(raw: Optional[str], unit: str) -> str:
    if raw is None or raw == "":
        return "-"
    return f"{raw} {unit}".strip()


def compare_ratio(base: Optional[float], val: Optional[float], higher_better: Optional[bool]) -> Tuple[str, str]:
    if base is None or val is None or base <= 0.0 or val <= 0.0 or higher_better is None:
        return "-", ""
    # Speedup factor relative to baseline (>1.00x means faster than baseline)
    speed_factor = (val / base) if higher_better else (base / val)
    diff_pct = abs(speed_factor - 1.0) * 100.0
    if diff_pct <= 15.0:
        tag = "OK"
    elif diff_pct <= 40.0:
        tag = "WARN"
    else:
        tag = "DIFF"
    return f"{speed_factor:.2f}x", tag


def print_diagnostics(reports: List[Dict[str, str]], labels: List[str]) -> None:
    if len(reports) < 2:
        return
    base = reports[0]
    cmp_rep = reports[1]
    hints: List[str] = []

    def check_hint(key: str, higher_better: bool, advice: str) -> None:
        b = to_float(base.get(key))
        c = to_float(cmp_rep.get(key))
        if b is None or c is None or b <= 0 or c <= 0:
            return
        spd = (c / b) if higher_better else (b / c)
        if abs(spd - 1.0) > 0.25:
            direction = "faster" if spd > 1.0 else "slower"
            hints.append(f"- `{key}` ({labels[1]} is **{spd:.2f}x {direction}** than {labels[0]}): {advice}")

    check_hint("GFX_CLEARSCREEN_FPS", True,
               "Adjust `LcdClear` `_accel_insns` wait-state weight in `besta_emu_cpp/src/machine.cpp` (`0x30007714u`).")
    check_hint("GFX_FILLRECT_FULL_FPS", True,
               "Adjust `LcdHfill` `_accel_insns` wait-state weight in `besta_emu_cpp/src/machine.cpp` (`0x3007CCF0u`).")
    check_hint("GFX_PUTIMAGE_FULL_FPS", True,
               "Adjust `lcd_w` GRAM per-pixel `_accel_insns` cost in `besta_emu_cpp/src/machine.cpp`.")
    check_hint("IO_NAND_SEQ_KBS", True,
               "Adjust `NandRd512` `_accel_insns` in `besta_emu_cpp/src/machine.cpp`.")
    check_hint("SLEEP_10MS_ACTUAL_MS", False,
               "Check `Delay()` vs `OSTimeDly()` Timer0 master scheduler rate (`kTickNum` in `main_gui.cpp` / `bench_runner.cpp`).")
    check_hint("VIDEO_PLAY_160_FPS", True,
               "Video playback mixes CPU IDCT/YUV (`kIpsTable`) and LCD GRAM blit (`lcd_w` `_accel_insns`); check CPU vs PutImage breakdown.")

    print("\n## Tuning Diagnostics (" + labels[1] + " vs " + labels[0] + ")")
    if hints:
        for h in hints:
            print(h)
    else:
        print("- All key subsystems are within +/-25% of baseline!")


def main() -> int:
    ap = argparse.ArgumentParser(description="Compare SYSBENCH 1.0 reports")
    ap.add_argument("files", nargs="+", help="Two or more SYSBENCH.TXT report files (first is baseline)")
    ap.add_argument("--labels", nargs="*", help="Optional display labels matching files")
    args = ap.parse_args()

    reports = [parse_report(p) for p in args.files]
    if args.labels and len(args.labels) == len(args.files):
        labels = list(args.labels)
    else:
        labels = []
        for p, rep in zip(args.files, reports):
            stem = os.path.splitext(os.path.basename(p))[0]
            if "EMU_SPEED_MODE" in rep:
                labels.append(f"{rep.get('EMU_PROFILE', stem)} ({rep['EMU_SPEED_MODE']})")
            else:
                labels.append(f"{rep.get('MODEL', stem)} ({stem})")

    print("# Besta SYSBENCH Comparison\n")
    hdr = "| Section | Metric | " + " | ".join(labels)
    sep = "| --- | --- | " + " | ".join(["---"] * len(labels))
    if len(reports) >= 2:
        for idx in range(1, len(labels)):
            hdr += f" | {labels[idx]} vs {labels[0]} | Status"
            sep += " | --- | ---"
    hdr += " |"
    sep += " |"
    print(hdr)
    print(sep)

    for sec, key, name, unit, higher_better in METRICS:
        vals = [rep.get(key) for rep in reports]
        if all(v is None for v in vals):
            continue
        row = f"| {sec} | {name} | " + " | ".join(fmt_val(v, unit) for v in vals)
        if len(reports) >= 2:
            b_f = to_float(vals[0])
            for idx in range(1, len(reports)):
                c_f = to_float(vals[idx])
                ratio_s, tag = compare_ratio(b_f, c_f, higher_better)
                row += f" | {ratio_s} | {tag}"
        row += " |"
        print(row)

    print_diagnostics(reports, labels)
    return 0


if __name__ == "__main__":
    sys.exit(main())
