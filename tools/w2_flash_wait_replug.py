#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""一次性刷机助手：等用户拔插，精准抓住 BROM 窗口。

MT2523 上电瞬间会先进 BootROM 下载模式 7~15 秒（等握手，无握手自动跳正常启动）。
本脚本逻辑：
  1. 等 0E8D:0003 先消失（用户拔线）
  2. 等它重新出现（用户插线 -> 此刻正是 BROM 窗口起点）
  3. 立刻用 coda --UART <port> -d --reset 刷机（25s 超时）
  4. 成功 -> 退出；失败 -> 回到第 1 步，等下一次拔插
这样 coda 只会在"刚插上"的 BROM 窗口里触发，绝不会对常驻的 CDC 应用口误刷。
"""
import time, subprocess, os, sys
from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'

def dl():
    return [p.device for p in list_ports.comports()
            if (p.vid or 0) == 0x0E8D and (p.pid or 0) == 0x0003]

def wait_disappear(timeout=120):
    t0 = time.time()
    while dl() and time.time() - t0 < timeout:
        time.sleep(0.1)
    return not dl()

def wait_appear(timeout=120):
    t0 = time.time()
    while time.time() - t0 < timeout:
        ps = dl()
        if ps:
            return ps[0]
        time.sleep(0.05)
    return None

def coda_flash(port, timeout=240):
    log = os.path.join(WIN, 'flash_replug.log')
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'),
                              '--cfg', 'w2_flash.cfg', '--UART', port,
                              '-d', '--reset'],
                             cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill(); p.wait()
    data = open(log, 'rb').read().decode('utf-8', 'ignore')
    return 'Done' in data, [l.strip() for l in data.replace('\r','\n').split('\n') if 'PROGRESS' in l]

def main():
    print('[replug] 等待拔线（0E8D:0003 消失）...', flush=True)
    if not wait_disappear():
        print('[replug] 超时：未检测到拔线。请先拔掉 USB。', flush=True)
        return 1
    print('[replug] 已拔线。现在请插上 USB（会先进 BROM 窗口）...', flush=True)
    port = wait_appear()
    if not port:
        print('[replug] 超时：未检测到插线。', flush=True)
        return 1
    print('[%s] 检测到 %s -> coda 刷机（BROM 窗口）' % (time.ctime(), port), flush=True)
    ok, prog = coda_flash(port)
    if ok:
        print('[replug] SUCCESS 固件已刷入 -> 设备将重启到应用态', flush=True)
        return 0
    else:
        print('[replug] 本次未成功: %s' % (prog[-1] if prog else '(无 PROGRESS)'), flush=True)
        return 2

if __name__ == '__main__':
    # 循环最多 6 次拔插尝试
    for i in range(6):
        rc = main()
        if rc == 0:
            break
        if rc == 1:
            break
        print('[replug] 第 %d 次尝试失败，等待下一次拔插...' % (i+1), flush=True)
        time.sleep(1)
    print('[replug] WATCHER_END rc=%s' % rc, flush=True)
