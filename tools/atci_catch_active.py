#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""抓住 DSI 活动态并拍完整寄存器快照（快速版，单次读约 23ms）。

关键：官方是面板自刷新模式，平时 DSI/LCD 断电、寄存器读 0。
必须等到屏幕真正刷新（按键唤醒/换帧）的那一小段时间。

用法: python -u tools/atci_catch_active.py --seconds 60
"""
import json
import os
import re
import sys
import time

import serial

ATCI_PORT = "COM5"
OUT = os.path.join("docs", "atci_官方活动态_DSI寄存器.json")

MIPITX = 0xA2090000
DSI = 0xA04A0000
LCD = 0xA0450000

TRIGGERS = [(DSI + 0x10, "DSI_COM_CON"), (DSI + 0x00, "DSI_START"), (LCD + 0x00, "LCD_START")]

SNAPSHOT = [
    (MIPITX + 0x00, "MIPITX_CON0"), (MIPITX + 0x08, "MIPITX_CON2"),
    (MIPITX + 0x84, "MIPI_LCDDS"), (MIPITX + 0x88, "MIPI_LCDDS1"),
    (DSI + 0x00, "DSI_START"), (DSI + 0x04, "DSI_STATUS"),
    (DSI + 0x10, "DSI_COM_CON"), (DSI + 0x14, "DSI_MODE_CON"),
    (DSI + 0x18, "DSI_TXRX_CON"), (DSI + 0x1C, "DSI_PSCON"),
    (DSI + 0x20, "DSI_VSA_NL"), (DSI + 0x2C, "DSI_VACT_NL"),
    (DSI + 0x50, "DSI_HSA_WC"), (DSI + 0x54, "DSI_HBP_WC"),
    (DSI + 0x5C, "DSI_BLLP_WC"), (DSI + 0x60, "DSI_CMDQ_CON"),
    (DSI + 0xA0, "DSI_TIME_CON0"),
    (DSI + 0x104, "DSI_PHY_LCCON"), (DSI + 0x108, "DSI_PHY_LD0CON"),
    (DSI + 0x148, "DSI_STATE_DBG0"),
    (LCD + 0x00, "LCD_START"), (LCD + 0x30, "LCD_TECON"),
]

RE_RESP = re.compile(r"\+EREG:0x([0-9a-fA-F]+),0x([0-9a-fA-F]+)")


def fast(s, cmd, timeout=0.30):
    s.reset_input_buffer()
    s.write((cmd + "\r").encode("ascii"))
    buf = b""
    t0 = time.time()
    while time.time() - t0 < timeout:
        d = s.read(4096)
        if d:
            buf += d
            if b"OK" in buf or b"ERROR" in buf:
                break
    return buf


def reopen():
    """设备重新枚举后重开串口。"""
    for _ in range(20):
        try:
            p = serial.Serial(ATCI_PORT, 115200, timeout=0.02)
            if b"OK" in fast(p, "AT"):
                return p
            p.close()
        except Exception:
            pass
        time.sleep(0.5)
    return None


def rd(s, addr):
    r = fast(s, "AT+EREG=0,0x%08X" % addr)
    m = RE_RESP.search(r.decode("utf-8", "replace"))
    return int(m.group(2), 16) if m else None


def main():
    seconds = 60
    for i, a in enumerate(sys.argv):
        if a == "--seconds" and i + 1 < len(sys.argv):
            seconds = int(sys.argv[i + 1])

    s = serial.Serial(ATCI_PORT, 115200, timeout=0.02)
    if b"OK" not in fast(s, "AT"):
        print("!! ATCI 无响应，需要冷启动")
        s.close()
        return 1

    print("=== 快速轮询（%d 秒，单次约 23ms）：DSI 一上电就抓快照 ===" % seconds)
    t0 = time.time()
    polls = 0
    hits = []
    seen_max = {}

    while time.time() - t0 < seconds:
        polls += 1
        try:
            v = rd(s, LCD + 0x00)          # LCD_START：实测能反映活动态
        except Exception as e:
            print("\n[%s] 串口异常(%s)，尝试重连..." % (time.strftime("%H:%M:%S"), type(e).__name__))
            try:
                s.close()
            except Exception:
                pass
            s = reopen()
            if s is None:
                print("!! 重连失败，退出")
                return 2
            continue

        if v:
            seen_max["LCD_START"] = v
            ts = time.strftime("%H:%M:%S")
            print("\n[%s] 抓到活动态！LCD_START=0x%08X（第 %d 轮）拍快照..." % (ts, v, polls))
            snap = {"time": ts, "poll": polls}
            for addr, name in SNAPSHOT:
                try:
                    vv = rd(s, addr)
                except Exception:
                    vv = None
                snap[name] = "0x%08X" % vv if vv is not None else None
                print("   %-18s = %s" % (name, snap[name]))
            hits.append(snap)
            if len(hits) >= 3:
                break

    s.close()

    print("\n=== 结束：轮询 %d 次，抓到活动态 %d 次 ===" % (polls, len(hits)))
    if seen_max:
        print("轮询中见到过的非零值: %s" % seen_max)
    if hits:
        os.makedirs(os.path.dirname(OUT), exist_ok=True)
        with open(OUT, "w", encoding="utf-8") as f:
            json.dump(hits, f, indent=2, ensure_ascii=False)
        print("已保存: %s" % OUT)
    else:
        print("仍然没抓到——说明窗口内显示模块始终断电。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
