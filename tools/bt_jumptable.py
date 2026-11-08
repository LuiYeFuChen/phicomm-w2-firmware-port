#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""解析 mmi_bt_protocal.c 的 TBB/TBH 命令分发表，关联每个 case 的日志字符串。

用法：python tools/bt_jumptable.py
输出：docs/逆向_BT命令跳转表.txt
"""
import os
import re
import struct

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FW = os.path.join(ROOT, '_dumps', 'flash_4m.bin')
DIS = os.path.join(ROOT, '_re', 'disasm.txt')
OUT = os.path.join(ROOT, 'docs', '逆向_BT命令跳转表.txt')
BASE = 0x08000000

# (指令地址, 类型, 项数, 命令字基数, subcmd 来源说明)
TABLES = [
    (0x080ACE16, 'tbh', 49, 0x01, '主 subcmd：X - 1，cmp #48 → 命令字 0x01..0x31'),
    (0x080ADEB4, 'tbb', 7, 0x20, 'buf[7] - 0x20  → 数据同步类 subcmd'),
    (0x080AE02C, 'tbh', 6, 0x21, 'X - 0x21      → 数据同步子类型'),
    (0x080AE26E, 'tbb', 5, 0x01, 'buf[5] - 1    → cmdID/数据类型'),
    (0x080AEFF0, 'tbh', 4, 0x02, 'buf[0] - 2    → FOTA/其它'),
]


def cstr(data, va):
    off = va - BASE
    if not (0 <= off < len(data)):
        return ''
    end = data.find(b'\x00', off, min(off + 200, len(data)))
    if end < 0:
        return ''
    try:
        return data[off:end].decode('latin1').replace('\r', '').replace('\n', ' ').strip()
    except Exception:
        return ''


def build_dis_index(text):
    """addr -> 该行文本；同时给出有序地址列表，便于取区间。"""
    idx = {}
    order = []
    for line in text.splitlines():
        m = re.match(r'^\s*([0-9a-f]+):\s+(.*)$', line)
        if m:
            a = int(m.group(1), 16)
            idx[a] = m.group(2)
            order.append(a)
    return idx, order


def strings_in_block(data, dis_txt, start, end):
    """取 [start,end) 反汇编区间内所有 PC 相对 ldr 指向的字符串。"""
    found = []
    pat = re.compile(r'^\s*([0-9a-f]+):.*\[pc, #\d+\]\s*@\s*\(?(0x[0-9a-f]+)\)?',
                     re.M)
    for m in pat.finditer(dis_txt):
        a = int(m.group(1), 16)
        if not (start <= a < end):
            continue
        lit = int(m.group(2), 16)
        off = lit - BASE
        if not (0 <= off + 4 <= len(data)):
            continue
        p = struct.unpack_from('<I', data, off)[0]
        s = cstr(data, p)
        if s and len(s) >= 5 and not s.startswith('../../'):
            if s not in found:
                found.append(s)
    return found


def main():
    data = open(FW, 'rb').read()
    dis_txt = open(DIS, encoding='utf-8', errors='ignore').read()
    lines_out = []

    for insn, kind, n, base_cmd, note in TABLES:
        off = insn - BASE + 4          # TBB/TBH 是 4 字节指令，表紧随其后
        step = 1 if kind == 'tbb' else 2
        lines_out.append('=' * 78)
        lines_out.append('跳转表 0x%08X  %s  %d 项  命令字 0x%02X..0x%02X' %
                         (insn, kind.upper(), n, base_cmd, base_cmd + n - 1))
        lines_out.append('  %s' % note)
        lines_out.append('=' * 78)
        targets = []
        for i in range(n):
            raw = data[off + i * step: off + i * step + step]
            v = raw[0] if step == 1 else struct.unpack('<H', raw)[0]
            tgt = insn + 4 + 2 * v
            targets.append(tgt)
            lines_out.append('  cmd 0x%02X : table=%-6s -> 0x%08X' %
                             (base_cmd + i, ('0x%02X' % v) if step == 1 else ('0x%04X' % v), tgt))
        lines_out.append('')
        # 指向同一地址 >=3 次的视为 default/未实现分支，不做字符串关联
        from collections import Counter
        freq = Counter(targets)
        default_tgt = freq.most_common(1)[0][0] if freq and freq.most_common(1)[0][1] >= 3 else None
        # 每个 case 的代码块 = 本目标 → 下一个目标（或 +0x180）
        for i, tgt in enumerate(targets):
            if tgt == default_tgt:
                lines_out.append('  --- cmd 0x%02X  -> default (未实现/忽略) ---' % (base_cmd + i))
                continue
            nxt = min([t for t in targets if t > tgt] + [tgt + 0x180])
            block = '\n'.join(' %x: %s' % (a, dis_txt_lines.get(a, ''))
                              for a in range(tgt, nxt, 2))
            strs = strings_in_block(data, dis_txt, tgt, nxt)
            lines_out.append('  --- cmd 0x%02X  @0x%08X ---' % (base_cmd + i, tgt))
            for s in strs[:6]:
                lines_out.append('       %s' % s[:110])
            if not strs:
                lines_out.append('       (无直接字符串引用)')
        lines_out.append('')

    open(OUT, 'w', encoding='utf-8').write('\n'.join(lines_out) + '\n')
    print('\n'.join(lines_out[:60]))
    print('...\n完整结果 →', OUT)


if __name__ == '__main__':
    # dis_txt_lines 供 main 使用（简化：只用于打印，不为必需）
    dis_txt_lines = {}
    main()
