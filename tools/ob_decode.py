#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""ob_decode.py —— 解码斐讯 W2 原厂资源里的 .ob 位图。

实测格式（对 360 个 .ob 文件全部成立）：

    偏移 0x00   56 字节文件头
                  +0x00  char  name[..]   标签，如 "_d2" / "_thumbnail_new_d1"
                  +0x20  uint32 LE  width
                  +0x24  uint32 LE  height
    偏移 0x38   像素数据，RGB565 小端（2 字节/像素），w*h 个像素
    之后        额外 w*(h/2) 个像素的区域，实测全为擦除态/占位，渲染时忽略

用法：
    python tools/ob_decode.py <input.ob> [output.png]
    python tools/ob_decode.py <dir> --all <outdir>

依赖：Pillow（pip install pillow）
"""
import os
import struct
import sys

try:
    from PIL import Image
except ImportError:
    sys.exit("需要 Pillow：python -m pip install pillow")

HEADER_SIZE = 56


def header(path):
    with open(path, "rb") as f:
        h = f.read(HEADER_SIZE)
    if len(h) < HEADER_SIZE:
        return None
    label = h[:20].split(b"\x00")[0].decode("latin-1", "replace")
    w, hgt = struct.unpack_from("<II", h, 0x20)
    return label, w, hgt


def decode(path, out_path):
    """解码第一个图像并保存 PNG，返回 (label, w, h)。"""
    with open(path, "rb") as f:
        blob = f.read()
    info = header(path)
    if not info:
        raise ValueError("文件太短")
    label, w, h = info
    if not (0 < w <= 1024 and 0 < h <= 1024):
        raise ValueError("头部宽高异常: %dx%d" % (w, h))

    need = w * h * 2
    raw = blob[HEADER_SIZE:HEADER_SIZE + need]
    if len(raw) < need:
        raise ValueError("像素数据不足: %d < %d" % (len(raw), need))

    im = Image.frombytes("RGB", (w, h), raw, "raw", "BGR;16")
    # PIL 的 "BGR;16" 对应小端 RGB565，无需手工移位
    im.save(out_path)
    return label, w, h


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)

    src = sys.argv[1]
    if os.path.isdir(src):
        out_dir = sys.argv[3] if len(sys.argv) > 3 else "."
        os.makedirs(out_dir, exist_ok=True)
        ok = bad = 0
        for name in sorted(os.listdir(src)):
            if not name.lower().endswith(".ob"):
                continue
            p = os.path.join(src, name)
            try:
                label, w, h = decode(p, os.path.join(out_dir, name[:-3] + ".png"))
                print("OK   %-34s %-22r %dx%d" % (name, label, w, h))
                ok += 1
            except Exception as e:
                print("FAIL %-34s %s" % (name, e))
                bad += 1
        print("\n完成：成功 %d，失败 %d" % (ok, bad))
        return

    out = sys.argv[2] if len(sys.argv) > 2 else os.path.splitext(src)[0] + ".png"
    label, w, h = decode(src, out)
    print("%s  label=%r  %dx%d  ->  %s" % (src, label, w, h, out))


if __name__ == "__main__":
    main()
