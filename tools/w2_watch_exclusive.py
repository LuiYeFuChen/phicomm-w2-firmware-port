# -*- coding: utf-8 -*-
"""独占式守望：发现 0E8D:0003 端口 -> coda 独占刷官方固件。

要点（吸取 11-13 上午教训）：
1. 发现端口后不再轮询端口，避免和 coda 抢 COM 句柄；
2. 每次刷写前检查并清理残留 coda 进程；
3. 单次 coda 超时 240s（4MB），失败后等端口重新出现再试。
"""
import os
import subprocess
import sys
import time

from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'
STATUS = os.path.join(os.path.dirname(os.path.abspath(__file__)), '_watch_status.txt')
TOTAL = 1500
CODA_TIMEOUT = 240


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


def kill_coda():
    subprocess.call(['taskkill', '/IM', 'coda.exe', '/F'],
                    stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)


def main():
    with open(STATUS, 'w', encoding='utf-8') as f:
        f.write('WATCH3 START %s\n' % time.strftime('%H:%M:%S'))
    log('WATCH3 START (exclusive official flash)')
    t0 = time.time()
    n = 0
    while time.time() - t0 < TOTAL:
        ps = ports()
        if not ps:
            time.sleep(0.3)
            continue
        port = ps[0]
        n += 1
        log('PORT %s found at %ds, flash#%d' % (port, int(time.time() - t0), n))
        kill_coda()          # 清残留，保证端口可开
        time.sleep(0.5)
        lg = os.path.join(WIN, 'fw3_%d.log' % n)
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
        log('coda done=%s (%d bytes log)' % (ok, len(data)))
        if ok:
            log('STATUS OK OFFICIAL RESTORED')
            return 0
        # 失败：等端口重新出现
        while ports() and time.time() - t0 < TOTAL:
            time.sleep(1)
        time.sleep(1)
    log('STATUS TIMEOUT')
    return 1


if __name__ == '__main__':
    sys.exit(main())
