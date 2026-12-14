#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
抽样校验 flash 里刷进去的应用镜像是否与本地 bin 一致。

背景：刷机工具报 100% Done 不代表内容真的写对了（分段/长度/擦除区间都可能出问题）。
若 bin 中段实际是 0xFF，CPU 执行到那里会 HardFault —— 表现就是"开机即复位循环"。

★ BROM 握手是一次性协议：一旦握手成功，设备停在"等命令"状态，之后新开会话
  再发握手序列会被忽略，表现为"端口在、握手永远失败"。所以本脚本**先直读**
  （假定已握手），直读不通才尝试握手。

用法：
  python tools/verify_flash_sample.py --port COM7 --bin build/w2_firmware.bin
  python tools/verify_flash_sample.py --port COM7 --full     # 全量 1.13MB 逐段比对（慢）
"""

import argparse
import os
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, handshake, read32_safe  # noqa: E402

BASE = 0x08010000
SAMPLE_OFFSETS = [0x0, 0x400, 0x1000, 0x10000, 0x40000, 0x80000, 0xB0000, 0xE0000, 0x110000]
SAMPLE_LEN = 256


def open_and_sync(port, wait):
    """返回一个可用链路：优先直读探测，必要时握手。"""
    deadline = time.time() + wait
    lnk = None
    while time.time() < deadline:
        try:
            lnk = Link(port)
            if not lnk.open_retry(tries=8):
                time.sleep(0.4)
                continue
            lnk.s.reset_input_buffer()
            # 直读探测：读 1 个 dword，能拿到就说明会话已握手
            d, st, note = read32_safe(lnk, BASE, 1)
            if d:
                print("会话已握手，直接读 ✅")
                return lnk
            lnk.close()
            # 直读不通：试试是否处于未握手状态
            lnk = Link(port)
            if lnk.open_retry(tries=8) and handshake(lnk):
                print("握手成功 ✅")
                return lnk
            lnk.close()
        except Exception as e:
            print("  探测异常 %s" % type(e).__name__)
            try:
                if lnk:
                    lnk.close()
            except Exception:
                pass
        time.sleep(0.4)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--bin", default="build/w2_firmware.bin")
    ap.add_argument("--wait", type=int, default=60, help="等会话可用的秒数")
    ap.add_argument("--full", action="store_true", help="全量逐段比对（慢，~1MB）")
    args = ap.parse_args()

    data = open(args.bin, "rb").read()
    print("bin: %s  %d 字节 (0x%X)" % (args.bin, len(data), len(data)))

    lnk = open_and_sync(args.port, args.wait)
    if lnk is None:
        print("拿不到可用 BROM 会话（需要拔插 USB 重新进 BROM）")
        return 2

    if args.full:
        offsets = list(range(0, len(data), 0x10000))
        print("全量模式：%d 块 × 64KB\n" % len(offsets))
    else:
        offsets = [o for o in SAMPLE_OFFSETS if o < len(data)]

    npass = nfail = 0
    bad = []
    for off in offsets:
        addr = BASE + off
        n = min(0x10000 if args.full else SAMPLE_LEN, len(data) - off)
        n &= ~3
        if n <= 0:
            break
        d, st, note = read32_safe(lnk, addr, n // 4, echo_timeout=1.0)
        if not d or len(d) != n:
            print("0x%08X (bin+0x%06X) 读取失败: %s" % (addr, off, note))
            nfail += 1
            bad.append((off, "read-fail"))
            continue
        exp = data[off:off + n]
        if d == exp:
            npass += 1
            if args.full:
                sys.stdout.write("\r  bin+0x%06X ✅   " % off)
                sys.stdout.flush()
            else:
                print("0x%08X (bin+0x%06X) ✅ 一致" % (addr, off))
        else:
            diff = sum(1 for i in range(n) if d[i] != exp[i])
            print("\n0x%08X (bin+0x%06X) ❌ 不一致（%d/%d 字节不同）" % (addr, off, diff, n))
            print("     flash: %s" % d[:32].hex())
            print("     bin  : %s" % exp[:32].hex())
            if all(b == 0xFF for b in d):
                print("     ⚠ 整块 0xFF —— 这块根本没被写入（擦除态）")
            nfail += 1
            bad.append((off, "mismatch"))

    print("\n汇总: 一致 %d / 不一致 %d" % (npass, nfail))
    if bad:
        print("问题块: %s" % bad)
    lnk.close()
    return 0 if nfail == 0 else 1


if __name__ == "__main__":
    sys.exit(main())
