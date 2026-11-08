#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
抓取 W2 的启动进度日志（黑匣子在 flash 里）。

固件用看门狗制造"卡死→复位→BROM 再来"的循环，每次复位后 BROM 停约 15 秒。
日志打在 flash 的 0x083F0000（EPO 保留区），每个阶段占一个 256 字节页，
首字是阶段号。BROM 的 READ32 能稳定读 flash。

难点：BROM 窗口在"应用还没跑过"的时候也会出现，那两页还是擦除态（FF）。
所以这里读到魔数才算数，否则关端口等下一个窗口。

用法：
    python tools/brom_getlog.py --seconds 600

只发 READ32(0xD1)，不发任何写/擦命令。
"""

import sys
import os
import time
import struct
import argparse

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import (Link, handshake, read32_safe, find_new_port)
from serial.tools import list_ports


MAGIC        = 0x57424447        # "WBDG"
DONE         = 0xD0DE0001
BASE         = 0x083F0000
PAGE         = 256
SLOTS        = 40
TOTAL_BYTES  = PAGE * (SLOTS + 1)

# 阶段号 -> 说明
STAGE_NAMES = {
    1:  "进入 w2_app_main（看门狗已开，flash 日志已擦好）",
    2:  "时间基准 GPT 初始化完成",
    3:  "GPIO 初始化完成",
    4:  "I2C 初始化完成",
    5:  "PMU 初始化完成",
    6:  "显示初始化返回（w2_display_init）",
    7:  "port 层初始化完成（GNSS/音频）",
    8:  "BMI160 初始化完成",
    9:  "YAS533 初始化完成",
    10: "MT2511 初始化完成",
    11: "LVGL lv_init 完成",
    12: "显示驱动注册完成",
    13: "表盘初始化完成",
    14: "进入主循环",
    20: "进入 w2_lcd_init",
    21: "MTCMOS 上电完成",
    22: "DSI 恢复完成",
    23: "LCD 控制器初始化完成",
    24: "DSI 初始化完成",
    25: "DPHY 时序设置完成",
    26: "硬复位完成（toggle_reset）",
    40: "init_te 完成",
    41: "背光已开",
    42: "屏幕初始化全部完成",
}


def describe(stage):
    if stage == DONE:
        return "*** 初始化全部完成，看门狗已关 ***"
    if 31 <= stage <= 38:
        return "正在发第 %d 条 DCS 命令" % (stage - 30)
    return STAGE_NAMES.get(stage, "未知阶段 %d" % stage)


def read_range(lnk, start, length, chunk_dwords=64):
    """分块读，返回完整 bytes（读不满就返回已读到的部分）。"""
    buf = bytearray()
    pos = start
    end = start + length
    while pos < end:
        n = min(chunk_dwords, (end - pos) // 4)
        if n <= 0:
            break
        d, st, note = read32_safe(lnk, pos, n)
        if not d:
            return bytes(buf), note
        buf += d
        pos += len(d)
    return bytes(buf), ""


def parse(data):
    """按页解析。返回 (magic, 阶段列表)。"""
    if len(data) < PAGE + 4:
        return None, []
    magic = struct.unpack("<I", data[0:4])[0]
    stages = []
    for i in range(1, SLOTS + 1):
        off = i * PAGE
        if off + 4 > len(data):
            break
        v = struct.unpack("<I", data[off:off + 4])[0]
        if v == 0xFFFFFFFF:          # 擦除态，说明到这里就停了
            break
        stages.append(v)
    return magic, stages


def main():
    ap = argparse.ArgumentParser(description="抓取 W2 启动日志（flash 版）")
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--out", default="_dumps/dbg_flash.bin")
    ap.add_argument("--dump-any", action="store_true",
                    help="魔数不匹配时也保存原始内容")
    args = ap.parse_args()

    deadline = time.time() + args.seconds
    attempt = 0

    while time.time() < deadline:
        base = {p.device for p in list_ports.comports()}
        p = find_new_port(base, max(1, int(deadline - time.time())))
        if not p:
            break
        attempt += 1
        print("\n--- 第 %d 次尝试：%s (%04X:%04X) ---"
              % (attempt, p.device, p.vid or 0, p.pid or 0))

        lnk = Link(p.device, 115200)
        if not lnk.open_retry():
            print("  端口打不开，等下一个窗口")
            continue

        try:
            try:
                ok = handshake(lnk)
            except Exception as e:
                print("  握手异常 %s" % type(e).__name__)
                ok = False
            if not ok:
                print("  握手失败（可能是刷写留下的 DA），等下一个窗口")
                time.sleep(0.4)
                continue

            print("  握手成功，读 0x%08X 起 %d 字节……" % (BASE, TOTAL_BYTES))
            data, note = read_range(lnk, BASE, TOTAL_BYTES)
            if len(data) < PAGE + 4:
                print("  读取失败：%s（只拿到 %d 字节）" % (note or "未知", len(data)))
                continue

            magic, stages = parse(data)
            if magic != MAGIC:
                print("  魔数不匹配（读到 0x%08X），flash 里还不是本次启动的日志"
                      % (struct.unpack("<I", data[0:4])[0]))
                if args.dump_any:
                    os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
                    with open(args.out, "wb") as f:
                        f.write(data)
                    print("  已保存原始内容到 %s" % args.out)
                continue

            print("\n" + "=" * 66)
            print("魔数 0x%08X (WBDG) 匹配，共记录 %d 个阶段" % (magic, len(stages)))
            print("-" * 66)
            for i, s in enumerate(stages):
                print("  [%2d] %4d  %s" % (i + 1, s, describe(s)))
            if stages and stages[-1] != DONE:
                print("-" * 66)
                print(">>> 最后停在这里：阶段 %d —— %s" % (stages[-1], describe(stages[-1])))
            print("=" * 66)

            os.makedirs(os.path.dirname(args.out) or ".", exist_ok=True)
            with open(args.out, "wb") as f:
                f.write(data)
            print("已保存 %s" % args.out)
            return 0
        finally:
            try:
                lnk.close()
            except Exception:
                pass

    print("\n超时：%d 次尝试都没读到有效日志" % attempt)
    return 2


if __name__ == "__main__":
    sys.exit(main())
