#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""重启设备并抓取 boot 日志（不发送任何命令，只读）。"""
import serial, time, sys

PORT = sys.argv[1] if len(sys.argv) > 1 else 'COM7'
# 1) 发 RESET 触发软复位
try:
    s = serial.Serial(PORT, 115200, timeout=1.0); time.sleep(0.3)
    s.write(b'RESET\r\n'); s.close()
    print('sent RESET, waiting for re-enum...')
except Exception as e:
    print('reset send err', e)
time.sleep(4.0)
# 2) 重开端口，抓 boot 流
s = serial.Serial(PORT, 115200, timeout=1.0); time.sleep(0.5)
buf = bytearray(); t0 = time.time()
while time.time() - t0 < 10.0:
    try:
        d = s.read(128)
    except Exception as e:
        print('READ ERR', e); break
    if d:
        buf += d
print('captured bytes:', len(buf))
print('HEX:', buf.hex(' '))
print('TXT:', buf.decode('utf-8', 'replace'))
s.close()
