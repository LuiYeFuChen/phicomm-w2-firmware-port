#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""趁 BROM 窗口握手，读出启动阶段槽 w2_dbg_slot。

背景（2026-11-25）：
  * 自研固件 USB PID 与 BROM 同为 0x0003，无法从 PID 判断；
  * 设备可能处在"BROM 等握手 12s -> 超时 -> 启动"的循环里，
    端口会周期性出现/消失，所以本工具自己等端口出现；
  * w2_dbg_slot 已移到 .noncached_zidata（物理 0x00033AA0），
    BROM 按物理地址直读即可，不受 data cache 影响。

判据：slot[0]=0x57424447('WBDG') 说明应用写过；slot[1]=stage 阶段号；
      slot[2]=seq 心跳计数。全 0 说明应用一次都没跑起来。

用法：
    python tools/brom_slot_read.py               # 默认读 4 个字
    python tools/brom_slot_read.py --watch 8     # 连读 8 轮，看是否变化
"""
import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from serial.tools import list_ports
from brom_dump import Link, handshake, read32

SLOT = 0x00033AA0
DONE_MAGIC = 0x57424447


def wait_port(timeout=70):
    t0 = time.time()
    while time.time() - t0 < timeout:
        for p in list_ports.comports():
            if (p.vid or 0) == 0x0E8D and (p.pid or 0) == 0x0003:
                return p.device
        time.sleep(0.05)
    return None


def try_read(port):
    lnk = Link(port)
    if not lnk.open_retry(tries=4, delay=0.1):
        return None, "端口打不开"
    try:
        lnk.s.reset_input_buffer()
        if not handshake(lnk, tries=2):
            return None, "握手失败（不在 BROM 窗口）"
        d, st, note = read32(lnk, SLOT, 4)
        if not d:
            return None, "读失败: %s" % note
        return d, note
    finally:
        try:
            lnk.close()
        except Exception:
            pass


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--watch", type=int, default=1, help="连读几轮")
    args = ap.parse_args()

    for r in range(args.watch):
        port = wait_port()
        if not port:
            print("[slot] 等不到 0E8D:0003 端口", flush=True)
            return 2
        d, note = try_read(port)
        if d is None:
            print("[slot] %s  -> %s" % (port, note), flush=True)
        else:
            v = struct.unpack("<4I", d)
            magic_ok = (v[0] == DONE_MAGIC)
            print("[slot] %s  magic=%08X(%s) stage=%d seq=%d raw=%s"
                  % (port, v[0], "WBDG" if magic_ok else "空/旧",
                     v[1], v[2], d.hex()), flush=True)
            if v[1] == 0 and v[2] == 0:
                print("[slot]   => 应用一次都没跑起来（槽从未被写）", flush=True)
        time.sleep(0.2)
    return 0


if __name__ == "__main__":
    sys.exit(main())
