#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""分段刷回原厂固件（每段 1MB，失败可单独重试）。

为什么需要分段
--------------
一次性写 3.94MB 连续失败在 36%~42%（约 1.5~1.8MB）：
    <ERROR> DA didn't send response data to FlashTool !
    Target might be shutdown unexpectedly.
提示目标板在写入中途掉电/复位。历史上整包 4MB 成功过一次
（flash_u_2.log，100% Done），说明镜像和流程都没问题，
是"连续写太久 + 供电/连线下滑"导致的偶发中断。

分段后每段只写 1MB（约 20 秒），中途断了只影响这一段，
重试成本从 4MB 降到 1MB。

用法：
    python tools/flash_orig_chunked.py            # 从头刷到完
    python tools/flash_orig_chunked.py --from 2   # 从第 2 段开始（0 基）
每段之前会等待 BROM 端口出现（关机插线即可），失败自动重试同一段。
"""
import argparse
import os
import re
import subprocess
import sys
import time

from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'
SRC = os.path.join(WIN, 'w2_orig_app.bin')
BASE_ADDR = 0x08010000
CHUNK = 0x100000          # 1MB
RETRY = 4

CFG_TMPL = """general:
    config_version : v2.0
    platform: MT2523

main_region:
    address_type: physical
    rom_list:
        - rom:
            file: {name}
            name: ROM
            begin_address: 0x{addr:08x}
"""


def brom_port():
    for p in list_ports.comports():
        if ((p.vid or 0), (p.pid or 0)) == (0x0E8D, 0x0003):
            return p.device
    return None


def wait_brom(timeout=1800):
    t0 = time.time()
    while time.time() - t0 < timeout:
        d = brom_port()
        if d:
            return d
        time.sleep(0.2)
    return None


def split_chunks():
    data = open(SRC, 'rb').read()
    n = (len(data) + CHUNK - 1) // CHUNK
    out = []
    for i in range(n):
        a = data[i * CHUNK:(i + 1) * CHUNK]
        name = 'w2_orig_p%d.bin' % i
        path = os.path.join(WIN, name)
        with open(path, 'wb') as f:
            f.write(a)
        cfg = 'w2_orig_p%d.cfg' % i
        with open(os.path.join(WIN, cfg), 'w', encoding='utf-8') as f:
            f.write(CFG_TMPL.format(name=name, addr=BASE_ADDR + i * CHUNK))
        out.append((i, cfg, len(a), BASE_ADDR + i * CHUNK))
        print('  段 %d: %s @ 0x%08x  %d 字节' % (i, name, BASE_ADDR + i * CHUNK, len(a)))
    return out


def flash_once(cfg, dev):
    log = os.path.join(WIN, 'flash_chunk.log')
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'), '--cfg', cfg,
                              '--UART', dev, '-d', '--reset'],
                             cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=300)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
    txt = open(log, 'rb').read().decode('utf-8', 'ignore')
    return 'Done' in txt, txt


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--from', dest='start', type=int, default=0)
    args = ap.parse_args()

    print('切分镜像：')
    chunks = split_chunks()

    for i, cfg, size, addr in chunks:
        if i < args.start:
            continue
        ok = False
        for attempt in range(1, RETRY + 1):
            print('\n=== 段 %d (0x%08x, %d 字节) 第 %d 次尝试 ===' % (i, addr, size, attempt))
            dev = brom_port()
            if not dev:
                print('请把手表关机再插线（等待下载模式）...', flush=True)
                dev = wait_brom()
                if not dev:
                    print('等待超时，退出')
                    return 2
            print('检测到 %s，写入中...' % dev, flush=True)
            ok, txt = flash_once(cfg, dev)
            pr = re.findall(r'<PROGRESS>[^\r\n]*', txt)
            print('  结果: %s' % (pr[-1].strip() if pr else '(无进度)'))
            if ok:
                print('  段 %d 完成' % i)
                break
            err = [l for l in txt.split('\n') if 'Error Code' in l or '<ERROR>' in l]
            print('  失败: %s' % (err[:2] if err else '未知'))
            time.sleep(1)

        if not ok:
            print('\n段 %d 连续 %d 次失败，停止。' % (i, RETRY))
            print('建议：换 USB 口（台式机后置）、换短线、确认插紧后再试。')
            return 3

    print('\n全部 %d 段写入完成。' % len(chunks))
    return 0


if __name__ == '__main__':
    sys.exit(main())
