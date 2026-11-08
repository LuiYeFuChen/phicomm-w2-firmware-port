#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""实时监测 MTK 设备状态：端口增删 + ATCI 被动数据。

用法: python -u tools/monitor_state.py --seconds 120
"""
import argparse
import time

import serial
from serial.tools import list_ports

MTK_VID = 0x0E8D
# 官方固件 ATCI 端口 / 自研固件下载模式 区分
PID_ATCI = 0x23
PID_BROM = 0x0003

ATCI_PORT = "COM5"


def snapshot():
    out = []
    for p in list_ports.comports():
        if (p.vid or 0) == MTK_VID:
            out.append((p.device, p.pid or 0))
    return sorted(out)


def label(pid):
    if pid == PID_BROM:
        return "下载模式(BROM)"
    if pid == PID_ATCI:
        return "官方应用(ATCI)"
    return "其他"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--seconds", type=int, default=120)
    args = ap.parse_args()

    t0 = time.time()
    last_key = None
    atci = None
    opened_for = None
    chunks = 0
    total_bytes = 0

    while time.time() - t0 < args.seconds:
        cur = snapshot()
        key = tuple(cur)

        if key != last_key:
            ts = time.strftime("%H:%M:%S")
            if not cur:
                print("[%s] 无 MTK 设备（USB 未枚举 / 已断电 / 重启中）" % ts, flush=True)
            else:
                desc = ", ".join("%s=%s(%s)" % (d, hex(pid), label(pid)) for d, pid in cur)
                print("[%s] %s" % (ts, desc), flush=True)
            last_key = key

        # ATCI 端口可用时做被动读，不主动写，避免把命令队列堵住
        ports_txt = {d for d, _ in cur}
        if ATCI_PORT in ports_txt:
            if atci is None or opened_for != ATCI_PORT:
                try:
                    atci = serial.Serial(ATCI_PORT, 115200, timeout=0.05)
                    opened_for = ATCI_PORT
                    print("[%s] 已打开 %s 做被动监听" % (time.strftime("%H:%M:%S"), ATCI_PORT), flush=True)
                except Exception as e:
                    print("[%s] 打开 %s 失败: %s" % (time.strftime("%H:%M:%S"), ATCI_PORT, e), flush=True)
                    atci = None
            if atci is not None:
                try:
                    data = atci.read(4096)
                    if data:
                        chunks += 1
                        total_bytes += len(data)
                        txt = data.decode("utf-8", "replace")
                        txt = txt.replace("\r", "\\r").replace("\n", "\\n")
                        print("[%s] ATCI数据(%dB): %s" % (time.strftime("%H:%M:%S"), len(data), txt[:300]), flush=True)
                except Exception as e:
                    print("[%s] 读 %s 异常(可能已掉线): %s" % (time.strftime("%H:%M:%S"), ATCI_PORT, e), flush=True)
                    try:
                        atci.close()
                    except Exception:
                        pass
                    atci = None
        else:
            if atci is not None:
                try:
                    atci.close()
                except Exception:
                    pass
                atci = None
                opened_for = None
                print("[%s] %s 已消失，关闭句柄" % (time.strftime("%H:%M:%S"), ATCI_PORT), flush=True)

        time.sleep(0.2)

    if atci is not None:
        try:
            atci.close()
        except Exception:
            pass
    print("=== 监测结束：ATCI 收到 %d 段 / %d 字节 ===" % (chunks, total_bytes), flush=True)


if __name__ == "__main__":
    main()
