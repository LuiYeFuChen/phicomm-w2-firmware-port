#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
BROM 多地址探针：一次握手，读若干个地址，用来判断哪些内存区域真的可读。

用法：
    python tools/brom_peek.py 0x08000000 0x0400A1D8 0x100015A0 0x10100000

每个地址读 16 字节。只发 READ32(0xD1)，不发任何写/擦命令。
"""

import sys
import os
import time
import struct
import argparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import (Link, handshake, read32_safe, find_new_port,
                       MTK_VID, BROM_PID)
from serial.tools import list_ports


DEFAULT_ADDRS = [
    "0x08000000",   # flash 起点（bootloader，已知可读）
    "0x0400A1D8",   # TCM 里的代码（sys_topsm_mtcmos_control）
    "0x100015A0",   # VRAM 里的 .data
    "0x10100000",   # 我们放的调试日志
    "0x00100000",   # 同一块物理内存的低地址别名
    "0x0402A000",   # TCM 尾部保留区
]


def main():
    ap = argparse.ArgumentParser(description="BROM 多地址只读探针")
    ap.add_argument("addrs", nargs="*", default=None)
    ap.add_argument("--seconds", type=int, default=300)
    args = ap.parse_args()

    addrs = args.addrs or DEFAULT_ADDRS

    base = {p.device for p in list_ports.comports()}
    print("已记录 %d 个现有串口，等待 BROM……" % len(base))

    link = None
    deadline = time.time() + args.seconds
    while time.time() < deadline:
        p = find_new_port(base, max(1, int(deadline - time.time())))
        if not p:
            break
        print("发现 %s (%04X:%04X)" % (p.device, p.vid or 0, p.pid or 0))
        lnk = Link(p.device, 115200)
        if not lnk.open_retry():
            base.add(p.device)
            continue
        try:
            ok = handshake(lnk)
        except Exception as e:
            print("  握手异常 %s" % type(e).__name__)
            ok = False
        if ok:
            link = lnk
            print("握手成功 ✅\n")
            break
        try:
            lnk.close()
        except Exception:
            pass
        base.add(p.device)
        time.sleep(0.2)

    if link is None:
        print("没抓到 BROM 会话")
        return 2

    try:
        for a in addrs:
            addr = int(a, 0)
            d, st, note = read32_safe(link, addr, 4)
            if d:
                print("%08X  %s   (%s)" % (addr, d.hex(), note))
            else:
                print("%08X  读取失败：%s" % (addr, note))
    finally:
        link.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
