#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""一键自主刷机：发 BROM 命令 -> 设备强制进下载模式 -> coda 刷入 -> 校验。

前置：设备已在应用态（CDC / COM7），且固件带命令通道（w2_usb_cmd.c）。
原理：固件收到 "BROM" 后拉低 GPIO_B2(=GPIO20) 并软件复位，芯片进 BootROM
      下载模式（稳定 7~15 秒等待 coda，无握手续跳正常启动）。
      本工具发命令后立刻跑 coda，抓住窗口刷入。
      若单次窗口错过（coda 没连上），设备会自动跳回应用态，工具再发
      BROM 重试，直到刷入成功。

用法：
    python tools/w2_reflash.py            # 用默认 COM7
    python tools/w2_reflash.py COM8       # 指定端口
    python tools/w2_reflash.py --bin path/to/app.bin
"""
import time, serial, subprocess, os, sys, shutil

WIN = r'C:\Users\Clevo\WorkBuddy\2026-11-02-14-00-13\_tools\IoT_Flash_Tool\win'
DEFAULT_PORT = 'COM7'
MAX_TRIES = 8

# 仓库根目录（tools/ 的上一级）；默认刷最新构建产物，避免误刷陈旧镜像
REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DEFAULT_BIN = os.path.join(REPO, 'build', 'w2_firmware.bin')

def coda_flash(port, timeout=18):
    log = os.path.join(WIN, 'flash_reflash.log')
    with open(log, 'wb') as f:
        p = subprocess.Popen([os.path.join(WIN, 'coda.exe'),
                              '--cfg', 'w2_flash.cfg', '--UART', port,
                              '-d', '--reset'],
                             cwd=WIN, stdout=f, stderr=subprocess.STDOUT)
        try:
            p.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            p.kill(); p.wait()
    data = open(log, 'rb').read().decode('utf-8', 'ignore')
    return 'Done' in data

def send_brom(port):
    s = serial.Serial(port, 115200, timeout=0.5)
    time.sleep(0.4)
    s.reset_input_buffer()
    s.write(b'BROM\r\n')
    s.close()

def wait_cdc(timeout=45):
    """等设备复位完 -> 过 BROM 窗口(7~15s) -> CDC 就绪 -> REPORT 校验。
    顺带把第一批收到的字节（含开机 I2C 普查打印）存档到 _boot_census.txt，
    那些打印只发一次、没接住就没了。"""
    t0 = time.time()
    while time.time() - t0 < timeout:
        try:
            s = serial.Serial('COM7', 115200, timeout=1.0)
            time.sleep(0.3)
            s.reset_input_buffer()
            s.write(b'REPORT\r\n'); time.sleep(0.6)
            r = s.read(1024); s.close()
            if b'W2 UP=' in r:
                try:
                    with open(os.path.join(os.path.dirname(os.path.abspath(__file__)),
                                           '_boot_census.txt'), 'wb') as f:
                        f.write(r)
                except Exception:
                    pass
                return True
        except Exception:
            pass
        time.sleep(1.0)
    return False

def main():
    port = sys.argv[1] if len(sys.argv) > 1 and not sys.argv[1].startswith('--') else DEFAULT_PORT
    binarg = None
    for a in sys.argv[1:]:
        if a.startswith('--bin'):
            binarg = a.split('=', 1)[1] if '=' in a else None
    if not binarg:
        # 未显式指定 --bin 时，默认用仓库最新构建产物
        if os.path.exists(DEFAULT_BIN):
            binarg = DEFAULT_BIN
        else:
            print('[reflash] 警告：未找到默认镜像 %s，将直接刷工具目录现有 w2_app.bin' % DEFAULT_BIN, flush=True)
    if binarg:
        shutil.copy(binarg, os.path.join(WIN, 'w2_app.bin'))
        print('[reflash] 已用镜像 %s 覆盖 w2_app.bin' % binarg, flush=True)

    print('[reflash] 目标端口 %s，开始自主刷机（最多 %d 次）...' % (port, MAX_TRIES), flush=True)
    for i in range(MAX_TRIES):
        try:
            send_brom(port)
        except Exception as e:
            print('[reflash] 发 BROM 失败（设备可能不在应用态）: %s' % e, flush=True)
            return 2
        print('[reflash] 第 %d 次：已发 BROM，等待 coda 抓窗口...' % (i+1), flush=True)
        if coda_flash(port):
            print('[reflash] coda Done=True，等待设备重启回应用态...', flush=True)
            if wait_cdc():
                print('[reflash] SUCCESS 自主刷机完成，CDC 已恢复（REPORT 校验通过）', flush=True)
                return 0
            else:
                print('[reflash] 已刷入但 CDC 未恢复，请检查', flush=True)
                return 3
        else:
            print('[reflash] 本次窗口未抓住，设备应已跳回应用态，重试...', flush=True)
            time.sleep(1)
    print('[reflash] 多次失败，请确认设备/镜像状态', flush=True)
    return 1

if __name__ == '__main__':
    rc = main()
    print('[reflash] END rc=%s' % rc, flush=True)
    sys.exit(rc)
