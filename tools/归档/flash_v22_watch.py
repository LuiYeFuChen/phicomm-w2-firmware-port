# ⚠️ 已归档（过时）：v22 迭代期旧脚本，含本机绝对路径。现行刷机用 tools/w2_reflash.py。

import time, subprocess, os, sys
from serial.tools import list_ports
WIN = r'C:/Users/Clevo/WorkBuddy/2026-11-02-14-00-13/_tools/IoT_Flash_Tool/win'

def dl():
    return [p.device for p in list_ports.comports()
            if (p.vid or 0) == 0x0E8D and (p.pid or 0) == 0x0003]

print('v22 flash watcher started (cfg=w2_flash.cfg)', flush=True)
print('等待下载模式端口 0E8D:0003 出现（请关机后插线）...', flush=True)

success = False
for rnd in range(1, 4):
    # 等下载模式端口出现，最多等 300 秒
    t0 = time.time()
    while not dl() and time.time() - t0 < 300:
        time.sleep(0.1)
    if not dl():
        print('[%s] 第 %d 轮：300s 内未见下载模式端口，退出' % (time.ctime(), rnd), flush=True)
        break
    dev = dl()[0]
    print('[%s] 下载模式端口 %s 出现 -> 立刻启动 coda' % (time.ctime(), dev), flush=True)

    log = os.path.join(WIN, 'flash_v22_%d.log' % rnd)
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'),
                              '--cfg', 'w2_flash.cfg', '-a', '-d', '--reset'],
                             cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=420)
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
    # 失败：设备可能跳到应用模式，等它断开再等下一轮（需用户重新插线）
    print('本轮失败，等待端口清空后进入下一轮（若设备停在应用模式需重新插线）', flush=True)
    time.sleep(2)

print('WATCHER_END success=%s' % success, flush=True)
