#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
时间编码法读启动进度：不写任何存储，靠看门狗复位间隔反推卡在第几步。

原理（见 hal/drivers/w2_dbg.c 顶部注释）：
    固件每到一个阶段先喂狗、再固定延时 1 秒。
    卡死后，最后一次喂狗之后 15 秒看门狗复位，BROM 重新出现。于是

        间隔 = 已执行阶段数 × 1s + 15s + 复位与 BROM 启动开销

    阶段数 k ≈ 间隔 - 16

本脚本只被动观察 USB 端口的出现/消失，不打开串口，所以不会像握手那样把
BROM 按在命令循环里（那会让应用永远没有机会运行）。

做法是记录一条时间线，再把相邻的"端口消失 → 端口重新出现"配对求间隔，
自动跳过明显是拔插造成的事件。

用法：
    python tools/brom_timing.py --seconds 240
"""

import sys
import os
import time
import argparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from serial.tools import list_ports

WDT_SECONDS = 15.0
STEP        = 1.0
OVERHEAD    = 1.0

STAGE_NAMES = {
    1:  "进入 w2_app_main",
    2:  "时间基准 GPT 初始化完成",
    3:  "GPIO 初始化完成",
    4:  "I2C 初始化完成",
    5:  "PMU 初始化完成",
    20: "进入 w2_lcd_init",
    21: "LCD MTCMOS 上电",
    22: "DSI restore 回调完成",
    23: "LCD 控制器初始化开始（hal_display_lcd_init）",
    60: "进入 hal_display_lcd_init",
    61: "display_lcd_init 返回（寄存器清零/设命令数据地址）",
    62: "display_lcd_init_para 返回",
    63: "hal_display_color_init 返回",
    64: "注册 LCD 中断处理函数",
    65: "设置 LCD 中断优先级",
    66: "使能 LCD 中断（本工程已关闭此步）",
    67: "hal_display_lcd_init 走到 return（含睡眠句柄注册）",
    50: "DSI 初始化前探针起点",
    51: "微秒延时（GPT4）可用",
    52: "DSI PHY 的 ULPS 标志已清",
    24: "DSI 初始化完成",
    25: "DPHY 时序配置完成",
    26: "面板硬复位完成（toggle_reset）",
    31: "第 1 条 DCS 命令", 32: "第 2 条 DCS 命令", 33: "第 3 条 DCS 命令",
    34: "第 4 条 DCS 命令", 35: "第 5 条 DCS 命令", 36: "第 6 条 DCS 命令",
    37: "第 7 条 DCS 命令", 38: "第 8 条 DCS 命令",
    71: "第 7 条 DCS 命令（0x29 Display On）返回，RACK 应答已加",
    72: "DCS 0x35 Set Tear On（TE 输出使能，新增）",
    40: "init_te（LCD 时序发生器）完成",
    41: "背光已开",
    42: "屏幕初始化全部完成",
    43: "开始推第一帧（整屏纯色）",
    44: "第一帧推完（等 FRAME_DONE 结束或超时）",
    6:  "显示初始化返回",
    7:  "port 层初始化完成（GNSS/音频）",
    8:  "BMI160 初始化完成",
    9:  "YAS533 初始化完成",
    10: "MT2511 初始化完成",
    11: "LVGL 初始化完成",
    12: "显示驱动注册完成",
    13: "表盘初始化完成",
    14: "进入主循环",
}

# mark 的实际调用顺序（代码执行先后）
ORDER = [1, 2, 3, 4, 5,
         20, 73, 21, 22, 23,
         60, 61, 62, 63,
         24,
         50, 51, 52,
         25, 26,
         31, 32, 33, 72, 34, 35, 36, 37, 71, 38,
         40, 41, 42, 43, 44,
         6, 7, 8, 9, 10, 11, 12, 13, 14]


def brom_port():
    for p in list_ports.comports():
        if p.vid == 0x0E8D and p.pid == 0x0003:
            return p
    return None


def describe_k(k):
    if k < 0:
        return "间隔短于看门狗周期 —— 复位不是我们这条看门狗造成的"
    if k == 0:
        return "连第一次 mark 都没走完 → 卡在 w2_dbg_init 内部，或更早的 Reset_Handler"
    if k > len(ORDER):
        return "执行次数超过 mark 总数 %d，测量有偏差" % len(ORDER)
    stage = ORDER[k - 1]
    nxt = ORDER[k] if k < len(ORDER) else None
    return "执行完第 %d 步（阶段 %d：%s）→ 卡在下一步%s" % (
        k, stage, STAGE_NAMES.get(stage, "阶段 %d" % stage),
        "（阶段 %d：%s）" % (nxt, STAGE_NAMES.get(nxt, "")) if nxt else "")


def main():
    ap = argparse.ArgumentParser(description="时间编码法读启动进度")
    ap.add_argument("--seconds", type=int, default=240)
    args = ap.parse_args()

    end = time.time() + args.seconds
    t0 = time.time()
    events = []          # (时间, 'up'/'down')
    prev = None
    print("记录端口时间线 %d 秒……" % args.seconds, flush=True)

    while time.time() < end:
        cur = brom_port() is not None
        if cur != prev:
            events.append((time.time(), "up" if cur else "down"))
            print("  [%6.2fs] %s" % (time.time() - t0, "端口出现" if cur else "端口消失"),
                  flush=True)
            prev = cur
        time.sleep(0.05)

    print(flush=True)
    if not events:
        print("整段时间里没有任何 0E8D:0003 端口 —— 检查线有没有插好", flush=True)
        return 2

    # 配对：down 之后紧接的 up
    pairs = []
    for i in range(len(events) - 1):
        if events[i][1] == "down" and events[i + 1][1] == "up":
            pairs.append(events[i + 1][0] - events[i][0])

    if not pairs:
        print("没抓到完整的「消失→出现」配对。可能应用初始化全跑完、", flush=True)
        print("看门狗被关掉，设备再也不复位了——那反而是好消息。", flush=True)
        return 1

    print("=" * 72, flush=True)
    print("间隔样本：%s" % ", ".join("%.2fs" % g for g in pairs), flush=True)
    print("-" * 72, flush=True)

    best = [g for g in pairs if g >= 5.0]
    if not best:
        print("所有间隔都小于 5 秒 —— 这些都是拔插或枚举抖动，不是复位周期", flush=True)
        return 2

    for g in best:
        k = int(round((g - WDT_SECONDS - OVERHEAD) / STEP))
        print("间隔 %.2fs → k = (%0.2f - %.0f - %.1f)/%.1f = %d"
              % (g, g, WDT_SECONDS, OVERHEAD, STEP, k), flush=True)
        print("   %s" % describe_k(k), flush=True)
    print("=" * 72, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
