#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
RAM canary 实验：判定「RAM 判据是否被 BROM 清 RAM 污染」。

问题：之前读 RAM 0x10033EA0（startup 的 .data 目的地址）得到全 0，
     据此判断"startup 没执行"。但如果 BROM 每次跳转/复位都会清 RAM，
     那全 0 就毫无意义。

实验：
  1. 用 BROM WRITE32(0xD4) 往 0x10033EA0 写 canary 0xCAFEBABE
  2. 读回确认写进去了
  3. 发 0xD6 (JUMP_BL) 让设备走一遍 bootloader → 应用
  4. 设备回 BROM 后重新读 0x10033EA0

判读：
  · 仍是 0xCAFEBABE → BROM **不清**这块 RAM
        ⇒ startup 的 memcpy 会覆盖它，却还是 canary ⇒ startup 绝对没执行（铁证）
  · 变成别的（0 / bin 内容 / 随机）
        ⇒ 要么 BROM 清了 RAM（判据作废），要么 startup 跑了（看是否等于 bin 内容）

用法：python tools/brom_canary_test.py --port COM7
"""

import argparse
import os
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

from brom_dump import Link, handshake, read32_safe  # noqa: E402

CANARY_ADDR = 0x10033EA0
CANARY_VAL = 0xCAFEBABE
SRC_DATA = 0x08120C34
LEN_DATA = 0x10034908 - 0x10033EA0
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


def write32(lnk, addr, values):
    """BROM WRITE32(0xD4)：addr(4,BE) + cnt(4,BE) + 逐个 val(4,BE)，每步都回显。"""
    ok, got = lnk.echo(bytes([0xD4]), 0.6)
    if not ok:
        return False, "0xD4 未回显（收到 %s）" % (got.hex() if got else "空")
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


def rd_word(lnk, addr):
    d, st, note = read32_safe(lnk, addr, 1)
    if not d or len(d) != 4:
        return None
    return struct.unpack("<I", d)[0]


def main():
    global CANARY_ADDR
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--bin", default="build/w2_firmware.bin")
    ap.add_argument("--wait", type=int, default=40)
    ap.add_argument("--addr", default="0x%08X" % CANARY_ADDR)
    ap.add_argument("--dry", action="store_true", help="只测写能力，不做跳转")
    args = ap.parse_args()

    data = open(args.bin, "rb").read()
    exp = data[SRC_DATA - BASE:SRC_DATA - BASE + LEN_DATA]
    exp_word0 = struct.unpack("<I", exp[:4])[0]
    canary_addr = int(args.addr, 0)
    CANARY_ADDR = canary_addr
    print("canary 地址 = 0x%08X" % canary_addr)

    print("① 获取 BROM 会话")
    lnk = sync_session(args.port, args.wait, "写入前")
    if lnk is None:
        print("拿不到会话")
        return 2

    before = rd_word(lnk, CANARY_ADDR)
    print("② 写入前 0x%08X = %s" % (CANARY_ADDR, "0x%08X" % before if before is not None else "读失败"))

    print("③ 写 canary 0x%08X" % CANARY_VAL)
    ok, note = write32(lnk, CANARY_ADDR, [CANARY_VAL])
    print("   %s  (%s)" % ("已发送" if ok else "失败", note))
    if not ok:
        lnk.close()
        return 1

    time.sleep(0.05)
    after_w = rd_word(lnk, CANARY_ADDR)
    print("④ 写入后 0x%08X = %s" % (CANARY_ADDR,
          "0x%08X" % after_w if after_w is not None else "读失败"))
    if after_w != CANARY_VAL:
        print("   ❌ canary 没写进去，实验无法继续（BROM 写 RAM 在此地址不可用）")
        lnk.close()
        return 1
    print("   ✅ canary 已就位")

    if args.dry:
        print("\n(--dry) 只验证写能力，不跳转。该地址：BROM 可写 ✅")
        lnk.close()
        return 0

    print("⑤ 发 0xD6 触发一次完整启动")
    try:
        lnk.wr(bytes([0xD6]))
        got = lnk.rd(1, 0.6)
        print("   echo: %s" % (got.hex() if got else "(无)"))
        lnk.rd(2, 1.0)
    except Exception as e:
        print("   发送异常 %s（正常，设备已在跳转）" % type(e).__name__)
    try:
        lnk.close()
    except Exception:
        pass

    time.sleep(4.0)

    print("⑥ 回读 canary")
    lnk = sync_session(args.port, args.wait, "跳转后")
    if lnk is None:
        print("拿不到会话")
        return 3
    final = rd_word(lnk, CANARY_ADDR)
    lnk.close()

    print("   0x%08X = %s" % (CANARY_ADDR, "0x%08X" % final if final is not None else "读失败"))
    print("\n" + "=" * 60)
    if final == CANARY_VAL:
        print("结论 A：canary 完好 → BROM 不清这块 RAM")
        print("        startup 的 memcpy 会把这里覆盖成 0x%08X(或后续值)，" % exp_word0)
        print("        它仍是 canary ⇒ **startup 完全没有执行**（铁证）")
    elif final == exp_word0:
        print("结论 B：canary 被换成 bin 的 .data 首字 ⇒ **startup 执行过！**")
        print("        之前读到全 0 是因为上一轮没启动，判据需重新解读")
    else:
        print("结论 C：canary 变成 %s → BROM/别的东西清过这块 RAM" %
              ("0x%08X" % final if final is not None else "未知"))
        print("        ⚠ 之前基于 RAM 的判据全部作废，需要换不依赖 RAM 的观测点")
    return 0


if __name__ == "__main__":
    sys.exit(main())
