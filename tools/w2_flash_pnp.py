#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""一插上就抓的刷机助手（PnP + 应用态自复位双通道）。

背景（2026-11-25 复盘）：
  * 自研固件的 USB PID 也是 0x0003，和 BROM 完全一样，光看 PID 分不出在哪；
  * 插上 USB 后芯片先在 BootROM 下载模式等握手 ~15s，超时才跳 bootloader→应用；
  * coda 只有在 BROM 窗口内才能连上，窗口外一律 <ERROR> Unknown Error。

本工具两条通道：
  A) 等 0E8D:0003 出现 -> 立刻 coda。用于"用户刚插线"或"设备正在 BROM"。
  B) 若 A 失败（设备已跳应用态）：开 CDC 发 REPORT 确证应用活着，
     再发 "BROM"（固件拉低 GPIO_B2 + WDT 复位，硬件级强制进下载模式），
     等端口消失->重现，再立刻 coda。这条不需要人手拔插。

用法：
    python tools/w2_flash_pnp.py                # 默认 build/w2_firmware.bin
    python tools/w2_flash_pnp.py --bin=xxx.bin
    python tools/w2_flash_pnp.py --wait=180     # 等插线的秒数
"""
import os
import sys
import time
import shutil
import subprocess

import serial
from serial.tools import list_ports

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.path.join(REPO, 'build', 'w2_firmware.bin')

MTK_VID = 0x0E8D
PID_NAMES = {0x0003: 'BROM/自研CDC', 0x0023: '原厂复合设备', 0x2000: 'preloader'}


def mtk_ports():
    return [p for p in list_ports.comports() if (p.vid or 0) == MTK_VID]


def wait_appear(timeout):
    """等 0E8D:0003 出现，返回端口名。每 5s 打印一次心跳。"""
    t0 = time.time()
    last = 0
    while time.time() - t0 < timeout:
        for p in mtk_ports():
            if (p.pid or 0) == 0x0003:
                return p.device
        if time.time() - last >= 5:
            print('[pnp] 等待设备出现... %ds/%ds' % (int(time.time() - t0), timeout), flush=True)
            last = time.time()
        time.sleep(0.03)
    return None


def wait_disappear(timeout=15):
    t0 = time.time()
    while time.time() - t0 < timeout:
        if not [p for p in mtk_ports() if (p.pid or 0) == 0x0003]:
            return True
        time.sleep(0.03)
    return False


def coda_flash(port, tag, timeout=45):
    log = os.path.join(WIN, 'flash_%s.log' % tag)
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'),
                              '--cfg', 'w2_flash.cfg', '--UART', port,
                              '-d', '--reset'],
                             cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill()
            p.wait()
    raw = open(log, 'rb').read()
    txt = raw.decode('utf-8', 'ignore')
    ok = 'Done' in txt
    errs = [l.strip() for l in txt.replace('\r', '\n').split('\n')
            if ('ERROR' in l or 'Error' in l or 'PROGRESS' in l)]
    return ok, len(raw), (errs[-1] if errs else '(日志为空)')


def app_alive(port, tries=3):
    """确认应用态 CDC 活着：REPORT 应回 'W2 UP='。注意关 DTR/RTS，避免误触软复位。"""
    for _ in range(tries):
        try:
            s = serial.Serial(port, 115200, timeout=0.8)
            s.dtr = False
            s.rts = False
            time.sleep(0.15)
            s.reset_input_buffer()
            s.write(b'REPORT\r\n')
            time.sleep(0.7)
            r = s.read(2048)
            s.close()
            if b'W2 UP=' in r:
                return True
        except Exception:
            pass
        time.sleep(0.5)
    return False


def send_brom(port):
    """发 BROM：固件拉低 GPIO_B2 后 WDT 复位 -> 硬件级强制进 BootROM 下载模式。"""
    s = serial.Serial(port, 115200, timeout=0.5)
    s.dtr = False
    s.rts = False
    time.sleep(0.15)
    s.reset_input_buffer()
    s.write(b'BROM\r\n')
    s.flush()
    time.sleep(0.12)
    s.close()


def main():
    binarg = DEFAULT_BIN
    wait_s = 180
    for a in sys.argv[1:]:
        if a.startswith('--bin='):
            binarg = a.split('=', 1)[1]
        elif a.startswith('--wait='):
            wait_s = int(a.split('=', 1)[1])

    # 0) 准备镜像
    if not os.path.exists(binarg):
        print('[pnp] 镜像不存在: %s' % binarg, flush=True)
        return 4
    shutil.copy(binarg, os.path.join(WIN, 'w2_app.bin'))
    sz = os.path.getsize(binarg)
    print('[pnp] 镜像 %s (%d B) -> w2_app.bin' % (binarg, sz), flush=True)

    # 1) 通道 A：等设备出现，立刻刷
    port = wait_appear(wait_s)
    if not port:
        print('[pnp] 等不到设备。请检查 USB 线/供电后重试。', flush=True)
        return 1
    print('[pnp] 设备出现: %s -> 立刻 coda（BROM 窗口）' % port, flush=True)
    ok, n, note = coda_flash(port, 'pnpA')
    if ok:
        print('[pnp] SUCCESS 通道A 刷入完成（日志 %d B）' % n, flush=True)
        return 0
    print('[pnp] 通道A 失败（日志 %d B）: %s' % (n, note), flush=True)

    # 2) 通道 B：等它跳回应用态，用 BROM 命令强制复位进下载模式
    print('[pnp] 按通道B处理：等设备跳回应用态...', flush=True)
    time.sleep(3)
    port = wait_appear(30)
    if not port:
        print('[pnp] 通道B：设备未再现，放弃。', flush=True)
        return 2
    if not app_alive(port, tries=6):
        print('[pnp] 通道B：应用态无响应（软死锁），需物理拔插。', flush=True)
        return 3
    print('[pnp] 应用态确认存活 -> 发 BROM 强制进下载模式', flush=True)
    send_brom(port)
    if not wait_disappear(15):
        print('[pnp] 通道B：端口未消失，BROM 命令可能没生效。', flush=True)
        return 3
    port = wait_appear(30)
    if not port:
        print('[pnp] 通道B：复位后设备未再现。', flush=True)
        return 2
    print('[pnp] 复位后设备出现: %s -> coda' % port, flush=True)
    ok, n, note = coda_flash(port, 'pnpB')
    if ok:
        print('[pnp] SUCCESS 通道B 刷入完成（日志 %d B）' % n, flush=True)
        return 0
    print('[pnp] 通道B 失败（日志 %d B）: %s' % (n, note), flush=True)
    return 5


if __name__ == '__main__':
    rc = main()
    print('[pnp] END rc=%s' % rc, flush=True)
    sys.exit(rc)
