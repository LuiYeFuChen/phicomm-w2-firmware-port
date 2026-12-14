#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
让停在 BROM 下载模式的设备跳出去、走正常启动（bootloader → 应用）。

背景：MTK BROM 在 USB 插入时会停在 USB 下载模式等命令。若主机一直保持连接，
BROM 可能不主动超时跳转，设备就一直不启动 —— 表现是"只有 0E8D:0003、
RAM 全 0、看起来像固件崩了"，其实根本没跑过。

命令：0xD6 = JUMP_BL。BOOT_CTRL 类命令的一般格式：
    发 1 字节 cmd → 收 echo(cmd) → 收 2 字节 status → 可选 4 字节参数
本脚本按"echo + status"最小形式尝试，另提供 0xD5(JUMP_DA, 带地址) 变体。

用法：
  python tools/brom_jump.py --port COM7 --cmd 0xD6
  python tools/brom_jump.py --port COM7 --cmd 0xD5 --addr 0x08010000
"""

import argparse
import struct
import sys

from brom_dump import Link


def send_cmd(lnk, cmd, arg=None, echo_timeout=0.6):
    lnk.wr(bytes([cmd]))
    got = lnk.rd(1, echo_timeout)
    print("  命令 0x%02X echo: %s" % (cmd, got.hex() if got else "(无)"))
    if not got or got[0] != cmd:
        return False, "命令未被回显"

    if arg is not None:
        lnk.wr(struct.pack(">I", arg))
        got = lnk.rd(4, echo_timeout)
        print("  参数 0x%08X echo: %s" % (arg, got.hex() if got else "(无)"))
        if len(got) != 4:
            return False, "参数未被回显"

    st = lnk.rd(2, 1.0)
    if len(st) == 2:
        print("  status = 0x%04X" % struct.unpack(">H", st)[0])
    else:
        print("  status 未收到（可能已跳转/复位，这是正常现象）")
    return True, "ok"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", default="COM7")
    ap.add_argument("--cmd", default="0xD6")
    ap.add_argument("--addr", default="")
    args = ap.parse_args()

    cmd = int(args.cmd, 0)
    arg = int(args.addr, 0) if args.addr else None

    lnk = Link(args.port)
    if not lnk.open_retry(tries=8):
        print("端口打不开")
        return 2
    lnk.s.reset_input_buffer()
    # DTR/RTS 保持关（与项目其它 CDC 工具一致，避免被当复位脉冲）
    try:
        lnk.s.setDTR(False)
        lnk.s.setRTS(False)
    except Exception:
        pass

    print("发送命令 0x%02X%s" % (cmd, (" 参数 0x%08X" % arg) if arg is not None else ""))
    ok, note = send_cmd(lnk, cmd, arg)
    print("结果: %s" % note)
    lnk.close()
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
