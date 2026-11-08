#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
原厂固件 ATCI 串口探针（W2 / MT2523）

原厂固件运行时会枚举两个 0E8D:0023 的 CDC-ACM 口：
    ACM COMMU1/DATA1, ACM COMMU2/DATA2, MASS STORAGE
其中一个是 ATCI 命令口。以前只被动读、没发命令，所以什么都收不到。

命令格式来自 SDK 源码 middleware/MTK/atci/at_command/at_command_reg.c：
    AT+EREG=0,<hex addr>          读寄存器 -> +EREG:0xADDR,0xVALUE OK
    AT+EREG=1,<hex addr>,<val>    写寄存器
    AT+EREG=?                     查询用法
    AT+ELCM=<op>                  推纯色（仅 MTK_BUILD_SMT_LOAD 构建）
    AT+OPENSYSLOG=1               打开 syslog（写 NVDM，重启后生效）
    AT+EPMUREG / AT+CLOCK / AT+CPUFGET / AT+EGPIO / AT+EVERINFO ...

用法：
    python tools/atci_probe.py --probe                 找哪个口是 ATCI、哪个波特率
    python tools/atci_probe.py --dump                 批量读关键寄存器并存盘
    python tools/atci_probe.py --cmd "AT+CLOCK=?"     发任意命令
    python tools/atci_probe.py --listen 30            被动监听 syslog N 秒
