# -*- coding: utf-8 -*-
"""常驻守望 v2：小镜像优先（1.1MB 自定义固件 ~40s 能刷完）。

设备复位循环中 USB 只存活 ~30s，4MB 官方镜像刷不完；1.1MB 能抢进。
1438d95 刷入后设备稳定启动（已验证），再从应用态刷官方。
"""
import os
import subprocess
import sys
import time

from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'
STATUS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '_watch_status.txt')
TOTAL = 1700
CODA_TIMEOUT = 90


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
        f.write('WATCH2 START %s\n' % time.strftime('%H:%M:%S'))
    log('WATCH2 START (small image first)')
    t0 = time.time()
    n = 0
    while time.time() - t0 < TOTAL:
        ps = ports()
        if ps:
            port = ps[0]
            n += 1
            log('PORT %s at %ds flash#%d (small 1438d95)' % (port, int(time.time() - t0), n))
            lg = os.path.join(WIN, 'fos_%d.log' % n)
            try:
                f = open(lg, 'wb')
            except Exception as e:
                log('logfail %s' % e)
                time.sleep(1)
                continue
            p = subprocess.Popen(
                [os.path.join(WIN, 'coda.exe'), '--cfg', 'w2_flash.cfg',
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
            log('coda done=%s' % ok)
            if ok:
                log('STATUS OK small firmware flashed - now check app state')
                return 0
            time.sleep(1.5)
        time.sleep(0.15)
    log('STATUS TIMEOUT')
    return 1


if __name__ == '__main__':
    sys.exit(main())
