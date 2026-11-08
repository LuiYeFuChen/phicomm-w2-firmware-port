#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""固件交叉引用：给一段字符串，找出"谁在用它"，并把周围代码反汇编出来。

为什么需要它
------------
这颗片子跑的是 Cortex-M4 + Thumb-2，编译器把字符串地址放在**常量池**里，
代码用 `ldr r0, [pc, #imm]` 取。所以只要在整片 flash 里搜这个 32 位地址的
小端字节，就能找到引用点，再往前反汇编几十字节就能看到调用上下文。

这比"从入口一路跟"快得多：固件 2MB 代码、没有符号表，靠日志字符串反查
是唯一现实的入口。

用法：
    python tools/xref.py <flash.bin> "initialize touch" [--ctx 96]
    python tools/xref.py <flash.bin> --addr 0x0825a868
    python tools/xref.py <flash.bin> --list "CTP" [--max 20]
"""
import argparse
import re
import struct
import sys

from capstone import Cs, CS_ARCH_ARM, CS_MODE_THUMB, CS_MODE_LITTLE_ENDIAN

BASE = 0x08000000


def load(path):
    return open(path, 'rb').read()


def find_strings(data, needle):
    """返回 [(offset, va, text)]，needle 可以是 bytes"""
    out = []
    if isinstance(needle, str):
        needle = needle.encode('latin1')
    for m in re.finditer(re.escape(needle), data):
        off = m.start()
        end = data.find(b'\x00', off)
        if end < 0:
            end = off + 80
        txt = data[off:end]
        out.append((off, BASE + off, txt.decode('latin1', 'replace')))
    return out


def find_refs(data, va):
    """搜常量池里出现的这个地址（小端 4 字节），返回文件偏移列表"""
    pat = struct.pack('<I', va)
    out = []
    i = 0
    while True:
        j = data.find(pat, i)
        if j < 0:
            break
        out.append(j)
        i = j + 1
    return out


def disasm(data, off, size, va, md):
    chunk = data[off:off + size]
    return list(md.disasm(chunk, va))


def show(data, off, ctx, md, title):
    start = max(0, off - ctx)
    va = BASE + start
    print('--- %s  (文件偏移 0x%06x, VA 0x%08x) ---' % (title, start, va))
    for ins in disasm(data, start, off - start + 16, va, md):
        mark = '>>' if abs(ins.address - (BASE + off)) < 4 else '  '
        print('  %s %08x  %-8s %s' % (mark, ins.address, ins.mnemonic, ins.op_str))
    print()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('bin')
    ap.add_argument('needle', nargs='?')
    ap.add_argument('--addr', help='直接给字符串 VA（0x...）')
    ap.add_argument('--ctx', type=int, default=64, help='反汇编前多少字节')
    ap.add_argument('--list', action='store_true', help='只列匹配的字符串，不反汇编')
    ap.add_argument('--max', type=int, default=8)
    args = ap.parse_args()

    data = load(args.bin)
    md = Cs(CS_ARCH_ARM, CS_MODE_THUMB | CS_MODE_LITTLE_ENDIAN)
    md.detail = False

    if args.addr:
        va = int(args.addr, 16)
        refs = find_refs(data, va)
        print('字符串 VA 0x%08x 被 %d 处引用' % (va, len(refs)))
        for r in refs[:args.max]:
            show(data, r, args.ctx, md, '引用')
        return 0

    if not args.needle:
        ap.error('需要 needle 或 --addr')

    hits = find_strings(data, args.needle)
    print('"%s" 命中 %d 条' % (args.needle, len(hits)))
    if args.list:
        for off, va, txt in hits[:args.max * 4]:
            print('  0x%06x  VA 0x%08x  %r' % (off, va, txt[:70]))
        return 0

    for off, va, txt in hits[:args.max]:
        print('\n===== %r  @VA 0x%08x =====' % (txt[:60], va))
        refs = find_refs(data, va)
        if not refs:
            print('  （没有直接引用：可能是通过表间接访问，或被压缩/内联）')
            continue
        print('  引用 %d 处' % len(refs))
        for r in refs[:3]:
            show(data, r, args.ctx, md, '引用点')
    return 0


if __name__ == '__main__':
    sys.exit(main())
