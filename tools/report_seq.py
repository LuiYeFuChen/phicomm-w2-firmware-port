#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
按物理时序取一次自检报告：先让设备真正开机跑一遍，再回下载模式读。

为什么不能直接用 brom_read_report.py：
  设备关机后仍然是同一个 COM 号，而那个脚本靠"发现新串口"来定位设备，
  同一个号反复插拔它会永远等不到。这里显式按状态机走，最后用 --port 直连。

时序：
  ① 设备离开下载模式（0x0003 消失）—— 你拔线
  ② 保持 20 秒不插回下载模式 —— 固件开机、推一帧、写报告
  ③ 重新出现 0x0003 —— 你关机后插线
  ④ 读报告

用法：python tools/report_seq.py [总超时秒数]
"""
import os
import subprocess
import sys
import time

from serial.tools import list_ports

BROM = (0x0E8D, 0x0003)
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
BOOT_WAIT = 20.0


def brom_port():
    for p in list_ports.comports():
        if (p.vid or 0, p.pid or 0) == BROM:
            return p.device
    return None


def wait_until(pred, timeout, label, tick=10):
    t0 = time.time()
    last = 0.0
    while time.time() - t0 < timeout:
        v = pred()
        if v:
            print("  [%5.1fs] %s" % (time.time() - t0, label), flush=True)
            return v
        if time.time() - last > tick:
            print("  ... 等待：%s（剩 %ds）" % (label, int(timeout - (time.time() - t0))),
                  flush=True)
            last = time.time()
        time.sleep(0.2)
    return None


def main():
    total = float(sys.argv[1]) if len(sys.argv) > 1 else 480.0
    t0 = time.time()

    def left():
        return max(10.0, total - (time.time() - t0))

    print("=== 阶段① 等设备离开下载模式（请拔线）===", flush=True)
    if brom_port():
        if not wait_until(lambda: brom_port() is None, left(), "设备已离开下载模式"):
            print("超时：设备一直停在下载模式。", flush=True)
            return 3
    else:
        print("  当前不在下载模式，跳过", flush=True)

    print("=== 阶段② 设备开机跑固件（请保持插着约 %.0f 秒）===" % BOOT_WAIT, flush=True)
    for i in range(int(BOOT_WAIT), 0, -1):
        print("  ... 固件运行中，还有 %2ds（请勿拔线）" % i, flush=True)
        time.sleep(1.0)
    print("  ✓ 固件已运行，报告应已写入 flash", flush=True)

    print("=== 阶段③ 等重新进入下载模式（请拔线 → 关机 → 插线）===", flush=True)
    if brom_port():
        wait_until(lambda: brom_port() is None, min(left(), 60), "BROM 端口已释放")
    dev = wait_until(brom_port, left(), "检测到下载模式 0E8D:0003")
    if not dev:
        print("超时：没等到下载模式。", flush=True)
        return 4

    time.sleep(0.5)
    print("=== 阶段④ 读报告（%s）===" % dev, flush=True)
    return subprocess.run([sys.executable, "-u",
                           os.path.join(HERE, "brom_read_report.py"), "60",
                           "--port", dev], cwd=ROOT).returncode


if __name__ == "__main__":
    sys.exit(main())
