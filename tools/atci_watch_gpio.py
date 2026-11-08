#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""在原厂固件运行时，用 ATCI 实时监视 49 个 GPIO 的输入电平，找出按键接在哪个脚。

为什么走这条路：屏幕上看电平表要一直盯着，而且分辨率和刷新都受限；
ATCI 是原厂的 AT 命令通道，`AT+EGPIO=GPIO_GET` 一次就能拿到全部引脚状态，
最后一列就是**实时输入电平**，按键变化直接以文本形式打出来。

前提：手表跑的是**原厂固件**（ATCI 是原厂实现的，我们的固件没有）。
      所以流程是：刷回原厂 → 跑本脚本 → 按键 → 记下引脚 → 再刷回自研固件。

输出格式（原厂固件）：
    PIN: [mode] [dir] [pull] [output] [input]
    0        1     0    11*      0        0
    11       1     0    001      0        1
                                      ↑ 就是这一列

用法：
    python tools/atci_watch_gpio.py                  # 监视 60 秒
    python tools/atci_watch_gpio.py --seconds 120    # 监视更久
    python tools/atci_watch_gpio.py --dump           # 只打印一次全表
    python tools/atci_watch_gpio.py --port COM5
"""
import argparse
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from atci_probe import open_port, exchange, find_ports  # noqa: E402

# 一行：引脚号 模式 方向 上下拉 输出电平 输入电平
RE_ROW = re.compile(r"^\s*(\d{1,2})\s+(\d+)\s+([01])\s+([01x*]{3,4})\s+([01x])\s+([01x])\s*$",
                    re.M)
RE_ANY = re.compile(r"^\s*(\d{1,2})\s+(\d+)\s+([01])\s+(\S+)\s+(\S+)\s+(\S+)\s*$", re.M)


def query(s, wait=0.35):
    """发一次 AT+EGPIO=GPIO_GET，返回 {pin: (mode, dir, pull, out, in)}"""
    r = exchange(s, "AT+EGPIO=GPIO_GET", wait)
    out = {}
    for m in RE_ANY.finditer(r):
        pin = int(m.group(1))
        if 0 <= pin <= 48:
            out[pin] = (m.group(2), m.group(3), m.group(4),
                        m.group(5), m.group(6))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=int, default=60)
    ap.add_argument("--dump", action="store_true")
    a = ap.parse_args()

    ports = [a.port] if a.port else find_ports()
    if not ports:
        print("没找到 0E8D:0023 端口 —— 说明手表跑的不是原厂固件（或没插）")
        return 1

    s = None
    used = None
    for p in ports:
        cand = open_port(p, a.baud)
        if cand is None:
            continue
        if "OK" in exchange(cand, "AT", 0.3):
            s, used = cand, p
            break
    if s is None:
        print("端口打不开，或 AT 无响应")
        return 1

    print("已连接 %s" % used)
    base = query(s)
    if not base:
        print("AT+EGPIO 没回数据，原厂固件可能没跑到 ATCI 就绪")
        return 1

    if a.dump:
        print("\n引脚  模式 方向 上下拉  输出 输入")
        for pin in sorted(base):
            m, d, pu, o, i = base[pin]
            print("%4d  %4s %4s %6s %4s %4s" % (pin, m, d, pu, o, i))
        return 0

    print("基线已采（49 脚）。现在按键，我盯着变化…… 监视 %d 秒" % a.seconds)
    last = dict(base)
    hits = {}
    t0 = time.time()
    polls = 0
    try:
        while time.time() - t0 < a.seconds:
            cur = query(s)
            polls += 1
            if not cur:
                continue
            for pin, v in cur.items():
                old = last.get(pin)
                if old is None:
                    continue
                if v[4] != old[4]:            # 第 5 项是输入电平
                    hits[pin] = hits.get(pin, 0) + 1
                    print("  %6.2fs  P%-2d  电平 %s -> %s   (mode=%s dir=%s pull=%s)"
                          % (time.time() - t0, pin, old[4], v[4], v[0], v[1], v[2]),
                          flush=True)
                last[pin] = v
            time.sleep(0.03)
    except KeyboardInterrupt:
        print("\n手动中断")

    print("\n共轮询 %d 次" % polls)
    if hits:
        top = sorted(hits.items(), key=lambda kv: -kv[1])
        print("有变化的引脚（按次数排序）：")
        for pin, n in top:
            print("   P%-2d  变化 %d 次" % (pin, n))
        print("\n变化次数最多、且只在你按键时出现的那一个，就是电源键。")
    else:
        print("没有任何引脚电平变化 —— 按键不进 GPIO，"
              "需要转去查 PMU PWRKEY 或键盘矩阵(hal_keypad)。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
