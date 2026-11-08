#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
读 RAM 里的启动进度槽（8 个候选地址全读，哪个有魔数算哪个）。

固件把同一个进度同时写到 VRAM(0x1000xxxx) 和 RAM(0x0000xxxx) 两侧共 8 个地址，
这里逐个读回来，用来同时回答两个问题：
    Q1 应用写的 RAM，BROM 能不能读到？
    Q2 VRAM 与 RAM 是不是同一片 SRAM 的两个别名？

用法：
    python tools/brom_ramlog.py --seconds 600
    python tools/brom_ramlog.py --port COM8          # 端口已经在了就直接读

只发 READ32(0xD1)，不发任何写/擦命令。
"""

import sys
import os
import time
import struct
import argparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, handshake, read32_safe, find_new_port
from serial.tools import list_ports

MAGIC = 0x57424447        # "WBDG"
DONE  = 0xD0DE0001

CANDIDATES = [
    0x100F0000, 0x000F0000,
    0x10100000, 0x00100000,
    0x10180000, 0x00180000,
    0x10200000, 0x00200000,
]

STAGE_NAMES = {
    1:  "进入 w2_app_main",
    2:  "时间基准 GPT 初始化完成",
    3:  "GPIO 初始化完成",
    4:  "I2C 初始化完成",
    5:  "PMU 初始化完成",
    6:  "显示初始化完成（w2_display_init）",
    7:  "port 层初始化完成（GNSS/音频）",
    8:  "BMI160 初始化完成",
    9:  "YAS533 初始化完成",
    10: "MT2511 初始化完成",
    11: "LVGL 初始化完成",
    12: "显示驱动注册完成",
    13: "表盘初始化完成",
    14: "进入主循环",
    20: "进入 w2_lcd_init",
    21: "LCD MTCMOS 上电",
    22: "DSI restore 回调完成",
    23: "LCD 控制器初始化完成",
    24: "DSI 初始化完成",
    25: "DPHY 时序配置完成",
    26: "面板硬复位完成",
    40: "init_te 完成",
    41: "背光已开",
    42: "屏幕初始化全部完成",
}


def describe(stage):
    if stage == DONE:
        return "*** 初始化全部走完，看门狗已关 ***"
    if 31 <= stage <= 38:
        return "正在发第 %d 条 DCS 初始化命令" % (stage - 30)
    return STAGE_NAMES.get(stage, "未知阶段 %d" % stage)


def read_slot(lnk, addr):
    d, st, note = read32_safe(lnk, addr, 4)
    if not d or len(d) < 16:
        return None, note
    return struct.unpack("<4I", d[:16]), ""


def wait_one_cycle(deadline):
    """被动等待「BROM 出现 → 消失（跳进应用）→ 再出现（看门狗复位）」一轮。

    不打开端口。原因是 BROM 一旦握手成功就会停在命令循环里等，不再继续它的
    15 秒超时——提前握手等于把应用按住不让它跑，那时读到的只会是上一次的旧值。
    """
    def brom():
        for p in list_ports.comports():
            if p.vid == 0x0E8D and p.pid == 0x0003:
                return p
        return None

    print("阶段 A：等 BROM 出现（被动观察，不碰端口）……", flush=True)
    # 如果此刻已经有一个 0E8D:0003（多半是刷写留下的 DA，或上一轮的 BROM），
    # 先等它消失，否则下面的 A/B/C 会被这个"陈旧"的端口骗过去。
    if brom():
        print("  当前已有 0E8D:0003，先等它消失（拔线/断电）……", flush=True)
        while time.time() < deadline:
            if not brom():
                break
            time.sleep(0.2)
        else:
            return None
        print("  已消失", flush=True)

    while time.time() < deadline:
        if brom():
            break
        time.sleep(0.2)
    else:
        return None
    print("  BROM 已出现", flush=True)

    print("阶段 B：等 BROM 超时跳进应用（端口应消失）……", flush=True)
    while time.time() < deadline:
        if not brom():
            break
        time.sleep(0.2)
    else:
        return None
    print("  端口已消失 → 应用开始运行", flush=True)

    print("阶段 C：等应用卡死、看门狗复位、BROM 回来……", flush=True)
    while time.time() < deadline:
        p = brom()
        if p:
            print("  BROM 回来了（%s），读进度槽" % p.device, flush=True)
            time.sleep(0.4)
            return p
        time.sleep(0.15)
    return None


def main():
    ap = argparse.ArgumentParser(description="读 RAM 启动进度槽")
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--port")
    ap.add_argument("--wait-cycle", action="store_true",
                    help="先等应用跑过一轮再读（推荐：避免读到上一次的旧值）")
    args = ap.parse_args()

    deadline = time.time() + args.seconds
    dev = args.port
    if not dev and args.wait_cycle:
        p = wait_one_cycle(deadline)
        if not p:
            print("超时：没等到完整的一轮启动", flush=True)
            return 2
        dev = p.device
    if not dev:
        print("等待 BROM 出现……", flush=True)
        base = {p.device for p in list_ports.comports()}
        p = find_new_port(base, args.seconds)
        if not p:
            print("超时：没等到设备", flush=True)
            return 2
        dev = p.device
    print("使用端口 %s" % dev, flush=True)

    lnk = Link(dev, 115200)
    if not lnk.open_retry():
        print("端口打不开", flush=True)
        return 2
    try:
        if not handshake(lnk):
            print("握手失败（可能是刷写残留的 DA）", flush=True)
            return 2
        print("握手成功，读 %d 个候选地址……\n" % len(CANDIDATES), flush=True)

        found = []
        for a in CANDIDATES:
            vals, note = read_slot(lnk, a)
            if vals is None:
                print("  0x%08X  读取失败：%s" % (a, note), flush=True)
                continue
            magic, stage, seq, rsv = vals
            if magic == MAGIC:
                print("  0x%08X  ✅ 魔数命中  stage=%d  seq=%d" % (a, stage, seq), flush=True)
                found.append((a, stage, seq))
            else:
                print("  0x%08X  --  0x%08X 0x%08X 0x%08X 0x%08X" % (a, magic, stage, seq, rsv),
                      flush=True)
    finally:
        try:
            lnk.close()
        except Exception:
            pass

    print(flush=True)
    if not found:
        print("所有候选地址都没有魔数。两种可能：", flush=True)
        print("  1) 应用还没跑过（BROM 被提前握手按住）—— 断电重来，插上后先别读，等 20 秒", flush=True)
        print("  2) 应用写 RAM 后又被清掉（复位时 RAM 被重新初始化）", flush=True)
        return 2

    print("=" * 68, flush=True)
    print("有效槽：%d / %d" % (len(found), len(CANDIDATES)), flush=True)
    for a, stage, seq in found:
        print("  0x%08X  stage=%d (%s)  seq=%d" % (a, stage, describe(stage), seq), flush=True)

    # 同名偏移成对出现，说明 VRAM 与 RAM 是别名
    pairs = [(0x100F0000, 0x000F0000), (0x10100000, 0x00100000),
             (0x10180000, 0x00180000), (0x10200000, 0x00200000)]
    hit = {a for a, _, _ in found}
    alias = [(v, r) for v, r in pairs if v in hit and r in hit]
    print("-" * 68, flush=True)
    if alias:
        print("VRAM 与 RAM 同偏移成对命中 → 两者是同一片 SRAM 的别名", flush=True)
        for v, r in alias:
            print("  0x%08X ≡ 0x%08X" % (v, r), flush=True)
    else:
        print("VRAM 与 RAM 没有成对命中 → 两者可能是不同的存储体", flush=True)

    stages = sorted({s for _, s, _ in found})
    last = max(stages) if stages else 0
    print("-" * 68, flush=True)
    if stages:
        print("阶段序列：%s" % " → ".join(str(s) for s in stages), flush=True)
    if last and last != DONE:
        print(">>> 最后停在阶段 %d —— %s" % (last, describe(last)), flush=True)
    elif last == DONE:
        print(">>> 初始化全部走完，问题在主循环或之后的显示刷新", flush=True)
    print("=" * 68, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
