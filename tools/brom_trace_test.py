#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
清 RAM 足迹 → 触发一次启动 → 看足迹是否重现。

用来回答"RAM 里的日志到底是旧残留，还是这次启动产生的"。

做法：
  1. 用 BROM WRITE32 把 0x1618 起 0x100 字节清零（该区是应用打印 [i2c] 日志的地方）
  2. 读回确认已清零
  3. 发 0xD6 触发启动
  4. 回读同一区域
       · 又出现 "[i2c]" → 这次启动真的跑到 w2_i2c_init → 0xD6 能驱动应用
       · 仍全 0        → 0xD6 只是复位，应用没跑（旧日志是刷机后残留）

用法：python tools/brom_trace_test.py --port COM7
"""

import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, handshake, read32_safe  # noqa: E402

TRACE_ADDR = 0x00001618
TRACE_LEN = 0x100
BASE = 0x08010000


def sync_session(port, wait, label):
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


def write32_multi(lnk, addr, values):
    ok, got = lnk.echo(bytes([0xD4]), 0.6)
    if not ok:
        return False, "0xD4 未回显"
    ok, _ = lnk.echo(struct.pack(">I", addr), 0.6)
    if not ok:
        return False, "地址未回显"
    ok, _ = lnk.echo(struct.pack(">I", len(values)), 0.6)
    if not ok:
        return False, "长度未回显"
    st = lnk.rd(2, 1.0)
    if len(st) != 2:
        return False, "status 超时"
    status = struct.unpack(">H", st)[0]
    if status > 3:
        return False, "status=%d 被拒绝" % status
    for v in values:
        ok, _ = lnk.echo(struct.pack(">I", v), 0.6)
        if not ok:
            return False, "数据 0x%08X 未回显" % v
    st2 = lnk.rd(2, 1.0)
    status2 = struct.unpack(">H", st2)[0] if len(st2) == 2 else None
    return True, "status=%d status2=%s" % (status, status2)


def show(tag, buf):
    if not buf:
        print("  %s 读取失败" % tag)
        return
    printable = sum(1 for b in buf if 0x20 <= b <= 0x7E or b in (0x0D, 0x0A))
    txt = buf.decode("ascii", "replace").replace("\r", "\\r").replace("\n", "\\n")
    print("  %s  可打印 %d/%d" % (tag, printable, len(buf)))
    print("        %s" % txt[:160])


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--wait", type=int, default=40)
    args = ap.parse_args()

    print("① 获取会话，读当前足迹")
    lnk = sync_session(args.port, args.wait, "清零前")
    if lnk is None:
        return 2
    cur, st, note = read32_safe(lnk, TRACE_ADDR, TRACE_LEN // 4)
    show("足迹", cur)

    print("② 清零 0x%08X 起 0x%X 字节" % (TRACE_ADDR, TRACE_LEN))
    zeros = [0] * (TRACE_LEN // 4)
    ok, note = write32_multi(lnk, TRACE_ADDR, zeros)
    print("   %s (%s)" % ("已发送" if ok else "失败", note))
    if not ok:
        lnk.close()
        return 1

    time.sleep(0.05)
    chk, _, _ = read32_safe(lnk, TRACE_ADDR, TRACE_LEN // 4)
    nz = sum(1 for b in (chk or b""))
    print("③ 清零后复查：非零字节 %d" % nz)
    if nz != 0:
        print("   ⚠ 清零不完全，结果判读时要小心")
        show("清零后", chk)

    print("④ 发 0xD6 触发启动")
    try:
        lnk.wr(bytes([0xD6]))
        print("   echo: %s" % (lnk.rd(1, 0.6).hex() or "(无)"))
        lnk.rd(2, 1.0)
    except Exception as e:
        print("   发送异常 %s（正常）" % type(e).__name__)
    try:
        lnk.close()
    except Exception:
        pass

    time.sleep(4.0)

    print("⑤ 回读足迹")
    lnk = sync_session(args.port, args.wait, "跳转后")
    if lnk is None:
        print("   拿不到会话")
        return 3
    after, _, _ = read32_safe(lnk, TRACE_ADDR, TRACE_LEN // 4)
    lnk.close()
    show("足迹", after)

    print("\n" + "=" * 60)
    txt = (after or b"").decode("ascii", "replace")
    if "i2c" in txt:
        print("结论 A：清掉的日志又出现了 → **0xD6 确实驱动应用跑到了 w2_i2c_init**")
        print("        应用是活的，且本次启动跑到了 I2C 之后才出问题")
    elif after and any(after):
        print("结论 B：出现新数据但不是 i2c 日志 → 应用跑过，但没到 I2C 打印点")
        print("        需要重跑 brom_ram_logs.py 看完整足迹")
    else:
        print("结论 C：仍是全 0 → 0xD6 只是复位，应用根本没执行")
        print("        之前看到的 i2c 日志是更早（刷机后自动跳转）留下的残留")
    return 0


if __name__ == "__main__":
    sys.exit(main())
