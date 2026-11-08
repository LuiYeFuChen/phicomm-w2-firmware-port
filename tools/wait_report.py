#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
按「物理时序」等自检报告，而不是端口一出现就去读。

之前踩的坑：刷完机设备还停在 BROM 下载模式，读取器立刻握手成功，
读回来的是**上一次运行**留下的旧报告（build id 一模一样，白高兴一场）。

正确时序一定是：
    ① 设备离开下载模式（0x0003 消失）
    ② 设备正常开机跑固件（出现 0x0023 复合设备 = 我们的 USB 栈起来了）
    ③ 用户关机再插线，重新回到下载模式（0x0003 再次出现）
    ④ 这时读 flash 才是这一次运行写下的报告

本工具按这个状态机等，阶段 ② 超时也继续（有些板子开机不枚举 USB），
但会明确告诉你"没看到固件启动"，避免再把旧报告当新报告。

用法：
    python tools/wait_report.py [总超时秒数]
"""
import os
import subprocess
import sys
import time

from serial.tools import list_ports

BROM = (0x0E8D, 0x0003)
APP = (0x0E8D, 0x0023)
HERE = os.path.dirname(os.path.abspath(__file__))


def mtk_ports():
    out = []
    for p in list_ports.comports():
        vid, pid = (p.vid or 0), (p.pid or 0)
        if vid == 0x0E8D:
            out.append((p.device, vid, pid))
    return out


def has(kind):
    for _dev, vid, pid in mtk_ports():
        if (vid, pid) == kind:
            return True
    return False


def wait_until(pred, timeout, label, tick=15):
    t0 = time.time()
    last = 0.0
    while time.time() - t0 < timeout:
        if pred():
            print("  [%5.1fs] %s" % (time.time() - t0, label), flush=True)
            return True
        if time.time() - last > tick:
            print("  ... 等待：%s（剩 %ds）" % (label, int(timeout - (time.time() - t0))),
                  flush=True)
            last = time.time()
        time.sleep(0.2)
    return False


def main():
    total = float(sys.argv[1]) if len(sys.argv) > 1 else 420.0
    t0 = time.time()

    def left():
        return max(5.0, total - (time.time() - t0))

    print("=== 阶段① 等设备离开下载模式 ===", flush=True)
    if has(BROM):
        if not wait_until(lambda: not has(BROM), left(), "设备已离开 BROM"):
            print("超时：设备一直停在下载模式，没机会跑固件。", flush=True)
            return 3
    else:
        print("  当前就不在下载模式，直接进下一阶段", flush=True)

    print("=== 阶段② 等固件正常开机（USB 复合设备 0E8D:0023）===", flush=True)
    if not wait_until(lambda: has(APP), min(left(), 120), "固件已启动（USB 枚举成功）"):
        print("  警告：没看到 0E8D:0023。可能固件没跑到 USB 初始化，或开机没插线。",
              flush=True)
        print("  仍然继续等下载模式，但报告可能是旧的。", flush=True)

    print("=== 阶段③ 等重新进入下载模式 ===", flush=True)
    if has(BROM):
        # 极少数情况：固件自己复位回了 BROM，等它消失再出现才算数
        wait_until(lambda: not has(BROM), min(left(), 60), "BROM 端口已释放")
    if not wait_until(lambda: has(BROM), left(), "检测到下载模式 0E8D:0003"):
        print("超时：没等到下载模式。", flush=True)
        return 4

    time.sleep(0.5)
    print("=== 阶段④ 读报告 ===", flush=True)
    r = subprocess.run([sys.executable, "-u", os.path.join(HERE, "brom_read_report.py"),
                        "60"], cwd=os.path.dirname(HERE))
    return r.returncode


if __name__ == "__main__":
    sys.exit(main())
