# -*- coding: utf-8 -*-
"""刷机后立刻接管串口、抓开机日志（I2C 普查等 boot 期打印）。

用法：python tools/w2_bootlog_grab.py [PORT] [秒数]
原理：w2_reflash 刷完时固件开始跑主循环；开机普查的打印积累在 CDC 累加
缓冲里、随第一批 flush 推出。reflash 的 wait_cdc 找到 REPORT 就关串口，
后面的普查内容就丢了——这里在刷完后立即重开串口多读几秒把它们抓全。
"""
import sys
import time
import subprocess

sys.path.insert(0, r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\W2-firmware-port\tools')
import serial  # noqa: E402

PORT = sys.argv[1] if len(sys.argv) > 1 else 'COM7'
DUR = float(sys.argv[2]) if len(sys.argv) > 2 else 10.0

print('[grab] 先刷机（保证跑的是新固件）...', flush=True)
rc = subprocess.call(['python',
                      r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\W2-firmware-port\tools\w2_reflash.py'])
print('[grab] reflash rc =', rc, flush=True)

s = None
deadline = time.time() + 30
while time.time() < deadline:
    try:
        s = serial.Serial(PORT, 115200, timeout=1)
        break
    except Exception:
        time.sleep(1)
if s is None:
    print('[grab] 端口打不开')
    sys.exit(1)
try:
    s.setDTR(False)
    s.setRTS(False)
except Exception:
    pass

buf = bytearray()
t0 = time.time()
while time.time() - t0 < DUR:
    d = s.read(512)
    if d:
        buf += d
s.close()
print('[grab] 抓到 %d 字节:' % len(buf))
print(buf.decode('utf-8', 'replace'))
