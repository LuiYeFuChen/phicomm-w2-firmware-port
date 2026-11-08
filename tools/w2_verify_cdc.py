#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""CDC 命令通道验证：逐条发命令并读回响应。
注意：连 CDC 串口时务必关闭 DTR/RTS，否则固件的 DTR 脉冲软复位逻辑会把
“打开串口→关闭串口”当成一次复位脉冲，导致设备重启、会话损坏。"""
import serial, time, sys

PORT = sys.argv[1] if len(sys.argv) > 1 else 'COM7'
BAUD = 115200

def send(cmd, settle=0.4):
    s = serial.Serial(PORT, BAUD, timeout=1.5)
    try:
        s.setDTR(False); s.setRTS(False)
    except Exception:
        pass
    time.sleep(settle)
    s.reset_input_buffer()
    s.write((cmd + '\r').encode())
    time.sleep(0.6)
    r = s.read(256)
    s.close()
    return r

def main():
    time.sleep(1.5)  # 等 boot 日志刷完
    cmds = ['REPORT', 'BATT?', 'TIME?', 'STAT?', 'LOG', 'TIME=2026-11-09 05:30:00', 'TIME?']
    for c in cmds:
        r = send(c)
        print('=== %s ===' % c)
        print(r.decode('utf-8', 'replace').strip())
        print()

if __name__ == '__main__':
    main()
