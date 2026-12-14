#!/usr/bin/env python3
"""w2_hub_blk_write() 帧构造的离线仿真与测试向量生成器。

用途：真机跑 HUBDL 前，先用本工具生成已知图案的 BLKW16 期望值；
真机 HUB? 输出的 BLKW16 前 16 字节应逐字节一致，否则说明块写重排
或 SPI 发送路径有问题，可在不刷镜像的情况下先定位传输层。

算法来源：hal/drivers/w2_hub.c:205-246（0x080223F2-0x08022452 逐字节复刻）。
本脚本只做纯 Python 计算，不访问硬件、不修改任何文件。

用法：
    python tools/w2_hub_blkvec.py                 # 打印全部测试向量
    python tools/w2_hub_blkvec.py --selftest      # 手工核对已知期望值
"""

import argparse


def build_blk_write_frame(addr, buf):
    """复刻 w2_hub_blk_write() 的帧构造，返回 (发送帧 bytes, send_len)。"""
    if not buf or len(buf) > 256:
        raise ValueError("len must be 1..256")

    tx = bytearray([0xFF] * 0x200)
    tx[0] = 0x05
    tx[1] = (addr >> 24) & 0xFF
    tx[2] = (addr >> 16) & 0xFF
    tx[3] = (addr >> 8) & 0xFF
    tx[4] = addr & 0xFF
    tx[5:5 + len(buf)] = buf

    n = len(buf)
    # 满 8 字节块：buf[i+7-j] 倒序写入（w2_hub.c:223-229）
    i = 0
    while i + 8 < n:
        for j in range(8):
            tx[5 + i + j] = buf[i + 7 - j]
        i += 8
    # 尾部不足一块：tx[5+i+7-j] = buf[i+j]（w2_hub.c:231-233）
    for j in range(n - i):
        tx[5 + i + 7 - j] = buf[i + j]

    send_len = n + 6 + (n & 7)  # w2_hub.c:236
    return bytes(tx[:send_len]), send_len


def hexstr(b):
    return " ".join("%02X" % x for x in b)


def emit_vectors():
    addr = 0x40000400
    cases = [
        ("递增 00..FF (256B)", bytes(range(256))),
        ("全 AA (256B)", b"\xAA" * 256),
        ("全 55 (256B)", b"\x55" * 256),
        ("短块 13B", bytes(range(0x10, 0x10 + 13))),
    ]
    for name, buf in cases:
        frame, send_len = build_blk_write_frame(addr, buf)
        print("[%s] addr=0x%08X len=%d send_len=%d" % (name, addr, len(buf), send_len))
        print("  BLKW16 (帧前 16B, 真机 HUB? 应逐字节一致):")
        print("  %s" % hexstr(frame[:16]))
        print("  帧尾 8B: %s" % hexstr(frame[-8:]))
        print()


def selftest():
    # 手工核对：递增图案首块 buf[0..7]=00..07 → 倒序 07 06 05 04 03 02 01 00
    frame, sl = build_blk_write_frame(0x40000400, bytes(range(256)))
    expect_head = "05 40 00 04 00 07 06 05 04 03 02 01 00 0F 0E 0D"
    assert hexstr(frame[:16]) == expect_head, (hexstr(frame[:16]), expect_head)
    assert sl == 262, sl

    # 尾部：i=248, buf[248..255]=F8..FF → tx[260..253] = F8..FF
    # 故帧[253..260] 反序为 FF FE FD FC FB FA F9 F8
    assert hexstr(frame[253:261]) == "FF FE FD FC FB FA F9 F8", hexstr(frame[253:261])

    # 短块 13B：i=8 退出循环；尾部 j=0..4 → tx[5+8+7-j]=buf[8+j]
    # 即 tx[20..16] = buf[8..12] = 18 19 1A 1B 1C（倒序落入 16..20）
    f13, sl13 = build_blk_write_frame(0x40080000, bytes(range(0x10, 0x1D)))
    assert sl13 == 13 + 6 + 5, sl13
    assert hexstr(f13[5:13]) == "17 16 15 14 13 12 11 10", hexstr(f13[5:13])
    assert hexstr(f13[16:21]) == "1C 1B 1A 19 18", hexstr(f13[16:21])

    print("selftest PASS (4 checks)")
    return 0


def main():
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--selftest", action="store_true", help="核对已知期望值")
    args = ap.parse_args()
    if args.selftest:
        return selftest()
    emit_vectors()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
