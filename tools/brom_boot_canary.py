#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
启动死点二分判据：读 RAM 里 startup 拷贝的 .data，判断 startup 到底跑没跑。

原理（来自 build/w2_firmware.bin 开头 startup 代码的字面量池）：
    0x36: r1 = [0x98] = 0x0811F19C   r2 = [0x9C] = 0x00000000   r3 = [0xA0] = 0x1610
    0x3c: memcpy(0x00000000, 0x0811F19C, 0x1610)     ← .ram_text
    0x40: r1 = 0x081207B4  r2 = 0x00001618  r3 = 0x1A98
    0x46: memcpy(0x00001618, 0x081207B4, 0x1A98)
    0x4a: memset(0x00001AA0, 0, 0x33EA0)
    0x52: r1 = 0x08120C34  r2 = 0x10033EA0  r3 = 0x10034908
    0x58: memcpy(0x10033EA0, 0x08120C34, 0xA68)      ← VRAM .data  ★判据
    0x5c: memset(0x10034908, 0, 0xE0D2C)             ← 清 bss（含 w2_dbg_slot）

判读：
  · 0x10033EA0 内容 == bin[0x110C34..]  → startup 的 memcpy 执行过
      再看 w2_dbg_slot 有没有 WBDG magic：
        有 → 跑到过 w2_app_main，死点在其后
        无 → startup 跑完但没进 w2_app_main，死点在库初始化/跳转
  · 0x10033EA0 内容 != bin 且全 0/全 FF/随机 → startup 压根没执行，死点在 bootloader→应用跳转

用法：python tools/brom_boot_canary.py --port COM7
"""

import argparse
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, read32_safe  # noqa: E402

# startup 字面量（本版 bin 实测，见文件头注释）
SRC_DATA = 0x08120C34
DST_DATA = 0x10033EA0
LEN_DATA = 0x10034908 - 0x10033EA0      # 0xA68

SLOT_ADDR = 0x10098C0C
SLOT_MAGIC = 0x57424447                 # "WBDG"
DONE_MAGIC = 0xD0DE0001


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--bin", default="build/w2_firmware.bin")
    args = ap.parse_args()

    data = open(args.bin, "rb").read()
    exp_off = SRC_DATA - 0x08010000
    expect = data[exp_off:exp_off + LEN_DATA]
    print("期望 .data(%d 字节) = bin[0x%06X:0x%06X]" % (LEN_DATA, exp_off, exp_off + LEN_DATA))

    lnk = Link(args.port)
    if not lnk.open_retry(tries=8):
        print("端口打不开")
        return 2
    lnk.s.reset_input_buffer()

    # ---- 判据 1：.data 是否已拷贝 ----
    got, st, note = read32_safe(lnk, DST_DATA, LEN_DATA // 4, echo_timeout=1.0)
    if not got or len(got) != LEN_DATA:
        print("读 .data 失败: %s" % note)
        lnk.close()
        return 1

    diff = sum(1 for i in range(LEN_DATA) if got[i] != expect[i])
    print("\n[判据1] RAM 0x%08X vs flash 0x%08X" % (DST_DATA, SRC_DATA))
    print("  不同字节 %d / %d" % (diff, LEN_DATA))
    print("  RAM : %s" % got[:48].hex())
    print("  bin : %s" % expect[:48].hex())

    all_ff = all(b == 0xFF for b in got)
    all_00 = all(b == 0x00 for b in got)

    if diff == 0:
        startup_ran = True
        print("  → ✅ startup 的 memcpy 执行过（.data 已就位）")
    elif all_ff:
        startup_ran = False
        print("  → ❌ 整块 0xFF（擦除态残留）→ startup 没执行到 memcpy")
    elif all_00:
        startup_ran = False
        print("  → ❌ 整块 0x00 → startup 没执行到 memcpy（或该 RAM 被清）")
    else:
        startup_ran = False
        print("  → ⚠ 既非一致也非全 0/FF → startup 没执行到 memcpy（残留旧数据）")

    # ---- 判据 2：w2_dbg_slot ----
    sl, st2, note2 = read32_safe(lnk, SLOT_ADDR, 4, echo_timeout=1.0)
    print("\n[判据2] w2_dbg_slot @ 0x%08X" % SLOT_ADDR)
    if not sl or len(sl) != 16:
        print("  读失败: %s" % note2)
    else:
        v = struct.unpack("<4I", sl)
        print("  = %s" % " ".join("0x%08X" % x for x in v))
        if v[0] == SLOT_MAGIC:
            print("  → magic 正常，stage=%d seq=%d" % (v[1], v[2]))
            if v[1] == DONE_MAGIC:
                print("  → ✅ boot 全程走完，主循环在跑")
            else:
                print("  → boot 停/死在第 %d 阶段（见 w2_dbg.h 阶段号表）" % v[1])
        else:
            print("  → magic 不是 WBDG")

    lnk.close()

    print("\n" + "=" * 56)
    if startup_ran:
        print("结论：startup 执行过 → 死点在 startup 之后（库初始化 / w2_app_main 入口）")
    else:
        print("结论：startup 没执行 → 死点在 bootloader 跳转应用（0x08010000）之前或跳转本身")
    return 0


if __name__ == "__main__":
    sys.exit(main())
