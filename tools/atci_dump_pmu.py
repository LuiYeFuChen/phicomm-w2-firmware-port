#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
在原厂固件运行时，用 ATCI 把 MT6385 PMU 的寄存器整批 dump 出来。

背景：W2 的板级电源配置（哪几路 LDO、多少伏、谁使能）只存在于原厂固件里，
SDK 只带 2523 HDK 的默认值。我们自己的固件只调了 pmu_init()（MT6385 基础初始化），
没有复刻板级电源轨 —— 实测 I2C 两条线连内部上拉都拉不高，是典型的悬空，
说明外部上拉所在的电源轨没供电；屏幕面板很可能同一根源。

命令语法（middleware/MTK/atci/at_command/at_command_pmu.c）：
    AT+EPMUREG=0,<hexaddr>        -> +EPMUREG:0xADDR,0xVAL
    AT+EPMUREG=1,<hexaddr>,<val>  写
读的时候 mask=0xFF、shift=0，也就是整字节。

用法：
    python tools/atci_dump_pmu.py                 # 默认扫 0x0000-0x0FFF
    python tools/atci_dump_pmu.py --from 0 --to 0x3FF
    python tools/atci_dump_pmu.py --port COM5
"""
import argparse
import json
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from atci_probe import open_port, exchange, find_ports  # noqa: E402

RE_VAL = re.compile(r"\+EPMUREG:0x([0-9a-fA-F]+),0x([0-9a-fA-F]+)")


def read_pmu(s, addr, wait=0.12, retry=2):
    for _ in range(retry):
        r = exchange(s, "AT+EPMUREG=0,%X" % addr, wait)
        m = RE_VAL.search(r)
        if m:
            return int(m.group(2), 16), True
        time.sleep(0.02)
    return None, False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--from", dest="lo", default="0")
    ap.add_argument("--to", dest="hi", default="FFF")
    ap.add_argument("--out", default=os.path.join("docs", "atci_官方PMU寄存器.json"))
    a = ap.parse_args()

    lo = int(a.lo, 16) if isinstance(a.lo, str) else a.lo
    hi = int(a.hi, 16) if isinstance(a.hi, str) else a.hi

    ports = [a.port] if a.port else find_ports()
    if not ports:
        print("没有 0E8D:0023 端口：原厂固件还没跑起来")
        return 1

    s = None
    used = None
    for p in ports:
        cand = open_port(p, a.baud)
        if cand is None:
            continue
        r = exchange(cand, "AT", 0.3)
        if "OK" in r:
            s, used = cand, p
            break
        cand.close()
    if s is None:
        print("找到端口但都没有 ATCI 响应：%s" % ports)
        return 2
    print("ATCI 就绪：%s @ %d" % (used, a.baud), flush=True)

    # 先确认 EPMUREG 可用
    probe = exchange(s, "AT+EPMUREG=?", 0.4)
    print("AT+EPMUREG=? -> %s" % probe.strip().replace("\r\n", " | "), flush=True)
    if "+EPMUREG" not in probe:
        print("该固件没编 AT+EPMUREG，退出")
        s.close()
        return 3

    result = {"port": used, "baud": a.baud, "time": time.ctime(),
              "range": [lo, hi], "regs": {}}
    nz = {}
    fails = 0
    t0 = time.time()
    total = hi - lo + 1
    for i, addr in enumerate(range(lo, hi + 1)):
        v, ok = read_pmu(s, addr)
        if ok:
            result["regs"]["%04X" % addr] = v
            if v:
                nz["%04X" % addr] = v
        else:
            fails += 1
        if (i % 256) == 0:
            print("  ... 0x%03X/%0.0f%%  %ds  读到 %d 个，失败 %d 个，非零 %d 个"
                  % (addr, 100.0 * i / total, int(time.time() - t0),
                     len(result["regs"]), fails, len(nz)), flush=True)

    s.close()
    result["nonzero"] = nz
    os.makedirs(os.path.dirname(a.out), exist_ok=True)
    with open(a.out, "w", encoding="utf-8") as f:
        json.dump(result, f, ensure_ascii=False, indent=1)
    print("\n扫完 0x%03X-0x%03X，读到 %d 个，非零 %d 个，用时 %ds"
          % (lo, hi, len(result["regs"]), len(nz), int(time.time() - t0)), flush=True)
    print("已保存:", a.out, flush=True)
    if nz:
        print("\n非零寄存器（前 80 个）:")
        for k in list(nz)[:80]:
            print("  PMU[0x%s] = 0x%02X" % (k, nz[k]))
    return 0


if __name__ == "__main__":
    sys.exit(main())
