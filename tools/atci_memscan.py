#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
稳健读取原厂 ATCI 内存（每条 AT+MEM=dump 都等 OK/ERROR 才发下一条）。

背景：一次发 8192 字节会让 ATCI 内部队列卡死，报
  "ERROR drop this cmd, need wait the response of previous AT cmd"
且必须冷启动才能恢复。本工具用小分块 + 严格同步规避。

用法：
  python tools/atci_memscan.py --scan 0x100A76EC 0x8000 --out ram.json
  python tools/atci_memscan.py --one 0x100A76EC 256
"""
import argparse
import json
import re
import sys
import time

sys.path.insert(0, __file__.rsplit("\\", 1)[0].rsplit("/", 1)[0])
from atci_probe import open_port, find_ports  # noqa: E402

CHUNK = 256          # 单次最大 8448，但 256 最稳
LINE = re.compile(r"0x([0-9a-fA-F]{8}):\s+((?:[0-9a-fA-F]{8}\s*)+)")

# 在官方 RAM 里值得找的特征值（都是 32 位字，小端按字面出现）
PATTERNS = {
    "lcd_cmd_window": "A0450F80",
    "lcd_data_window": "A0450F90",
    "dsi_base": "A04A0000",
    "lcd_base": "A0450000",
    "mipitx_base": "A2090000",
    "mmsys_base": "A0480000",
    "init_soft_reset": "00010500",
    "init_pixel_fmt": "063A1500",
    "init_mem_write": "002C3902",
    "init_display_on": "00290500",
    "te_bta_cmd": "002C3909",
    "backlight_duty": "00000050",
}


def dump(s, addr, length=CHUNK, timeout=3.0):
    """返回 (words dict, raw)。严格等到 OK/ERROR 或超时。"""
    s.reset_input_buffer()
    s.write(("AT+MEM=dump,0x%X,%d\r" % (addr, length)).encode())
    buf = b""
    t0 = time.time()
    while time.time() - t0 < timeout:
        ch = s.read(4096)
        if ch:
            buf += ch
            if b"OK\r\n" in buf or b"ERROR\r\n" in buf:
                break
        else:
            time.sleep(0.02)
    txt = buf.decode("utf-8", "replace")
    words = {}
    for m in LINE.finditer(txt):
        line_addr = int(m.group(1), 16)
        for i, w in enumerate(m.group(2).split()):
            words[line_addr + i * 4] = int(w, 16)
    return words, txt


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port")
    ap.add_argument("--scan", nargs=2, metavar=("START", "LENGTH"))
    ap.add_argument("--one", nargs=2, metavar=("ADDR", "LEN"))
    ap.add_argument("--out", default="docs/atci_官方RAM扫描.json")
    a = ap.parse_args()

    port = a.port or (find_ports() or ["COM5"])[0]
    s = open_port(port, 115200)
    if s is None:
        print("打不开", port)
        return 1
    print("端口 %s，AT+MEM 小分块扫描（%d B/块，严格同步）" % (port, CHUNK), flush=True)

    if a.one:
        addr, ln = int(a.one[0], 16), int(a.one[1], 0)
        w, raw = dump(s, addr, ln)
        print(raw[:3000])
        s.close()
        return 0

    start, length = int(a.scan[0], 16), int(a.scan[1], 0)
    all_words, hits, failed = {}, {}, []
    total = (length + CHUNK - 1) // CHUNK
    for i in range(total):
        addr = start + i * CHUNK
        w, raw = dump(s, addr, CHUNK)
        if not w:
            failed.append("0x%08X" % addr)
            if len(failed) >= 3:
                print("连续 3 块失败，提前停止以免卡死 ATCI", flush=True)
                break
            continue
        all_words.update(w)
        for k, v in w.items():
            hx = "%08X" % v
            for name, pat in PATTERNS.items():
                if hx == pat:
                    hits.setdefault(name, []).append((("0x%08X" % k), hx))
        if (i + 1) % 16 == 0:
            print("  %d/%d 块，已收 %d 字，命中 %d 类" %
                  (i + 1, total, len(all_words), len(hits)), flush=True)
    s.close()

    print("\n=== 特征值命中 ===")
    for name, lst in hits.items():
        print("  %-20s %s" % (name, lst[:8]))
    if not hits:
        print("  未命中（这些常量可能只在 flash 里，RAM 无运行时副本）")
    if failed:
        print("\n失败块:", failed[:10])

    with open(a.out, "w", encoding="utf-8") as f:
        json.dump({"start": "0x%08X" % start, "length": length,
                   "chunk": CHUNK, "time": time.ctime(),
                   "words": {"0x%08X" % k: "0x%08X" % v
                             for k, v in sorted(all_words.items())},
                   "hits": hits, "failed": failed},
                  f, ensure_ascii=False, indent=2)
    print("\n已保存:", a.out)
    return 0


if __name__ == "__main__":
    sys.exit(main())
