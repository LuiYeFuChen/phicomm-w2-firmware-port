#!/usr/bin/env python3
"""
W2 固件 Thumb-2 精确分析工具（基于 capstone，无需 Ghidra）
用法:
  python thumb_analyze.py disasm 0x80ade64 0x80ade90     # 反汇编地址区间
  python thumb_analyze.py tbb 0x80adeb4 7                # 解析 tbb 跳转表(N项)
  python thumb_analyze.py tbh 0x80ae02c 6                # 解析 tbh 跳转表(N项)
  python thumb_analyze.py func 0x80ade64 200             # 从入口反汇编N字节
  python thumb_analyze.py str 0x436                      # 查看文件偏移处数据/字符串

镜像: _re/code_0_2m.bin, 加载基址 0x08000000 (XIP)
"""
import sys
from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_MCLASS

IMG = "_re/code_0_2m.bin"
BASE = 0x08000000
data = open(IMG, "rb").read()
md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_MCLASS)
md.detail = True


def off(addr):
    return addr - BASE


def disasm(start, end):
    for ins in md.disasm(data[off(start):off(end)], start):
        print(f"  0x{ins.address:08x}: {ins.bytes.hex():10s} {ins.mnemonic:8s} {ins.op_str}")


def tbb(table_insn_addr, n, halfword=False):
    """table_insn_addr = tbb/tbh 指令地址; 表基址 = 指令地址+4"""
    tbase = table_insn_addr + 4
    scale = 2
    print(f"  跳转表 @ 0x{tbase:08x} ({'tbh' if halfword else 'tbb'}, {n} 项):")
    for i in range(n):
        p = off(tbase) + i * (2 if halfword else 1)
        b = int.from_bytes(data[p:p + (2 if halfword else 1)], "little")
        target = tbase + scale * b
        print(f"    [{i}] 0x{i:02x}: raw=0x{b:04x} -> 0x{target:08x}")


def show_bytes(addr, n=64):
    chunk = data[off(addr):off(addr) + n]
    asc = "".join(chr(b) if 32 <= b < 127 else "." for b in chunk)
    print(f"  0x{addr:08x} (file off 0x{off(addr):06x}):")
    print(f"    hex  : {chunk[:32].hex(' ')}")
    print(f"    ascii: {asc}")


if __name__ == "__main__":
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    cmd = sys.argv[1]
    a = int(sys.argv[2], 0)
    if cmd == "disasm":
        disasm(a, int(sys.argv[3], 0))
    elif cmd == "tbb":
        tbb(a, int(sys.argv[3]))
    elif cmd == "tbh":
        tbb(a, int(sys.argv[3]), halfword=True)
    elif cmd == "func":
        disasm(a, a + int(sys.argv[3]))
    elif cmd == "str":
        show_bytes(a, int(sys.argv[3]) if len(sys.argv) > 3 else 64)
    else:
        print(__doc__)
