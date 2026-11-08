#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
等应用真的跑过一轮之后，再读 flash 里的启动日志。

为什么需要这个脚本（前两轮踩的坑）：

    BROM 一旦握手成功，就会停在命令循环里等，不再继续它的 15 秒超时。
    也就是说，插上电立刻握手 = 把 BROM 按住 = 应用永远没机会运行 = flash
    里当然没有日志，只能读到一片 FF。

所以这里先**被动观察**，完全不碰串口：
    端口出现（BROM 上电）  ->  端口消失（BROM 超时，跳进应用）
    ->  端口再次出现（应用卡死，看门狗复位，BROM 回来）

走完这一圈，说明应用至少跑过一次，此时才握手读日志。

用法：
    python tools/brom_waitlog.py --seconds 600

只发 READ32(0xD1)，不发任何写/擦命令。
"""

import sys
import os
import time
import struct
import argparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, handshake, read32_safe
from serial.tools import list_ports

MAGIC       = 0x57424447        # "WBDG"
DONE        = 0xD0DE0001
BASE        = 0x083F0000
PAGE        = 256
SLOTS       = 40
TOTAL_BYTES = PAGE * (SLOTS + 1)

MTK_VID   = 0x0E8D
BROM_PID  = 0x0003

STAGE_NAMES = {
    1:  "进入 w2_app_main",
    2:  "时间基准 GPT 初始化完成",
    3:  "GPIO 初始化完成",
    4:  "I2C 初始化完成",
    5:  "PMU 初始化完成",
    6:  "显示初始化开始",
    7:  "port 层初始化完成",
    8:  "BMI160 初始化完成",
    9:  "YAS533 初始化完成",
    10: "MT2511 初始化完成",
    11: "LVGL 初始化完成",
    12: "显示驱动注册完成",
    13: "表盘初始化完成",
    14: "进入主循环",
    21: "LCD MTCMOS 上电",
    22: "DSI restore 回调",
    23: "LCD 控制器初始化完成",
    24: "DSI 初始化完成",
    25: "DPHY 时序配置完成",
    26: "硬复位完成（toggle_reset）",
    40: "init_te 完成",
    41: "背光已开",
    42: "屏幕初始化全部完成",
}


def brom_port():
    """当前是否有一个 0E8D:0003 的端口（只看，不打开）。"""
    for p in list_ports.comports():
        if p.vid == MTK_VID and p.pid == BROM_PID:
            return p
    return None


def describe(stage):
    if stage == DONE:
        return "*** 初始化全部完成，看门狗已关 ***"
    if 31 <= stage <= 38:
        return "正在发第 %d 条 DCS 命令" % (stage - 30)
    return STAGE_NAMES.get(stage, "未知阶段 %d" % stage)


def read_range(lnk, start, length, chunk=64):
    buf = bytearray()
    pos = start
    end = start + length
    while pos < end:
        n = min(chunk, (end - pos) // 4)
        if n <= 0:
            break
        d, st, note = read32_safe(lnk, pos, n)
        if not d:
            return bytes(buf), note
        buf += d
        pos += len(d)
    return bytes(buf), ""


def parse(data):
    if len(data) < PAGE + 4:
        return None, []
    magic = struct.unpack("<I", data[0:4])[0]
    stages = []
    for i in range(1, SLOTS + 1):
        off = i * PAGE
        if off + 4 > len(data):
            break
        v = struct.unpack("<I", data[off:off + 4])[0]
        if v == 0xFFFFFFFF:
            break
        stages.append(v)
    return magic, stages


def main():
    ap = argparse.ArgumentParser(description="等应用跑过一轮后读 flash 启动日志")
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--out", default="_dumps/dbg_flash.bin")
    args = ap.parse_args()

    deadline = time.time() + args.seconds

    print("阶段 A：等待 BROM 上电出现（被动观察，不打开端口）……", flush=True)
    while time.time() < deadline:
        if brom_port():
            break
        time.sleep(0.2)
    else:
        print("超时：没等到设备上电", flush=True)
        return 2
    print("  BROM 已出现", flush=True)

    print("阶段 B：等 BROM 自己超时并跳进应用（端口应消失）……", flush=True)
    gone_at = None
    while time.time() < deadline:
        if not brom_port():
            gone_at = time.time()
            break
        time.sleep(0.2)
    if gone_at is None:
        print("超时：端口一直没消失（BROM 被别的程序握住了？）", flush=True)
        return 2
    print("  端口已消失，说明 BROM 超时并跳进应用", flush=True)

    print("阶段 C：等应用卡死后看门狗复位、BROM 重新出现……", flush=True)
    while time.time() < deadline:
        p = brom_port()
        if p:
            print("  BROM 回来了：%s，握手读日志" % p.device, flush=True)
            break
        time.sleep(0.15)
    else:
        print("超时：BROM 没回来", flush=True)
        return 2

    # 再稳一下，避免端口刚枚举还没就绪
    time.sleep(0.4)

    lnk = Link(p.device, 115200)
    if not lnk.open_retry():
        print("端口打不开", flush=True)
        return 2
    try:
        if not handshake(lnk):
            print("握手失败", flush=True)
            return 2
        print("握手成功，读 0x%08X 起 %d 字节……" % (BASE, TOTAL_BYTES), flush=True)
        data, note = read_range(lnk, BASE, TOTAL_BYTES)
    finally:
        try:
            lnk.close()
        except Exception:
            pass

    if len(data) < PAGE + 4:
        print("读取失败：%s（只拿到 %d 字节）" % (note or "未知", len(data)), flush=True)
        return 2

    magic, stages = parse(data)
    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
    with open(args.out, "wb") as f:
        f.write(data)

    if magic != MAGIC:
        print("魔数不匹配（读到 0x%08X），应用可能仍然没跑起来" % magic, flush=True)
        return 2

    print("\n" + "=" * 68, flush=True)
    print("魔数 0x%08X (WBDG) 匹配，共记录 %d 个阶段" % (magic, len(stages)), flush=True)
    print("-" * 68, flush=True)
    for i, s in enumerate(stages):
        print("  [%2d] %4d  %s" % (i + 1, s, describe(s)), flush=True)
    if stages and stages[-1] != DONE:
        print("-" * 68, flush=True)
        print(">>> 最后停在这里：阶段 %d —— %s" % (stages[-1], describe(stages[-1])), flush=True)
    print("=" * 68, flush=True)
    print("已保存 %s" % args.out, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
