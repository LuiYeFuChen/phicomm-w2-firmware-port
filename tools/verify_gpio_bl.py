#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""在官方固件下用 ATCI 逐脚验证背光控制引脚。

前提：ATCI 命令队列空闲（被 AT+ELCM 卡死过就必须冷启动）。

用法: python -u tools/verify_gpio_bl.py
"""
import sys
import time

sys.path.insert(0, "tools")
from atci_probe import open_port, exchange  # noqa: E402

ATCI_PORT = "COM5"

# 官方 GPIO 表实测：44=高、45/46/48=低、47=高。43 已确认为 LPTE(mode1)。
# 逐个试探，观察屏幕背光变化。
TEST_PINS = [47, 44, 45, 46, 48]


def send(s, cmd, wait=0.6):
    r = exchange(s, cmd, wait)
    return r.replace("\r", "").replace("\n", " | ").strip()


def main():
    s = open_port(ATCI_PORT, 115200)
    if s is None:
        print("!! %s 打不开（被占用？先停掉 monitor_state.py）" % ATCI_PORT)
        return 1

    print("=== 0) 探活 ===")
    alive = False
    for i in range(5):
        r = send(s, "AT", 0.6)
        print("  AT #%d -> %s" % (i + 1, r[:90]))
        if r.startswith("OK") or "OK" in r:
            alive = True
            break
        time.sleep(0.6)
    if not alive:
        print("!! ATCI 无响应（大概率还是被上一条命令卡着），需要冷启动后再试")
        s.close()
        return 1

    print("\n=== 1) 读当前 GPIO 表（记录 43-48 基线）===")
    r = exchange(s, "AT+EGPIO=GPIO_GET", 1.5)
    lines = [l for l in r.replace("\r", "").split("\n") if l.strip()]
    print("  原始行数: %d" % len(lines))
    for l in lines:
        p = l.split()
        if p and p[0].isdigit() and 40 <= int(p[0]) <= 48:
            print("   ", l)

    print("\n=== 2) 逐脚拉低 3 秒，观察背光 ===")
    print("   （每一步之间间隔 5 秒，请盯着屏幕，看哪一步背光有变化）")
    for idx, pin in enumerate(TEST_PINS, 1):
        time.sleep(2.0)
        print("\n  ===== 第 %d 步 / 共 %d 步：GPIO_%d =====" % (idx, len(TEST_PINS), pin))
        print("  >>> [%s] 拉低（保持 3s），现在看屏幕" % time.strftime("%H:%M:%S"))
        print("      -> %s" % send(s, "AT+EGPIO=GPIO_SET_OD:%d:0" % pin, 0.5)[:100])
        time.sleep(3.0)
        print("  >>> [%s] 恢复高" % time.strftime("%H:%M:%S"))
        print("      -> %s" % send(s, "AT+EGPIO=GPIO_SET_OD:%d:1" % pin, 0.5)[:100])
        time.sleep(5.0)

    print("\n=== 3) 复读 GPIO 表确认已恢复 ===")
    r = exchange(s, "AT+EGPIO=GPIO_GET", 1.5)
    for l in r.replace("\r", "").split("\n"):
        p = l.split()
        if p and p[0].isdigit() and 40 <= int(p[0]) <= 48:
            print("   ", l)

    s.close()
    print("\n完成。请告诉我：哪一步的时候背光亮了 / 灭了 / 没变化。")
    return 0


if __name__ == "__main__":
    sys.exit(main())
