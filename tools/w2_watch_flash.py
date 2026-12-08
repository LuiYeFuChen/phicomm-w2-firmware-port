# -*- coding: utf-8 -*-
"""常驻守望：任何 0E8D:0003 串口出现 -> 立即刷官方固件恢复。

用独立进程跑，不受对话 turn 中断影响。
状态写入 tools/_watch_status.txt（STATUS/SIZE 行）。
"""
import os
import subprocess
import sys
import time

from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'
STATUS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '_watch_status.txt')
TOTAL = 1800          # 总守望时长（秒）
CODA_TIMEOUT = 200    # 单次刷写超时


def log(msg):
    print(msg, flush=True)
    try:
        with open(STATUS, 'a', encoding='utf-8') as f:
            f.write(msg + '\n')
    except Exception:
        pass


def ports():
    return [p.device for p in list_ports.comports()
            if (p.vid or 0) == 0x0E8D and (p.pid or 0) == 0x0003]


def main():
    with open(STATUS, 'w', encoding='utf-8') as f:
        f.write('WATCH START %s\n' % time.strftime('%H:%M:%S'))
    log('WATCH START')
    t0 = time.time()
    n = 0
    seen = {}
    while time.time() - t0 < TOTAL:
        ps = ports()
        if ps:
            port = ps[0]
            if seen.get(port, 0) < 5:
                seen[port] = seen.get(port, 0) + 1
                n += 1
                log('PORT %s at %ds flash#%d' % (port, int(time.time() - t0), seen[port]))
                lg = os.path.join(WIN, 'fow_%d.log' % n)
                try:
                    f = open(lg, 'wb')
                except Exception as e:
                    log('logfail %s' % e)
                    time.sleep(1)
                    continue
                p = subprocess.Popen(
                    [os.path.join(WIN, 'coda.exe'), '--cfg', 'w2_orig.cfg',
                     '--UART', port, '-d', '--reset'],
                    cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
                try:
                    p.wait(timeout=CODA_TIMEOUT)
                except subprocess.TimeoutExpired:
                    p.kill()
                    p.wait()
                f.close()
                try:
                    data = open(lg, 'rb').read().decode('utf-8', 'ignore')
                except Exception:
                    data = ''
                ok = 'Done' in data
                log('coda done=%s port=%s' % (ok, port))
                if ok:
                    log('STATUS OK OFFICIAL RESTORED')
                    return 0
                time.sleep(2)
        time.sleep(0.2)
    log('STATUS TIMEOUT no flash in %ds' % TOTAL)
    return 1


if __name__ == '__main__':
    sys.exit(main())
