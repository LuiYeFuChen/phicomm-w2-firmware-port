#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""从 BROM 读取固件写在 RAM 里的阶段快照（w2_diag_record）。

固件在每个关键步骤后把寄存器状态写到 0x003FF000 + stage*0x80，
然后停止喂狗 → 看门狗复位 → 进入 BROM。此时 RAM 内容仍在，可读回。

用法: python -u tools/brom_read_diag.py 180
"""
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from serial.tools import list_ports  # noqa: E402
from brom_dump import Link, handshake, find_new_port  # noqa: E402

BASE = 0x1000EF80
STRIDE = 24*4
STAGES = 4

FIELDS = [
    "magic", "stage",
    "DSI_START", "DSI_STATUS", "DSI_TXRX_CON", "DSI_MODE_CON", "DSI_COM_CON",
    "STATE_DBG0", "STATE_DBG1",
    "CM_PDN_COND0", "MIPITX_CON0", "LCDDS(PCW)", "LCDDS1(PWDB)",
    "LCD_START", "LCD_STATUS",
    "s_te_ok", "s_fd_seen", "s_dcs_fail",
    "s_init_rc_fail", "s_roi_zero", "s_ulps_ok", "end",
]


def main():
    seconds = int(sys.argv[1]) if len(sys.argv) > 1 else 180
    print("等待 BROM 0E8D:0003（固件约 60s 复位一次）...", flush=True)
    base = {p.device for p in list_ports.comports()}
    deadline = time.time() + seconds
    link = None

    while time.time() < deadline:
        p = find_new_port(base, max(1, int(deadline - time.time())))
        if not p:
            break
        lnk = Link(p.device, 115200)
        if not lnk.open_retry():
            base.add(p.device)
            time.sleep(0.2)
            continue
        if handshake(lnk):
            link = lnk
            print("握手成功 (%s)" % p.device, flush=True)
            break
        lnk.close()
        base.add(p.device)

    if link is None:
        print("没等到 BROM")
        return 1

    try:
        from brom_dump import read32
        data, status, note = read32(link, BASE, 0x180 // 4)
        if not data or len(data) < 0x180:
            print("读取失败: %s %s" % (status, note))
            return 1
    finally:
        link.close()

    words = list(struct.unpack("<96I", data[:0x180]))

    for st in range(STAGES):
        off = (st * STRIDE) // 4
        blk = words[off:off + len(FIELDS)]
        if blk[0] != 0x57324447:
            print("\n=== 阶段 %d: 无数据（magic=0x%08X）===" % (st, blk[0]))
            continue
        print("\n=== 阶段 %d @ 0x%08X ===" % (st, BASE + st * STRIDE))
        for name, val in zip(FIELDS, blk):
            print("   %-16s 0x%08X" % (name, val))

    return 0


if __name__ == "__main__":
    sys.exit(main())
