#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""验证 BROM 能否读到掉电保留的 SRAM（用 .ram_text 已知内容做参照）。"""
import sys, os, struct, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from serial.tools import list_ports
from brom_dump import Link, handshake, find_new_port, read32


def main():
    limit = int(sys.argv[1]) if len(sys.argv) > 1 else 120
    base = {p.device for p in list_ports.comports()}
    link = None
    dl = time.time() + limit
    while time.time() < dl:
        p = find_new_port(base, max(1, int(dl - time.time())))
        if not p:
            break
        lnk = Link(p.device, 115200)
        if not lnk.open_retry():
            base.add(p.device)
            time.sleep(0.2)
            continue
        if handshake(lnk):
            link = lnk
            print("握手成功: %s" % p.device)
            break
        lnk.close()
        base.add(p.device)

    if link is None:
        print("没等到 BROM")
        return 1

    print("\n=== SRAM 保留性验证 ===")
    print("期望 0x00000000: 04028000 08010001 08020769 00001501")
    for addr, label in [(0x00000000, ".ram_text 起始(期望非零)"),
                        (0x00001000, ".ram_text 内(期望非零)"),
                        (0x00010000, "诊断区候选"),
                        (0x00020000, "SRAM 更深")]:
        d, st, note = read32(link, addr, 16)
        if d and len(d) >= 16:
            w = struct.unpack('<4I', d[:16])
            print("  0x%08X %-22s: %s" % (addr, label, ' '.join('%08X' % x for x in w)))
        else:
            print("  0x%08X %-22s: 读失败 %s" % (addr, label, note))

    link.close()
    return 0


if __name__ == '__main__':
    sys.exit(main())
