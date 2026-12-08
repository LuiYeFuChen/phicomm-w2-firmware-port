#!/usr/bin/env python3
# ⚠️ 已归档（过时）：v22 迭代期旧脚本，含本机绝对路径。现行刷机用 tools/w2_reflash.py。

# -*- coding: utf-8 -*-
"""v22 刷写守护 v3 —— 用 --UART 指定端口模式（对齐 brom_dump.py 的串口握手）。

brom_dump.py 用 115200 + A0 0A 50 05 握手成功；coda 的 -a(USB 自动检测)握手失败。
本脚本改为：检测到 0x0003 出现 -> 立即用 coda --UART <port> 指定端口刷写，
让 coda 走 UART 串口协议（与 brom_dump.py 一致）。
"""
import time, subprocess, os
from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'

def dl():
    return [p.device for p in list_ports.comports()
            if (p.vid or 0) == 0x0E8D and (p.pid or 0) == 0x0003]

print('watcher v3 started (--UART 模式)', flush=True)
print('等待下载模式端口 0E8D:0003 出现...', flush=True)

success = False
for rnd in range(1, 5):
    t0 = time.time()
    while not dl() and time.time() - t0 < 300:
        time.sleep(0.05)
    if not dl():
        print('[%s] 300s 未见下载模式端口，退出' % time.ctime(), flush=True)
        break
    dev = dl()[0]
    print('[%s] 检测到 %s -> coda --UART %s' % (time.ctime(), dev, dev), flush=True)

    log = os.path.join(WIN, 'flash_u_%d.log' % rnd)
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'),
                              '--cfg', 'w2_flash.cfg', '--UART', dev,
                              '-d', '--reset'],
                             cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=180)
        except subprocess.TimeoutExpired:
            p.kill(); p.wait()
    data = open(log, 'rb').read().decode('utf-8', 'ignore')
    ok = 'Done' in data
    prog = [l for l in data.replace('\r', '\n').split('\n') if 'PROGRESS' in l]
    print('[%s] 第 %d 轮 Done=%s  %s' % (time.ctime(), rnd, ok,
          prog[-1].strip() if prog else '(无 PROGRESS)'), flush=True)
    if ok:
        print('SUCCESS v22 已刷入', flush=True)
        success = True
        break
    time.sleep(2)

print('WATCHER_END success=%s' % success, flush=True)
