#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
触发一次完整启动（BROM 0xD6 → bootloader → 应用），再回读 RAM 判据。

为什么需要它：
  设备停在 BROM 时从不启动，此时读 RAM 得到的"全 0"毫无意义（RAM 可能从未被写过）。
  必须先用 0xD6 让设备真正走一遍 bootloader→应用，再读 RAM 才有判据价值。

判据（见 brom_boot_canary.py 文件头）：
  · 0x10033EA0 == bin[0x110C34..]  → startup 的 memcpy 执行过 → 死点在 main 之前/之中
  · w2_dbg_slot magic==WBDG         → 进过 w2_app_main
  · 两者都无                        → 应用压根没被跳转执行

用法：
  python tools/brom_boot_probe.py --port COM7
"""

import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, handshake, read32_safe  # noqa: E402

SRC_DATA = 0x08120C34
# ★ 关键：VRAM(0x10000000 段) 是 RAM(0x00000000 段) 的前 4MB 别名。
#   应用逻辑地址 0x10033EA0 对应的物理地址就是 0x00033EA0，BROM 读这个才有效；
#   直接读 0x10033EA0 会返回恒 0（BROM 不解码该窗口）。
DST_DATA = 0x00033EA0
LEN_DATA = 0x10034908 - 0x10033EA0
SLOT_ADDR = 0x00098C0C      # = 逻辑 0x10098C0C 的物理别名
SLOT_ADDR = 0x00098C0C
SLOT_MAGIC = 0x57424447
DONE_MAGIC = 0xD0DE0001

BASE = 0x08010000


def sync_session(port, wait, label):
    """拿一个可用 BROM 会话：先直读探测，不行再握手。"""
    deadline = time.time() + wait
    while time.time() < deadline:
        lnk = Link(port)
        try:
            if not lnk.open_retry(tries=8):
                time.sleep(0.3)
                continue
            lnk.s.reset_input_buffer()
            d, st, note = read32_safe(lnk, BASE, 1)
            if d:
                print("  [%s] 会话已握手" % label)
                return lnk
            lnk.close()
            lnk = Link(port)
            if lnk.open_retry(tries=8) and handshake(lnk):
                print("  [%s] 握手成功" % label)
                return lnk
            lnk.close()
        except Exception as e:
            print("  [%s] 异常 %s" % (label, type(e).__name__))
            try:
                lnk.close()
            except Exception:
                pass
        time.sleep(0.3)
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--bin", default="build/w2_firmware.bin")
    ap.add_argument("--wait", type=int, default=40)
    args = ap.parse_args()

    data = open(args.bin, "rb").read()
    exp_off = SRC_DATA - 0x08010000
    expect = data[exp_off:exp_off + LEN_DATA]

    # ---- 1. 拿会话，发 0xD6 触发启动 ----
    print("① 获取 BROM 会话")
    lnk = sync_session(args.port, args.wait, "跳转前")
    if lnk is None:
        print("拿不到会话")
        return 2

    print("② 发送 0xD6 (JUMP_BL) 触发一次完整启动")
    try:
        lnk.wr(bytes([0xD6]))
        got = lnk.rd(1, 0.6)
        print("   echo: %s" % (got.hex() if got else "(无)"))
        st = lnk.rd(2, 1.0)
        if len(st) == 2:
            print("   status: 0x%04X" % struct.unpack(">H", st)[0])
    except Exception as e:
        print("   发送异常 %s（设备已在跳转途中，正常）" % type(e).__name__)
    try:
        lnk.close()
    except Exception:
        pass

    print("③ 等待设备启动并回到 BROM（约 4 秒）")
    time.sleep(4.0)

    # ---- 2. 重新拿会话，读判据 ----
    print("④ 回读 RAM 判据")
    lnk = sync_session(args.port, args.wait, "跳转后")
    if lnk is None:
        print("跳转后拿不到会话（设备可能停在应用里/进不了 BROM）")
        return 3

    got, st, note = read32_safe(lnk, DST_DATA, LEN_DATA // 4, echo_timeout=1.0)
    startup_ran = False
    if not got or len(got) != LEN_DATA:
        print("[.data] 读失败: %s" % note)
    else:
        diff = sum(1 for i in range(LEN_DATA) if got[i] != expect[i])
        print("[.data] RAM 0x%08X vs flash 0x%08X  不同字节 %d/%d"
              % (DST_DATA, SRC_DATA, diff, LEN_DATA))
        print("        RAM: %s" % got[:32].hex())
        print("        bin: %s" % expect[:32].hex())
        if diff == 0:
            startup_ran = True
            print("        → ✅ startup 的 memcpy 执行过")
        elif all(b == 0 for b in got):
            print("        → ❌ 全 0：startup 没跑到 memcpy")
        elif all(b == 0xFF for b in got):
            print("        → ❌ 全 FF：擦写态，startup 没跑到 memcpy")
        else:
            print("        → ⚠ 有非零数据但不匹配：疑似执行过但被改/部分执行")

    sl, st2, note2 = read32_safe(lnk, SLOT_ADDR, 4, echo_timeout=1.0)
    if sl and len(sl) == 16:
        v = struct.unpack("<4I", sl)
        print("[slot] = %s" % " ".join("0x%08X" % x for x in v))
        if v[0] == SLOT_MAGIC:
            print("        → ✅ 进过 w2_app_main，stage=%d%s"
                  % (v[1], " (boot 全程完成)" if v[1] == DONE_MAGIC else ""))
        else:
            print("        → magic 不是 WBDG")
    else:
        print("[slot] 读失败: %s" % note2)

    lnk.close()

    print("\n" + "=" * 58)
    if startup_ran:
        print("结论：startup 执行过 → 应用代码确实在跑，死点在 startup 之后")
    else:
        print("结论：startup 没执行 → 从 0x08010000 起的第一批指令都没跑成")
    return 0


if __name__ == "__main__":
    sys.exit(main())
