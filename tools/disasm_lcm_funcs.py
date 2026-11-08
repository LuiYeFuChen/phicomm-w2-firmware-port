#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
反汇编原厂固件里由 RAM 函数指针表指到的点屏函数。

镜像：../_backup/flash_4m_原厂_20261103.bin，加载基址 0x08000000，
故文件偏移 = addr - 0x08000000。函数表来自 ATCI 读到的
0x100ABAB8..0x100ABAE0（见 docs/atci_官方显示结构体.json）。

用法：
  python tools/disasm_lcm_funcs.py                    # 全部函数
  python tools/disasm_lcm_funcs.py --addr 0x080C49DD --len 160
"""
import argparse
import os
import sys

from capstone import (Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_MCLASS)

FLASH = 0x08000000
IMG = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..",
                   "_backup", "flash_4m_原厂_20261103.bin")

# 0x100ABAB8 起的函数指针表（奇数地址 = Thumb 标志，实际地址去掉 bit0）
FUNC_TABLE = [
    (0x100ABAB8, 0x080C476D, "f00"),
    (0x100ABABC, 0x080C4735, "f01"),
    (0x100ABAC0, 0x080C484D, "f02"),
    (0x100ABAC4, 0x080C4BB9, "f03"),
    (0x100ABAC8, 0x080C4ACD, "f04"),
    (0x100ABACC, 0x080C471B, "f05"),
    (0x100ABAD0, 0x080C471D, "f06"),
    (0x100ABAD4, 0x080C4721, "f07"),
    (0x100ABAD8, 0x080C471F, "f08"),
    (0x100ABADC, 0x080C49DD, "f09_IOCTRL?"),
    (0x100ABAE0, 0x080C4945, "f10"),
]

md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
md.detail = True
md.skipdata = True          # 遇到字面量池/数据时跳过而不是中断整段


def load():
    with open(IMG, "rb") as f:
        return f.read()


def disasm(data, addr, length, label=""):
    off = addr - FLASH
    if off < 0 or off >= len(data):
        print("地址越界 0x%08X" % addr)
        return []
    code = data[off:off + length]
    print("\n===== %s  0x%08X  (%d bytes) =====" % (label, addr, len(code)))
    out = []
    for ins in md.disasm(code, addr):
        line = "  0x%08X  %-10s %-8s %s" % (
            ins.address, ins.bytes.hex(), ins.mnemonic, ins.op_str)
        print(line)
        out.append(line)
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--addr")
    ap.add_argument("--len", type=int, default=160)
    ap.add_argument("--all", action="store_true")
    ap.add_argument("--out")
    a = ap.parse_args()
    data = load()
    print("镜像 %s  %d 字节" % (os.path.basename(IMG), len(data)))

    if a.addr:
        disasm(data, int(a.addr, 16) & ~1, a.len, "手动指定")
        return 0

    # 默认：把函数表覆盖的整段 0x080C4700..0x080C4D00 反汇编，
    # 线性扫描比按函数指针切块更不容易漏掉常量池里的立即数。
    if a.all:
        lines = disasm(data, 0x080C4700, 0x600, "LCM 驱动整段")
    else:
        lines = []
        for slot, ptr, name in FUNC_TABLE:
            lines += disasm(data, ptr & ~1, a.len,
                            "%s  slot=0x%08X" % (name, slot))
    if a.out:
        with open(a.out, "w", encoding="utf-8") as f:
            f.write("\n".join(lines))
        print("\n已保存:", a.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
