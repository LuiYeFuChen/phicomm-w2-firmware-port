#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""抓原厂固件的开机日志（软复位前后），动态跟踪所有 0x0E8D:0x0023 端口。

为什么需要它：触摸 BSP 常量（BSP_CTP_EINT_PIN / BSP_CTP_EINT / BSP_CTP_RST_PIN）
只在开机初始化时由 `log_hal_info` 打印一次，运行期间查不到。
先打开持久化 syslog，再 `AT+EWDT=1` 触发 watchdog 软复位，即可在启动日志里读到。

用法：
    python tools/capture_boot_log.py            # 默认抓 45 秒
    python tools/capture_boot_log.py 60 --no-reset   # 只抓当前自发日志，不复位
"""
import argparse
import os
import sys
import threading
import time

import serial
from serial.tools import list_ports

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from atci_probe import open_port, exchange  # noqa: E402

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, 'docs', 'atci_原厂开机日志.txt')
VID, PID = 0x0E8D, 0x0023

stop = threading.Event()
lock = threading.Lock()
lines = []
watched = {}


def atci_port():
    """返回当前响应 AT 的那个端口名。"""
    for p in list_ports.comports():
        if ((p.vid or 0), (p.pid or 0)) != (VID, PID):
            continue
        s = open_port(p.device, 115200)
        if s is None:
            continue
        r = exchange(s, 'AT', 0.25)
        s.close()
        if 'OK' in r:
            return p.device
    return None


def watcher(port):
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
                                lines.append('%.3f  %s  %s' % (time.time(), port, txt))
                else:
                    time.sleep(0.02)
            s.close()
        except Exception:
            time.sleep(0.3)
        finally:
            try:
                s.close()
            except Exception:
                pass


def port_scanner():
    """USB 重枚举后，自动给新出现的端口起监听线程。"""
    while not stop.is_set():
        for p in list_ports.comports():
            if ((p.vid or 0), (p.pid or 0)) != (VID, PID):
                continue
            if p.device in watched:
                continue
            t = threading.Thread(target=watcher, args=(p.device,), daemon=True)
            watched[p.device] = t
            t.start()
        time.sleep(0.3)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('seconds', nargs='?', type=int, default=45)
    ap.add_argument('--no-reset', action='store_true')
    a = ap.parse_args()

    if not a.no_reset:
        dev = atci_port()
        if not dev:
            print('找不到 ATCI 端口，退出')
            return 2
        print('ATCI 端口：%s，打开开机日志开关...' % dev, flush=True)
        s = open_port(dev, 115200)
        for c in ('AT+OPENSYSLOG=1', 'AT+SYSLOG="atci_ctp",0,0',
                  'AT+SYSLOG="hal",0,0', 'AT+SYSLOG="common",0,0'):
            print('  %-32s -> %s' % (c, exchange(s, c, 0.3).strip().split('\r\n')[0][:80]),
                  flush=True)
            time.sleep(0.15)
        print('触发软复位 AT+EWDT=1 ...', flush=True)
        s.write(b'AT+EWDT=1\r\n')
        time.sleep(0.2)
        try:
            s.close()
        except Exception:
            pass
    else:
        print('只监听，不复位', flush=True)

    # Windows 串口是独占的：必须等 ATCI 配置/复位命令用完并关闭句柄后，
    # 才能启动端口监听，否则 atci_port() 会打不开串口。
    threading.Thread(target=port_scanner, daemon=True).start()
    time.sleep(0.5)

    t0 = time.time()
    while time.time() - t0 < a.seconds:
        time.sleep(1)
    stop.set()
    time.sleep(0.6)

    with lock:
        body = list(lines)
    with open(OUT, 'w', encoding='utf-8', errors='ignore') as f:
        f.write('\n'.join(body) + '\n')

    print('\n抓到 %d 行 → %s' % (len(body), OUT), flush=True)
    keys = ('BSP_CTP', '[CTP]', 'ITE', '7258', 'EINT', 'backlight', 'VIB',
            'CTP', 'touch', 'TOUCH', 'LCM', 'NT35350')
    key = [l for l in body if any(k in l for k in keys)]
    print('关键行 %d 条：' % len(key), flush=True)
    for l in key[:120]:
        print('  ', l[:200], flush=True)
    if not key:
        print('（无关键行，前 30 行如下）', flush=True)
        for l in body[:30]:
            print('  ', l[:200], flush=True)
    return 0


if __name__ == '__main__':
    sys.exit(main())
