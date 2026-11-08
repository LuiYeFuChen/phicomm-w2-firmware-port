#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
一趟走完：刷写 → 等它开机跑固件 → 等重新进下载模式 → 读自检报告。

为什么要有这个脚本：以前每做一步就要人肉协调一次，结果出现过两次
"设备还停在下载模式、读取器抢先握手、读回上一次的旧报告"（build id 一样）。
把整条时序写成一个状态机，就不会再自己想当然。

用户只需要按提示做三个动作：
    ① 关机 + 插线            → 脚本刷写
    ② 拔线 + 再插线，等 15 秒  → 固件开机、写报告
    ③ 拔线 + 关机 + 再插线     → 脚本读报告

用法：
    python tools/flash_and_read.py [总超时秒数]
"""
import os
import subprocess
import sys
import time

from serial.tools import list_ports

BROM = (0x0E8D, 0x0003)
APP = (0x0E8D, 0x0023)
HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'


def mtk(kind):
    for p in list_ports.comports():
        if (p.vid or 0, p.pid or 0) == kind:
            return p.device
    return None


def wait_for(pred, timeout, label, tick=15):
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
    total = float(sys.argv[1]) if len(sys.argv) > 1 else 600.0
    t0 = time.time()

    def left(lo=10.0):
        return max(lo, total - (time.time() - t0))

    print("=== 阶段① 等下载模式，准备刷写 ===", flush=True)
    dev = wait_for(lambda: mtk(BROM), left(), "检测到 0E8D:0003")
    if not dev:
        print("超时：没等到下载模式。请关机后插线。", flush=True)
        return 2

    print("  -> coda 刷写中（%s）..." % dev, flush=True)
    log = os.path.join(WIN, 'flash_chain.log')
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'), '--cfg', 'w2_flash.cfg',
                              '--UART', dev, '-d', '--reset'],
                             cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=240)
        except subprocess.TimeoutExpired:
            p.kill(); p.wait()
    txt = open(log, 'rb').read().decode('utf-8', 'ignore')
    if 'Done' not in txt:
        print("刷写失败，日志尾巴：", flush=True)
        print("\n".join(txt.replace('\r', '\n').split('\n')[-12:]), flush=True)
        return 3
    prog = [l for l in txt.replace('\r', '\n').split('\n') if 'PROGRESS' in l]
    print("  刷写完成：%s" % (prog[-1].strip() if prog else 'Done'), flush=True)

    print("=== 阶段② 等设备离开下载模式（请拔线）===", flush=True)
    wait_for(lambda: mtk(BROM) is None, left(), "设备已断开/离开下载模式")

    print("=== 阶段③ 等固件开机（请插线，保持 15 秒）===", flush=True)
    if wait_for(lambda: mtk(APP), min(left(), 150), "固件启动，USB 枚举成功 0E8D:0023"):
        print("  ✓ 设备确实在跑我们编译的固件（USB 栈起来了）", flush=True)
    else:
        print("  ! 没看到 0E8D:0023：固件可能没跑到 USB，或没插线。继续。", flush=True)

    print("=== 阶段④ 等重新进入下载模式（请拔线→关机→插线）===", flush=True)
    if mtk(BROM):
        wait_for(lambda: mtk(BROM) is None, min(left(), 90), "BROM 端口已释放")
    if not wait_for(lambda: mtk(BROM), left(), "检测到 0E8D:0003"):
        print("超时：没等到下载模式。", flush=True)
        return 4

    time.sleep(0.5)
    print("=== 阶段⑤ 读自检报告 ===", flush=True)
    return subprocess.run([sys.executable, "-u", os.path.join(HERE, "brom_read_report.py"),
                           "60"], cwd=ROOT).returncode


if __name__ == "__main__":
    sys.exit(main())
