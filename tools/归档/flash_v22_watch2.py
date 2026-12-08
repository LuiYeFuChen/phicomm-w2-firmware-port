#!/usr/bin/env python3
# ⚠️ 已归档（过时）：v22 迭代期旧脚本，含本机绝对路径。现行刷机用 tools/w2_reflash.py。

# -*- coding: utf-8 -*-
"""v22 刷写守护 v2 —— 严格复刻上次刷原厂成功的时序。

上次成功（restore_watch.log）的关键：检测到端口【消失】后立刻启动 coda，
coda 内部搜索端口时正好赶上设备重新上电（用户插线）进入下载模式，握手成功。
而 v1 脚本是「端口【出现】后才启动 coda」，coda 加载的几秒延迟错过了
BROM 握手窗口，报 S_BROM_CMD_STARTCMD_TIMEOUT。

因此本脚本：等端口消失 -> 立刻 coda（coda 搜索等待端口重新出现）。
"""
import time, subprocess, os
from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'

def mt():
    return [p.device for p in list_ports.comports() if (p.vid or 0) == 0x0E8D]

print('watcher v2 started (cfg=w2_flash.cfg)', flush=True)
print('等待端口消失（请关机，关机后立刻重新插线，中间不要停顿）...', flush=True)

success = False
for rnd in range(1, 5):
    # 等端口消失（用户关机/拔线）
    t0 = time.time()
    while mt() and time.time() - t0 < 300:
        time.sleep(0.1)
    print('[%s] 端口消失 -> coda 第 %d 轮（coda 正在搜索端口，请立即插线）' % (time.ctime(), rnd), flush=True)

    log = os.path.join(WIN, 'flash_v22_%d.log' % rnd)
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'),
                              '--cfg', 'w2_flash.cfg', '-a', '-d', '--reset'],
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
