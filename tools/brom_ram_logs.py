#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
扫描 RAM 里的 ASCII 日志残留，判断应用上次运行跑到了哪一步。

原理：固件大量 printf 到 CDC，格式化缓冲/字符串常量会在 RAM 里留下明文。
      应用跑到越后面，RAM 中留下的日志文本越靠后（w2_i2c_init → pmu →
      display → port → lvgl → watchface）。
      RAM 断电才丢，BROM 复位不丢 → 可以直接读"上一次运行的足迹"。

⚠ 只能读 0x00000000 段（RAM）。0x10000000 段（VRAM）BROM 访问不到，
  读出来恒为 0，不可作为判据。

用法：python tools/brom_ram_logs.py --port COM7
"""

import argparse
import os
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, read32_safe  # noqa: E402

START = 0x00000000
LENGTH = 0x00040000        # 256KB，覆盖 startup 用到的 RAM 区
CHUNK = 0x4000             # 每块 16KB（read32 内部超时 3s，块别太大）
MIN_LEN = 8


def extract_strings(buf, base):
    out = []
    i = 0
    n = len(buf)
    while i < n:
        c = buf[i]
        if 0x20 <= c <= 0x7E or c in (0x0D, 0x0A, 0x09):
            j = i
            while j < n and (0x20 <= buf[j] <= 0x7E or buf[j] in (0x0D, 0x0A, 0x09)):
                j += 1
            if j - i >= MIN_LEN:
                s = buf[i:j].decode("ascii", "replace")
                out.append((base + i, s))
            i = j
        else:
            i += 1
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--start", default="0x00000000")
    ap.add_argument("--len", default="0x40000")
    args = ap.parse_args()

    start = int(args.start, 0)
    length = int(args.len, 0)

    lnk = Link(args.port)
    if not lnk.open_retry(tries=8):
        print("端口打不开")
        return 2
    lnk.s.reset_input_buffer()

    buf = bytearray()
    pos = start
    end = start + length
    while pos < end:
        n = min(CHUNK, end - pos)
        n &= ~3
        if n <= 0:
            break
        d, st, note = read32_safe(lnk, pos, n // 4, echo_timeout=1.5)
        if not d or len(d) != n:
            print("在 0x%08X 处中断: %s（已读 0x%X）" % (pos, note, len(buf)))
            break
        buf += d
        pos += n
    lnk.close()

    print("已读 RAM 0x%08X 起 0x%X 字节\n" % (start, len(buf)))
    strs = extract_strings(buf, start)
    if not strs:
        print("没找到可打印字符串")
        return 0

    print("找到 %d 条字符串（>=%d 字节）：\n" % (len(strs), MIN_LEN))
    for addr, s in strs[:80]:
        one = s.replace("\r", "\\r").replace("\n", "\\n")
        print("0x%08X  %s" % (addr, one[:110]))
    if len(strs) > 80:
        print("... 还有 %d 条" % (len(strs) - 80))
    return 0


if __name__ == "__main__":
    sys.exit(main())
