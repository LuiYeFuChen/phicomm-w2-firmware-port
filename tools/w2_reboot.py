#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""让 W2 自研固件自己复位进 BROM，无需人工拔插。

原理：固件主循环轮询 CDC 的 DTR 位（g_UsbACM.line_state bit0）。
本脚本在应用态串口上拉高 DTR 保持 800ms 再拉低，固件检测到这个
完整脉冲后调用 hal_wdt_software_reset()，芯片复位 → BROM 下载窗口
出现（USB 线仍插着）→ 预先挂着的 flash_v22_watch3.py 自动抓。

用法：
    python tools/w2_reboot.py                 # 自动找应用态串口并复位
    python tools/w2_reboot.py --port COM7    # 指定端口
    python tools/w2_reboot.py --wait-brom    # 复位后顺便等 BROM 口出现

注意：应用态 CDC 的 VID/PID 是 0E8D:0003，与 BROM 撞车，不能只按 PID
判断是否应用态。这里按「端口可打开且 echo 测试通过」来判定。
"""
import argparse
import sys
import time

import serial
from serial.tools import list_ports

DTR_HOLD_S = 0.8          # 固件要求 >= 600ms
VID = 0x0E8D


def ports():
    return list(list_ports.comports())


def is_app_port(p):
    """应用态 CDC：VID=0E8D，且能 echo（BROM 会按位取反而不是回显）。"""
    if (p.vid or 0) != VID:
        return False
    try:
        s = serial.Serial(p.device, 115200, timeout=0.3)
        s.reset_input_buffer()
        s.dtr = False
        time.sleep(0.05)
        s.write(b"W2Q")
        time.sleep(0.15)
        got = s.read(16)
        s.close()
        return got == b"W2Q"
    except Exception:
        return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", help="直接指定应用态串口，如 COM7")
    ap.add_argument("--wait-brom", action="store_true",
                    help="复位后等待 BROM 口出现（供后续刷机脚本抓）")
    args = ap.parse_args()

    if args.port:
        dev = args.port
        print(f"使用指定端口 {dev}", flush=True)
    else:
        cand = [p.device for p in ports() if is_app_port(p)]
        if not cand:
            print("FAIL: 没找到应用态 CDC 串口（VID=0E8D 且 echo 通过）", flush=True)
            return 2
        dev = cand[0]
        print(f"检测到应用态 CDC 串口 {dev}", flush=True)

    s = serial.Serial(dev, 115200, timeout=0.3)
    s.dtr = False
    time.sleep(0.3)                      # 先确保是稳定低电平
    print("发复位脉冲：DTR True → 保持 0.8s → False", flush=True)
    s.dtr = True
    time.sleep(DTR_HOLD_S)
    s.dtr = False
    try:
        s.close()
    except Exception:
        pass
    print("复位命令已发出，设备应立即重启", flush=True)

    if args.wait_brom:
        t0 = time.time()
        while time.time() - t0 < 25:
            for p in ports():
                if (p.vid or 0) == VID and (p.pid or 0) == 0x0003:
                    # 应用态 CDC 也是 0003，用「端口刚重新出现」判定：
                    # 先看它是否还能 echo，不能 echo 才是 BROM
                    try:
                        q = serial.Serial(p.device, 115200, timeout=0.25)
                        q.write(b"\xA0")
                        r = q.read(1)
                        q.close()
                        if r == b"\x5F":       # 按位取反 = 活 BROM
                            print(f"BROM 已出现: {p.device}", flush=True)
                            return 0
                    except Exception:
                        pass
            time.sleep(0.4)
        print("等待 BROM 超时（可能需要冷启动一次）", flush=True)
        return 3
    return 0


if __name__ == "__main__":
    sys.exit(main())
