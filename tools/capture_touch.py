#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""原厂固件触摸取证：同时监听 ATCI(URC) 与 syslog(CTP 日志)，落盘。

前提（本轮已在真机执行）：
    AT+EPENURC=1          打开触摸坐标 URC 上报
    AT+SYSLOG="atci_ctp",0,0   CTP 模块日志开到最详细
    AT+EMMC=1             EMMC 重新挂载

用法：
    python tools/capture_touch.py            # 默认监听 10 分钟
    python tools/capture_touch.py 1800      # 指定秒数

输出：docs/atci_触摸日志.txt（带时间戳与来源口标记）
"""
import os
import sys
import time
import threading

import serial
from serial.tools import list_ports

OUT = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                   'docs', 'atci_触摸日志.txt')
PORTS = ('COM5', 'COM6')          # COM5=ATCI URC, COM6=syslog/CLI
DURATION = int(sys.argv[1]) if len(sys.argv) > 1 else 600

stop = threading.Event()
lines = []
lock = threading.Lock()


def watch(port):
    """USB 断开时自动重连，直到 stop。"""
    while not stop.is_set():
        try:
            s = serial.Serial(port, 115200, timeout=0.2)
            s.reset_input_buffer()
            pending = b''
            while not stop.is_set():
                d = s.read(8192)
                if d:
                    pending += d
                    while b'\n' in pending:
                        raw, pending = pending.split(b'\n', 1)
                        txt = raw.decode('utf-8', 'ignore').strip()
                        if txt:
                            with lock:
                                lines.append('%.3f  %s  %s' %
                                             (time.time(), port, txt))
                else:
                    time.sleep(0.02)
            s.close()
        except Exception:
            time.sleep(0.4)
        finally:
            try:
                s.close()
            except Exception:
                pass


def main():
    print('监听 %s，持续 %d 秒。请在手表屏幕上滑动几下。' %
          (','.join(PORTS), DURATION), flush=True)
    ts = [threading.Thread(target=watch, args=(p,), daemon=True) for p in PORTS]
    for t in ts:
        t.start()
    t0 = time.time()
    while time.time() - t0 < DURATION and not stop.is_set():
        time.sleep(1)
    stop.set()
    time.sleep(0.6)
    with lock:
        body = list(lines)
    with open(OUT, 'w', encoding='utf-8', errors='ignore') as f:
        f.write('\n'.join(body) + '\n')
    key = [l for l in body if any(k in l for k in
           ('CTP', 'ctp', 'TP', 'touch', 'TOUCH', 'EINT', 'PEN', 'URC', 'X:', 'Y:'))]
    print('共 %d 行，其中触摸相关 %d 行 → %s' % (len(body), len(key), OUT), flush=True)
    for l in key[:60]:
        print('  ', l[:200], flush=True)


if __name__ == '__main__':
    main()
