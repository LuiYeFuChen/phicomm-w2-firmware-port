#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
BROM 只读探针 —— 只做握手，不读不写 flash。

用途：验证 H1（BROM 握手）。这是后续所有回读/刷写的前置条件。

原理：
    MT2523 进 BROM 下载模式后，USB 枚举为 CDC-ACM（VID:PID = 0E8D:0003），
    在 Windows 上就是一个普通串口。握手 = 依次发送 A0 0A 50 05 四个字节，
    每发一个字节，BROM 回它的按位取反（5F F5 AF FA）。

安全性：
    全程只发这 4 个字节。不发送任何读/写/擦命令，不改变设备任何状态。
    握手成功后脚本直接退出，设备会在窗口超时后自行正常启动。

用法：
    python tools/brom_probe.py --list          # 先看当前有哪些串口
    python tools/brom_probe.py                 # 等新串口出现并握手
    python tools/brom_probe.py --port COM7     # 直接指定端口（已插好时用）
    python tools/brom_probe.py --seconds 120   # 等待时长，默认 120 秒
"""

import argparse
import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("需要 pyserial：python -m pip install pyserial")

HANDSHAKE = bytes([0xA0, 0x0A, 0x50, 0x05])
MTK_VID = 0x0E8D


def show_ports():
    ports = list(list_ports.comports())
    if not ports:
        print("  (没有发现任何串口)")
        return
    for p in ports:
        vid = "%04X" % p.vid if p.vid is not None else "----"
        pid = "%04X" % p.pid if p.pid is not None else "----"
        mark = ""
        if p.vid == MTK_VID and p.pid == 0x0003:
            mark = "  <== BROM 下载模式"
        elif p.vid == MTK_VID:
            mark = "  <== MTK 设备"
        print("  %-8s %s:%s  %s%s" % (p.device, vid, pid, p.description, mark))


def snapshot():
    return {p.device for p in list_ports.comports()}


def find_brom(baseline, seconds):
    """优先找 VID:PID=0E8D:0003 的新串口；找不到就退回"任意新串口"。"""
    deadline = time.time() + seconds
    last_note = 0.0
    while time.time() < deadline:
        ports = list(list_ports.comports())
        cand = None
        for p in ports:
            if p.device in baseline:
                continue
            if p.vid == MTK_VID and p.pid == 0x0003:
                return p
            if cand is None:
                cand = p
        if cand is not None:
            return cand
        if time.time() - last_note > 5:
            left = int(deadline - time.time())
            print("  ... 等待新串口出现（剩余 %d 秒）" % left)
            last_note = time.time()
        time.sleep(0.15)
    return None


def handshake(dev, baud, tries=3):
    """返回 (成功?, 已完成的握手字节数)"""
    for attempt in range(1, tries + 1):
        try:
            with serial.Serial(dev, baud, timeout=0.05, write_timeout=0.3) as s:
                s.reset_input_buffer()
                s.reset_output_buffer()
                i = 0
                start = time.time()
                # BROM 的握手窗口只有几秒，单轮别超过 4 秒
                while i < len(HANDSHAKE) and time.time() - start < 4.0:
                    s.write(bytes([HANDSHAKE[i]]))
                    v = s.read(1)
                    if v and v[0] == (~HANDSHAKE[i]) & 0xFF:
                        i += 1
                    else:
                        i = 0
                if i == len(HANDSHAKE):
                    return True, i
        except serial.SerialException as e:
            # 枚举瞬间 Windows 常报 access denied，属正常，重试即可
            if attempt == tries:
                print("  打开 %s 失败：%s" % (dev, e))
                return False, 0
            time.sleep(0.15)
    return False, 0


def main():
    ap = argparse.ArgumentParser(description="BROM 只读探针（仅握手）")
    ap.add_argument("--list", action="store_true", help="列出当前串口后退出")
    ap.add_argument("--port", help="直接指定端口，不从新串口里找")
    ap.add_argument("--baud", type=int, default=115200, help="波特率（CDC 下无实际影响）")
    ap.add_argument("--seconds", type=int, default=120, help="等待新串口的最长秒数")
    args = ap.parse_args()

    if args.list:
        print("当前串口：")
        show_ports()
        return 0

    if args.port:
        dev = args.port
        print("使用指定端口 %s" % dev)
    else:
        base = snapshot()
        print("已记录 %d 个现有串口，等待新设备接入……" % len(base))
        print("（现在请把手表关机，然后插上 USB 线）")
        p = find_brom(base, args.seconds)
        if p is None:
            print("超时：%d 秒内没有新串口出现。" % args.seconds)
            print("当前串口：")
            show_ports()
            return 2
        dev = p.device
        vid = "%04X" % p.vid if p.vid is not None else "----"
        pid = "%04X" % p.pid if p.pid is not None else "----"
        print("发现新串口 %s  (%s:%s  %s)" % (dev, vid, pid, p.description))

    print("开始握手（只发 A0 0A 50 05，不发任何读写命令）……")
    ok, got = handshake(dev, args.baud)
    if ok:
        print("握手成功 ✅  BROM 在 %s 上响应了" % dev)
        print("H1 通过。设备会在窗口超时后自行正常启动。")
        return 0
    print("握手失败 ❌  已完成的握手字节数 = %d / 4" % got)
    print("排查顺序：")
    print("  1. 窗口太短 —— 先跑脚本再插线，不要插好才跑")
    print("  2. 设备没进 BROM —— 确认是关机状态插线，不是开机后插线")
    print("  3. 驱动问题 —— 看设备管理器里是不是「USB 串行设备」且无黄色感叹号")
    return 1


if __name__ == "__main__":
    sys.exit(main())
