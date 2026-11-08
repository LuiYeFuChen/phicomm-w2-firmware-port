#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
读信标变量与其 RAM 别名，一次实验同时确定三件事。

背景：BROM 只能读 RAM 侧（0x00xxxxxx）的地址；VRAM 侧（0x10xxxxxx）无论
读什么都返回 0，说明那个窗口不在 BROM 的解码范围内。而应用的 .data/.bss
全在 VRAM 侧。所以要让 BROM 看到应用写的东西，必须走 VRAM -> RAM 的别名。

固件在 .bss 里放了一个全局数组 w2_dbg_slot（地址见 build 后的符号表），
每个阶段往里写 magic/stage/seq；同时把同样内容写到几个 RAM 绝对地址。

读回来按下面这四种组合判定：

  信标别名命中 + 绝对地址命中   别名成立、应用跑到 main、通道可用 → 直接看阶段
  信标别名命中 + 绝对地址没命中 应用跑到了，但 0x000F0000 那段不可写
  信标别名没命中 + 绝对地址命中 别名方向相反（需要换个偏移换算）
  两个都没命中                  应用压根没跑到 main，问题在更早的地方

用法：
    python tools/brom_beacon.py --beacon 0x10003984 --wait-cycle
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

ABS_RAM = [0x000F0000, 0x00100000, 0x00180000, 0x00200000]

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


def brom_port():
    for p in list_ports.comports():
        if p.vid == 0x0E8D and p.pid == 0x0003:
            return p
    return None


def wait_one_cycle(deadline):
    print("等 BROM 出现（被动观察，不碰端口）……", flush=True)
    if brom_port():
        print("  当前已有 0E8D:0003，先等它消失（拔线/断电）……", flush=True)
        while time.time() < deadline:
            if not brom_port():
                break
            time.sleep(0.2)
        else:
            return None
        print("  已消失", flush=True)
    while time.time() < deadline:
        if brom_port():
            break
        time.sleep(0.2)
    else:
        return None
    print("  BROM 已出现", flush=True)

    print("等 BROM 超时跳进应用……", flush=True)
    while time.time() < deadline:
        if not brom_port():
            break
        time.sleep(0.2)
    else:
        return None
    print("  端口已消失 → 应用开始运行", flush=True)

    print("等看门狗复位、BROM 回来……", flush=True)
    while time.time() < deadline:
        p = brom_port()
        if p:
            print("  BROM 回来了（%s）" % p.device, flush=True)
            time.sleep(0.4)
            return p
        time.sleep(0.15)
    return None


def main():
    ap = argparse.ArgumentParser(description="读信标与其 RAM 别名")
    ap.add_argument("--beacon", default="0x10003984", help="w2_dbg_slot 的 VRAM 地址")
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--port")
    ap.add_argument("--wait-cycle", action="store_true")
    args = ap.parse_args()

    beacon = int(args.beacon, 0)
    alias = beacon - 0x10000000 if beacon >= 0x10000000 else beacon

    deadline = time.time() + args.seconds
    dev = args.port
    if not dev and args.wait_cycle:
        p = wait_one_cycle(deadline)
        if not p:
            print("超时：没等到完整的一轮启动", flush=True)
            return 2
        dev = p.device
    if not dev:
        p = find_new_port(set(), args.seconds)
        if not p:
            print("超时：没等到设备", flush=True)
            return 2
        dev = p.device

    print("端口 %s" % dev, flush=True)
    lnk = Link(dev, 115200)
    if not lnk.open_retry():
        print("端口打不开", flush=True)
        return 2

    results = {}
    try:
        if not handshake(lnk):
            print("握手失败（可能是刷写残留的 DA）", flush=True)
            return 2
        print("握手成功\n", flush=True)

        targets = [
            (beacon, "信标 VRAM 侧"),
            (alias,  "信标 RAM 别名"),
        ] + [(a, "绝对写 %08X" % a) for a in ABS_RAM]

        for addr, name in targets:
            d, st, note = read32_safe(lnk, addr, 4)
            if not d or len(d) < 16:
                print("  0x%08X  %-16s 读失败 %s" % (addr, name, note), flush=True)
                continue
            vals = struct.unpack("<4I", d[:16])
            results[addr] = vals
            flag = "✅" if vals[0] == MAGIC else "  "
            print("  0x%08X  %-16s %s 0x%08X 0x%08X 0x%08X 0x%08X"
                  % (addr, name, flag, vals[0], vals[1], vals[2], vals[3]), flush=True)
    finally:
        try:
            lnk.close()
        except Exception:
            pass

    print("\n" + "=" * 70, flush=True)
    b_ok = beacon in results and results[beacon][0] == MAGIC
    a_ok = alias in results and results[alias][0] == MAGIC
    abs_hits = [a for a in ABS_RAM if a in results and results[a][0] == MAGIC]

    print("判定：", flush=True)
    print("  信标 VRAM 侧命中 :", "是" if b_ok else "否", flush=True)
    print("  信标 RAM 别名命中:", "是" if a_ok else "否", flush=True)
    print("  RAM 绝对地址命中 :", ("%d/%d %s" % (len(abs_hits), len(ABS_RAM),
                                           [hex(x) for x in abs_hits])) if abs_hits else "0/%d" % len(ABS_RAM),
          flush=True)
    print("-" * 70, flush=True)

    if a_ok:
        stage = results[alias][1]
        seq = results[alias][2]
        print("应用写 RAM 可见 ✅  stage=%d  seq=%d" % (stage, seq), flush=True)
        print(">>> %s" % describe(stage), flush=True)
    elif abs_hits:
        for a in abs_hits:
            stage, seq = results[a][1], results[a][2]
            print("0x%08X 命中  stage=%d seq=%d  %s" % (a, stage, seq, describe(stage)), flush=True)
    else:
        print("没有命中。说明应用没跑到 w2_dbg_init —— 问题在启动阶段，", flush=True)
        print("不是显示、不是 flash，而是 main 之前的代码。", flush=True)
    print("=" * 70, flush=True)
    return 0 if (a_ok or abs_hits) else 1


if __name__ == "__main__":
    sys.exit(main())
