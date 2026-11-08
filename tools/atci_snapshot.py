#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
原厂固件运行时寄存器快照扫描（W2 / MT2523, ATCI AT+EREG=0）

用途：在【屏幕正常点亮】的原厂固件下，把显示子系统/时钟/PMIC 相关寄存器
      整批读出来并保存，之后与自研固件写进去的值逐项对比，定位黑屏差异。

注意（来自 SDK at_command_reg.c:70-95 的实现）：
    uint16_t read_value = *((volatile unsigned int *)addr);
  即做 32 位读，但只回传【低 16 位】。所以本工具记录的都是低半字。
  模块时钟被门控关闭时，读回通常为 0（不代表寄存器真的被清零）。

用法：
    python tools/atci_snapshot.py --port COM5 --scan
    python tools/atci_snapshot.py --port COM5 --scan --full
    python tools/atci_snapshot.py --port COM5 --range A04A0000:A04A0200
"""
import argparse
import json
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from atci_probe import open_port, exchange, find_ports  # noqa: E402

# 名称 -> (基址, 结束偏移, 步长)
BLOCKS = {
    "LCD":     (0xA0450000, 0x020, 4),
    "LCD_WIN": (0xA0450F00, 0x100, 4),
    "DSI":     (0xA04A0000, 0x200, 4),
    "MIPITX":  (0xA2090000, 0x080, 4),
    "CONFIG":  (0xA2010000, 0x080, 4),
    "PDN":     (0xA2010300, 0x040, 4),
    "CM_PDN":  (0xA20A0000, 0x030, 4),   # 显示专用时钟门控 cond/set/clr
    "DATAPATH": (0xA0480000, 0x020, 4),  # 0xA0480010 bit0: 1=DSI 0=DBI
    "GPIO":    (0xA2020000, 0x040, 4),
}

RE_VAL = re.compile(r"\+EREG:0x([0-9a-fA-F]+),0x([0-9a-fA-F]+)")


def read_reg(s, addr, wait=0.12, retry=2):
    """发送 AT+EREG=0 并解析低 16 位值；返回 (value, raw)。"""
    for _ in range(retry):
        r = exchange(s, "AT+EREG=0,%X" % addr, wait)
        m = RE_VAL.search(r)
        if m:
            return int(m.group(2), 16), r.strip().replace("\r\n", " | ")
        time.sleep(0.05)
    return None, r.strip().replace("\r\n", " | ")


def scan(s, blocks, verbose=True):
    out = {}
    for name in blocks:
        base, size, step = BLOCKS[name]
        regs, nonzero = {}, {}
        for off in range(0, size, step):
            a = base + off
            v, raw = read_reg(s, a)
            regs["0x%08X" % a] = v
            if v:
                nonzero["0x%08X" % a] = v
        out[name] = {"base": "0x%08X" % base, "regs": regs, "nonzero": nonzero}
        if verbose:
            print("[%-7s] 扫 %3d 个地址，非零 %3d 个" %
                  (name, size // step, len(nonzero)), flush=True)
            for k, v in nonzero.items():
                print("    %s = 0x%04X" % (k, v), flush=True)
    return out


def scan_range(s, spec):
    lo, hi = spec.split(":")
    base, end = int(lo, 16), int(hi, 16)
    vals = {}
    for a in range(base, end, 4):
        v, _ = read_reg(s, a)
        vals["0x%08X" % a] = v
        if v:
            print("  0x%08X = 0x%04X" % (a, v), flush=True)
    return {"range": spec, "regs": vals}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--scan", action="store_true")
    ap.add_argument("--full", action="store_true", help="额外扫 LCD_WIN/GPIO")
    ap.add_argument("--range", help="十六进制区间 A04A0000:A04A0200")
    ap.add_argument("--out", default="atci_snapshot.json")
    a = ap.parse_args()

    port = a.port or (find_ports() or ["COM5"])[0]
    s = open_port(port, a.baud)
    if s is None:
        print("打不开 %s @ %d" % (port, a.baud))
        return 1
    print("端口 %s @ %d，原厂固件运行中" % (port, a.baud), flush=True)
    print("校验 AT: %s" % exchange(s, "AT", 0.3).strip().replace("\r\n", " | "),
          flush=True)

    result = {"port": port, "baud": a.baud, "time": time.ctime(),
              "note": "AT+EREG=0 只返回 32 位寄存器的低 16 位"}
    if a.range:
        result["custom"] = scan_range(s, a.range)
    else:
        names = ["LCD", "DSI", "MIPITX", "CONFIG", "PDN"]
        if a.full:
            names += ["LCD_WIN", "GPIO"]
        result["blocks"] = scan(s, names)

    s.close()
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=2)
    print("\n已保存:", a.out, flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main())
