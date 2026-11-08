#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""把官方 .ob 表盘资源打包成 C 数组（RLE 压缩），供固件直接使用。

为什么用 RLE：一张 320x320 的 RGB565 背景是 200 KB 原始数据。
官方表盘大多是纯黑底 + 少量元素，RLE 后 24~50 KB，13 张全塞进固件
也只占约 700 KB，而 ROM 有 3904 KB 可用。

编码格式（与 apps/watchface/w2_faces.c 里的解码器一一对应）：
    每个 run：  [count:1B][rgb565_lo:1B][rgb565_hi:1B]
    count ∈ 1..255，按像素计，顺序遍历（逐行，从左到右，从上到下）。

用法：
    python tools/ob2c.py out.c  face1.ob face2.ob ...
生成的文件包含：
    const w2_face_asset_t w2_faces[]   资源表
    const unsigned int w2_face_count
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
    if len(pix) != n * 2:
        raise ValueError('%s: 数据不足 (%d < %d)' % (path, len(pix), n * 2))
    return w, h, pix


def rle(pix, maxrun=255):
    out = bytearray()
    i = 0
    n = len(pix)
    while i < n:
        v = pix[i:i + 2]
        run = 1
        while (run < maxrun and i + (run + 1) * 2 <= n
               and pix[i + run * 2:i + run * 2 + 2] == v):
            run += 1
        out.append(run)
        out += v
        i += run * 2
    return bytes(out)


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
    srcs = sys.argv[2:]

    entries = []
    arrays = []
    for idx, p in enumerate(srcs):
        name = os.path.splitext(os.path.basename(p))[0]
        w, h, pix = load_ob(p)
        comp = rle(pix)
        arr = 'face_%02d_%s' % (idx, ''.join(c if c.isalnum() else '_' for c in name))
        arrays.append((arr, comp))
        entries.append((name, w, h, arr, len(comp)))
        print('%-10s %3dx%-3d raw %7d -> rle %7d (%.1f%%)'
              % (name, w, h, w * h * 2, len(comp), 100.0 * len(comp) / (w * h * 2)))

    total = sum(e[4] for e in entries)
    print('合计 RLE %d 字节 (%.0f KB)' % (total, total / 1024.0))

    with open(out_path, 'w', encoding='utf-8', newline='\n') as f:
        f.write('/*\n'
                ' * 官方表盘资源（自动生成，勿手改）\n'
                ' * 生成命令见 tools/ob2c.py\n'
                ' * 数据来源：原厂数据分区 wpanel/ 与 clockstyle/ 下的 .ob 文件\n'
                ' * 格式：RGB565 小端，RLE 编码（[count][lo][hi]）\n'
                ' */\n')
        f.write('#include "w2_faces.h"\n\n')

        for arr, comp in arrays:
            emit_array(f, arr, comp)

        f.write('const w2_face_asset_t w2_faces[] = {\n')
        for name, w, h, arr, ln in entries:
            f.write('    { "%s", %d, %d, %s, %d },\n' % (name, w, h, arr, ln))
        f.write('};\n\n')
        f.write('const unsigned int w2_face_count = %d;\n' % len(entries))

    print('-> %s' % out_path)
    return 0


if __name__ == '__main__':
    sys.exit(main())
