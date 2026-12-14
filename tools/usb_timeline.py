#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
USB 枚举时间线监控：记录设备插上后每一步枚举成什么，用来判断应用到底跑没跑。

判据：
  · 只出现 0E8D:0003  → 一直停在 BROM，应用从未成功接管 USB
  · 出现别的 PID      → 应用跑起来了（USB 设备栈由应用初始化）
  · 0003 周期性消失/重现 → BROM↔应用 之间在复位循环

用法：
  python tools/usb_timeline.py --seconds 45
"""

import argparse
import sys
import time

try:
    from serial.tools import list_ports
except ImportError:
    sys.exit("需要 pyserial")

MTK_VID = 0x0E8D
BROM_PID = 0x0003

PID_NAME = {
    0x0003: "BROM",
    0x0023: "应用(原厂/自研CDC)",
    0x2000: "preloader?",
}


def snapshot():
    out = {}
    for p in list_ports.comports():
        if p.vid is None:
            continue
        out[p.device] = (p.vid, p.pid, p.serial_number or "")
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=45)
    ap.add_argument("--interval", type=float, default=0.25)
    args = ap.parse_args()

    t0 = time.time()
    last = None
    print("监控 USB 枚举 %d 秒（现在可以拔插设备）……\n" % args.seconds)

    while time.time() - t0 < args.seconds:
        cur = snapshot()
        if cur != last:
            ts = time.time() - t0
            if not cur:
                print("[%6.2fs] (无串口设备)" % ts)
            else:
                for dev in sorted(cur):
                    vid, pid, sn = cur[dev]
                    tag = ""
                    if vid == MTK_VID:
                        tag = "  <== MTK %s" % PID_NAME.get(pid, "?")
                    print("[%6.2fs] %s  %04X:%04X%s" % (ts, dev, vid, pid, tag))
            last = cur
        time.sleep(args.interval)

    print("\n监控结束。")


if __name__ == "__main__":
    sys.exit(main())
