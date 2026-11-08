#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把官方 .ob 指针图转成 LVGL 的 CF_TRUE_COLOR_ALPHA 内联数组。

为什么单独一个工具、为什么不做 RLE：
    指针图很小（最大 20x138），三张加起来 17.5 KB，压缩收益有限，
    而指针**每秒钟都要被旋转重绘**，解码开销反而变成热点。
    直接内联成 LVGL 能识别的原始像素，让它直接读 const 数据，最快也最简单。

LVGL 8 的 CF_TRUE_COLOR_ALPHA 在 LV_COLOR_DEPTH=16 时的布局：
    每像素 3 字节 = [color_lo][color_hi][alpha]
    color 是原生 RGB565 小端（本工程 LV_COLOR_16_SWAP=0）
    alpha 0=全透明 255=不透明

.ob 的 alpha 平面语义（见 tools/ob_tool.py）：
    整块全 0 表示"这张图不带透明通道"，此时按不透明处理；
    一旦有任何非 0 字节，整块就按真实 alpha 使用。

用法：
    python tools/ob2c_alpha.py out.c name1=file1.ob name2=file2.ob ...
生成：
    static const unsigned char <name>_px[]   像素数据
    const w2_hand_asset_t w2_hands[]         资源表
    const unsigned int w2_hand_count
"""
import os
import struct
import sys

HEAD_LEN = 0x38


def load_ob(path):
    blob = open(path, 'rb').read()
    w, h = struct.unpack_from('<II', blob, 0x20)
    n = w * h
    pix = blob[HEAD_LEN:HEAD_LEN + n * 2]
    alpha = blob[HEAD_LEN + n * 2:HEAD_LEN + n * 3]
    if len(pix) != n * 2:
        raise ValueError('%s: 像素数据不足 (%d < %d)' % (path, len(pix), n * 2))

    has_alpha = len(alpha) >= n and any(alpha)
    if not has_alpha:
        alpha = b'\xff' * n

    out = bytearray(n * 3)
    for i in range(n):
        o = i * 3
        out[o] = pix[i * 2]          # color_lo
        out[o + 1] = pix[i * 2 + 1]  # color_hi
        out[o + 2] = alpha[i]
    return w, h, bytes(out), has_alpha


def emit_array(f, name, data):
    f.write('static const unsigned char %s[%d] = {\n' % (name, len(data)))
    for i in range(0, len(data), 16):
        f.write('    ' + ','.join('0x%02x' % b for b in data[i:i + 16]) + ',\n')
    f.write('};\n\n')


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1

    out_path = sys.argv[1]
    entries = []
    arrays = []

    for spec in sys.argv[2:]:
        if '=' not in spec:
            print('参数要写成 name=file.ob：%s' % spec)
            return 2
        name, path = spec.split('=', 1)
        w, h, data, has_alpha = load_ob(path)
        arr = '%s_px' % name
        arrays.append((arr, data))
        entries.append((name, w, h, arr, len(data)))
        print('%-14s %3dx%-3d %6d 字节  alpha=%s'
              % (name, w, h, len(data), 'yes' if has_alpha else 'no'))

    total = sum(e[4] for e in entries)
    print('合计 %d 字节 (%.1f KB)' % (total, total / 1024.0))

    with open(out_path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('/*\n'
                ' * 官方指针资源（自动生成，勿手改）\n'
                ' * 生成命令见 tools/ob2c_alpha.py\n'
                ' * 格式：LV_IMG_CF_TRUE_COLOR_ALPHA，每像素 [color_lo][color_hi][alpha]\n'
                ' * 数据来源：原厂数据分区 wpanel/ 下的 a*_h/_m/_s.ob\n'
                ' */\n')
        f.write('#include "w2_hands.h"\n\n')

        for arr, data in arrays:
            emit_array(f, arr, data)

        f.write('const w2_hand_asset_t w2_hands[] = {\n')
        for name, w, h, arr, ln in entries:
            f.write('    { "%s", %d, %d, %s },\n' % (name, w, h, arr))
        f.write('};\n\n')
        f.write('const unsigned int w2_hand_count = %d;\n' % len(entries))

    print('-> %s' % out_path)
    return 0


if __name__ == '__main__':
    sys.exit(main())