"""
import argparse
import json
import sys
import time

import serial
from serial.tools import list_ports

VID_PID = (0x0E8D, 0x0023)
BAUDS = (115200, 921600, 57600, 38400, 9600)

# 原厂正常点屏时最值得读的一组寄存器。
# 地址来自 SDK 头文件与本项目 hal/drivers/w2_lcd_nt35350.c 的逆向记录。
#
# 2026-11-04 实测修正：
#   - DSI 控制器基址是 DSI_BASE=0xA04A0000 (mt2523.h:179)，旧表漏掉了整块；
#   - LCD_BASE=0xA0450000 (mt2523.h:174)，0xF80/0xF90 是它的命令/数据窗口；
#   - 0xA2090000 在 MT2523 是 MIPI_TX_CFG_BASE (mt2523.h:229)，不是 RGU；
#   - 显示专用时钟门控 CM_PDN_COND0=0xA20A0000 (mt2523.h:2153)，
#     bit0..9 = HAL_CLOCK_CG_LCD .. HAL_CLOCK_CG_LCD_APB；
#   - 0xA0480010 bit0 是显示数据通路选择（1=DSI, 0=DBI），见
#     hal_display_dsi_internal.c:60 与 hal_display_lcd_internal.c:96。
DEFAULT_ADDRS = [
    (0xA0450000, "LCD_BASE +0x000"),
    (0xA0450004, "LCD_BASE +0x004"),
    (0xA0450008, "LCD_BASE +0x008"),
    (0xA045000C, "LCD_BASE +0x00C"),
    (0xA0450010, "LCD_STA / 中断状态附近"),
    (0xA0450014, "LCD_INTEN 附近"),
    (0xA0450F80, "LCD_SERIAL0_A0_LOW  (命令窗口)"),
    (0xA0450F90, "LCD_SERIAL0_A0_HIGH (数据窗口)"),
    (0xA0450FA0, "LCD_SERIAL1_A0_LOW"),
    (0xA0450FB0, "LCD_SERIAL1_A0_HIGH"),
    (0xA04A0000, "DSI_BASE +0x000 START"),
    (0xA04A0004, "DSI_BASE +0x004 STATUS"),
    (0xA04A0010, "DSI_BASE +0x010 COM_CON"),
    (0xA04A0014, "DSI_BASE +0x014 MODE_CON"),
    (0xA04A0060, "DSI_BASE +0x060 CMDQ_CON"),
    (0xA0480010, "显示数据通路 1=DSI 0=DBI"),
    (0xA20A0000, "CM_PDN_COND0 显示时钟门控"),
    (0xA2090000, "MIPI_TX_CFG_BASE +0x000"),
    (0xA2090004, "MIPITX_CON1"),
    (0xA2090040, "MIPITX_CON6 (RG_LNT_BGR_EN)"),
    (0xA0881000, "Remap_Base (Entry_HI0)"),
    (0xA0881004, "Remap_Base (Entry_LO0)"),
    (0xA2010300, "PDN_COND0 时钟门控"),
    (0xA2010320, "PDN_CLRD0 时钟门控"),
]

PROBE_CMDS = ["AT", "ATI", "AT+EREG=?", "AT+EVERINFO=?"]


def find_ports():
    return [p.device for p in list_ports.comports()
            if (p.vid or 0) == VID_PID[0] and (p.pid or 0) == VID_PID[1]]


def open_port(name, baud):
    try:
        s = serial.Serial(name, baud, timeout=0.35,
                          dsrdtr=False, rtscts=False,
                          write_timeout=1.0)
        s.setDTR(True)
        s.setRTS(True)
        return s
    except Exception:
        return None


def exchange(s, cmd, wait=0.6):
    """发一条 AT 命令并收集响应。ATCI 要求 \r 结尾。"""
    try:
        s.reset_input_buffer()
        s.write((cmd.strip() + "\r").encode("ascii"))
        time.sleep(wait)
        out = b""
        t0 = time.time()
        while time.time() - t0 < 1.6:
            chunk = s.read(4096)
            if chunk:
                out += chunk
            elif out:
                break
        return out.decode("utf-8", "replace")
    except Exception as e:
        return "<ERR %s>" % e


def probe():
    ports = find_ports()
    print("0E8D:0023 端口:", ports or "（无，原厂固件还没跑起来）")
    found = []
    for name in ports:
        for baud in BAUDS:
            s = open_port(name, baud)
            if s is None:
                continue
            print("\n--- %s @ %d ---" % (name, baud))
            score = 0
            for cmd in PROBE_CMDS:
                r = exchange(s, cmd)
                print("  %-16s -> %s" % (cmd, r.strip().replace("\r\n", " | ")[:160]))
                if "OK" in r or "+EREG" in r or "+EVERINFO" in r:
                    score += 1
            s.close()
            if score:
                found.append((name, baud, score))
                print("  >>> ATCI 命中，score=%d" % score)
                break
    print("\n=== 探测结论 ===")
    if found:
        best = max(found, key=lambda x: x[2])
        print("ATCI 口 = %s @ %d" % (best[0], best[1]))
        print("建议后续命令加 --port %s --baud %d" % (best[0], best[1]))
    else:
        print("没有口响应 AT 命令。可能原因：")
        print("  1) 设备还停在 BROM/DA（应只看到 0E8D:0003），需再冷启动一轮")
        print("  2) ATCI 口被 syslog/其他服务占用，或需先发 AT+OPENSYSLOG=1")
        print("  3) 波特率不在候选里，或该口是 MASS STORAGE 而非 ACM")
    return found


def command(name, baud, cmd, wait):
    s = open_port(name, baud)
    if s is None:
        print("打不开 %s @ %d" % (name, baud))
        return
    print(exchange(s, cmd, wait))
    s.close()


def dump(name, baud, out_path):
    s = open_port(name, baud)
    if s is None:
        print("打不开 %s @ %d" % (name, baud))
        return
    result = {"port": name, "baud": baud, "time": time.ctime(), "regs": {}}
    print("=== 读原厂固件（屏幕正常点亮时）的关键寄存器 ===")
    for addr, desc in DEFAULT_ADDRS:
        cmd = "AT+EREG=0,%X" % addr
        r = exchange(s, cmd, 0.45).strip().replace("\r\n", " | ")
        val = ""
        if "+EREG:" in r:
            part = r.split("+EREG:")[1]
            if "," in part:
                val = part.split(",")[1].split()[0].strip()
        result["regs"]["0x%08X" % addr] = {"desc": desc, "raw": r, "value": val}
        print("  0x%08X  %-38s %s" % (addr, desc, r[:100]))
    # 顺带读几个状态类命令
    print("\n=== 状态类命令 ===")
    for c in ("AT+EVERINFO=?", "AT+CLOCK=?", "AT+CPUFGET=?", "AT+SYSLOG=?"):
        r = exchange(s, c, 0.5).strip().replace("\r\n", " | ")
        result.setdefault("cmds", {})[c] = r
        print("  %-18s -> %s" % (c, r[:140]))
    s.close()
    with open(out_path, "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=2)
    print("\n已保存:", out_path)


def listen(name, baud, seconds):
    s = open_port(name, baud)
    if s is None:
        print("打不开 %s @ %d" % (name, baud))
        return
    print("被动监听 %s @ %d，%d 秒……" % (name, baud, seconds))
    t0 = time.time()
    buf = b""
    while time.time() - t0 < seconds:
        chunk = s.read(4096)
        if chunk:
            buf += chunk
            sys.stdout.write(chunk.decode("utf-8", "replace"))
            sys.stdout.flush()
        else:
            time.sleep(0.1)
    s.close()
    print("\n共收到 %d 字节" % len(buf))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--probe", action="store_true")
    ap.add_argument("--dump", action="store_true")
    ap.add_argument("--cmd")
    ap.add_argument("--listen", type=int)
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--wait", type=float, default=0.6)
    ap.add_argument("--out", default="atci_regs.json")
    a = ap.parse_args()

    if a.probe:
        probe()
    elif a.dump:
        dump(a.port or (find_ports() or ["COM9"])[0], a.baud, a.out)
    elif a.cmd:
        command(a.port or (find_ports() or ["COM9"])[0], a.baud, a.cmd, a.wait)
    elif a.listen:
        listen(a.port or (find_ports() or ["COM9"])[0], a.baud, a.listen)
    else:
        ap.print_help()


if __name__ == "__main__":
    main()
