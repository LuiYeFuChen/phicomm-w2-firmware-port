#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""斐讯 W2 表盘资源 .ob 编解码。

格式（来源：开源项目 reece15/SmartWatch_W2 的 WpanelObject.py，已在本机实测验证）

    偏移 0x00  32 字节   文件名（ASCII，'\0' 结尾，形如 "_a1_bg"）
    偏移 0x20  uint32    宽 w
    偏移 0x24  uint32    高 h
    偏移 0x28  uint32    源矩形 x0（一般 0）
    偏移 0x2C  uint32    源矩形 y0（一般 0）
    偏移 0x30  uint32    源矩形 x1（= w）
    偏移 0x34  uint32    源矩形 y1（= h）
    偏移 0x38  w*h*2     RGB565 像素，逐行、小端
    紧接其后   w*h       alpha 平面，每像素 1 字节
                        （全为 0 表示这张图不带透明通道，此时按不透明处理）

注意：像素区是 **2 字节/像素**，不是 3。w*h*3 是整个载荷长度，
因为后面还跟了一个 alpha 平面 —— 这一点很容易踩坑，
按 RGB888 去读会得到横向三重影的乱图。

用法：
    python ob_tool.py decode <in.ob> [out.png]
    python ob_tool.py encode <in.png> <name> [out.ob]
    python ob_tool.py info   <in.ob>
    python ob_tool.py sheet  <目录> [out.png]      # 目录下所有 .ob 拼对照图
"""
import os
import struct
import sys

from PIL import Image

HEAD_LEN = 0x38


def _rgb565_to_888(v):
    r = ((v >> 11) & 0x1F) * 255 // 31
    g = ((v >> 5) & 0x3F) * 255 // 63
    b = (v & 0x1F) * 255 // 31
    return r, g, b


def _rgb888_to_565(r, g, b):
    return ((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3)


def read_ob(path):
    """返回 (w, h, name, rgb565_bytes, alpha_bytes_or_None, has_alpha)"""
    blob = open(path, 'rb').read()
    if len(blob) < HEAD_LEN:
        raise ValueError('文件太短: %s' % path)

    name = blob[:0x20].split(b'\x00')[0].decode('latin1')
    w, h = struct.unpack_from('<II', blob, 0x20)
    n = w * h
    expect = HEAD_LEN + n * 3
    if len(blob) < HEAD_LEN + n * 2:
        raise ValueError('%s: 尺寸 %dx%d 需要 %d 字节，实际只有 %d'
                         % (path, w, h, HEAD_LEN + n * 2, len(blob)))

    pix = blob[HEAD_LEN:HEAD_LEN + n * 2]
    alpha = blob[HEAD_LEN + n * 2:HEAD_LEN + n * 3]
    has_alpha = len(alpha) >= n and any(alpha)

    if len(blob) != expect:
        sys.stderr.write('警告: %s 长度 %d 与理论 %d 不符\n'
                         % (path, len(blob), expect))
    return w, h, name, pix, (alpha if has_alpha else None), has_alpha


def decode(src, dst=None):
    w, h, name, pix, alpha, has_alpha = read_ob(src)
    im = Image.frombytes('RGBA', (w, h), b'\x00' * (w * h * 4))
    out = bytearray(w * h * 4)

    for i in range(w * h):
        v = pix[i * 2] | (pix[i * 2 + 1] << 8)
        r, g, b = _rgb565_to_888(v)
        o = i * 4
        out[o] = r
        out[o + 1] = g
        out[o + 2] = b
        out[o + 3] = alpha[i] if has_alpha else 255

    im = Image.frombytes('RGBA', (w, h), bytes(out))
    if dst is None:
        dst = os.path.splitext(src)[0] + '.png'
    im.save(dst)
    print('%s -> %s  (%dx%d, alpha=%s)' % (src, dst, w, h, has_alpha))
    return im


def encode(src, name, dst=None):
    im = Image.open(src).convert('RGBA')
    w, h = im.size
    px = im.tobytes()
    pix = bytearray(w * h * 2)
    for i in range(w * h):
        o = i * 4
        v = _rgb888_to_565(px[o], px[o + 1], px[o + 2])
        pix[i * 2] = v & 0xFF
        pix[i * 2 + 1] = v >> 8

    head = bytearray(HEAD_LEN)
    raw = name.encode('latin1')[:0x1F]
    head[:len(raw)] = raw
    struct.pack_into('<II', head, 0x20, w, h)
    struct.pack_into('<II', head, 0x28, 0, 0)
    struct.pack_into('<II', head, 0x30, w, h)

    if dst is None:
        dst = os.path.splitext(src)[0] + '.ob'
    with open(dst, 'wb') as f:
        f.write(head)
        f.write(pix)
        # alpha 全 0 = 不带透明通道
        f.write(b'\x00' * (w * h))
    print('%s -> %s  (%dx%d)' % (src, dst, w, h))


def info(path):
    w, h, name, pix, alpha, has_alpha = read_ob(path)
    print('%-16s %4dx%-4d name=%-12s alpha=%s  bytes=%d'
          % (os.path.basename(path), w, h, name, has_alpha,
             os.path.getsize(path)))


def sheet(folder, dst=None):
    files = sorted(f for f in os.listdir(folder) if f.lower().endswith('.ob'))
    if not files:
        print('目录里没有 .ob')
        return
    tiles = []
    for f in files:
        p = os.path.join(folder, f)
        try:
            im = decode(p, os.path.join(folder, os.path.splitext(f)[0] + '.png'))
        except Exception as e:
            print('跳过', f, e)
            continue
        tiles.append((os.path.splitext(f)[0], im))

    cell, gap = 150, 8
    cols = min(6, len(tiles))
    rows = (len(tiles) + cols - 1) // cols
    from PIL import ImageDraw
    sh = Image.new('RGB', (cols * (cell + gap), rows * (cell + 22)),
                   (24, 24, 26))
    d = ImageDraw.Draw(sh)
    for i, (nm, im) in enumerate(tiles):
        x = (i % cols) * (cell + gap)
        y = (i // cols) * (cell + 22)
        # 有 alpha 的贴到棋盘底上，便于看形状
        bg = Image.new('RGB', im.size, (24, 24, 26))
        bg.paste(im, (0, 0), im)
        sh.paste(bg.resize((cell, cell), Image.LANCZOS), (x, y))
        d.text((x + 2, y + cell + 4), nm[:22], fill=(220, 220, 220))
    if dst is None:
        dst = os.path.join(folder, '_sheet.png')
    sh.save(dst)
    print('对照图 -> %s (%d 张)' % (dst, len(tiles)))


if __name__ == '__main__':
    if len(sys.argv) < 3:
        print(__doc__)
        sys.exit(1)
    cmd = sys.argv[1]
    if cmd == 'decode':
        decode(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
    elif cmd == 'encode':
        encode(sys.argv[2], sys.argv[3],
               sys.argv[4] if len(sys.argv) > 4 else None)
    elif cmd == 'info':
        info(sys.argv[2])
    elif cmd == 'sheet':
        sheet(sys.argv[2], sys.argv[3] if len(sys.argv) > 3 else None)
    else:
        print(__doc__)
