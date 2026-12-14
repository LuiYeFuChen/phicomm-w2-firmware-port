#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
在已握手的 BROM 会话上直接读（跳过握手）。

场景：BROM 的协议握手是一次性的。一旦握手成功，设备就停在"等命令"状态，
后续再发 0xA0 0A 50 05 不会被当成握手（会被忽略或当未知命令），表现为
"端口在、握手永远失败"。此时只要直接发 READ32(0xD1) 就能读。

用法：
  python tools/brom_direct_read.py --port COM7 --addr 0x08010000 --len 256
"""

import argparse
import struct
import sys

from brom_dump import Link, read32_safe


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--addr", required=True)
    ap.add_argument("--len", type=int, default=256, help="字节数，必须是 4 的倍数")
    ap.add_argument("--out", default="")
    args = ap.parse_args()

    addr = int(args.addr, 0)
    dwords = args.len // 4
    if dwords <= 0:
        print("len 太小")
        return 2

    lnk = Link(args.port)
    if not lnk.open_retry(tries=8):
        print("端口打不开")
        return 2
    lnk.s.reset_input_buffer()

    d, st, note = read32_safe(lnk, addr, dwords)
    lnk.close()

    if not d:
        print("读失败: %s" % note)
        return 1

    print("0x%08X  %d 字节  %s" % (addr, len(d), note))
    print("hex: %s" % d.hex())
    if args.out:
        open(args.out, "wb").write(d)
        print("已保存 %s" % args.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
