#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
BROM 写能力测试（H5）—— 判定"写坏了能不能写回来"。

为什么必须先测：
    READ32(0xD1) 已验证可用，但这只证明"能读"。SPI NOR 要改写必须先擦除，
    BROM 的 WRITE32(0xD4) 写的是内存映射地址，未必会替我们做擦除。
    如果写不进去，任何"刷机"都只会得到半截镜像 —— 那才是真砖。

两项测试（都不碰 bootloader 和应用区）：
    A. RAM 写：0x00200000 写 0x12345678，读回比对
       —— 验证 0xD4 命令本身是否被 BROM 支持、帧格式对不对
    B. flash 写：0x083F0000 写 0xFFFFFFFE，读回比对
       —— 该地址是 SDK 的 EPO 保留区，回读件里**整段是 FF（空白）**，
          即使写入失败或只写进去一半，也不会破坏任何现有数据
          （0xFF -> 0xFE 只清掉最低一位）

协议（与 READ32 同构，已核对 mtkclient preloader.write）：
    发 0xD4 → 回 0xD4
    发 addr(4,BE) → 回 addr
    发 cnt(4,BE)  → 回 cnt
    收 2 字节 status（<=3 视为可继续）
    逐个 dword：发 val(4,BE) → 回 val
    收 2 字节 status2

用法：
    python tools/brom_writetest.py --ram-only     # 只测 RAM，绝对安全
    python tools/brom_writetest.py                # RAM + flash 空白区各测一次
"""

import argparse
import struct
import sys
import time

try:
    import serial
    from serial.tools import list_ports
except ImportError:
    sys.exit("需要 pyserial：python -m pip install pyserial")

HS = bytes([0xA0, 0x0A, 0x50, 0x05])
CMD_READ32 = 0xD1
CMD_WRITE32 = 0xD4
MTK_VID = 0x0E8D
BROM_PID = 0x0003

RAM_ADDR = 0x00200000
RAM_VAL = 0x12345678
FLASH_ADDR = 0x083F0000   # EPO 保留区，回读确认全 FF
FLASH_VAL = 0xFFFFFFFE


class Link:
    def __init__(self, dev, baud=115200):
        self.dev, self.baud, self.s = dev, baud, None

    def open(self):
        self.s = serial.Serial(self.dev, self.baud, timeout=0.05, write_timeout=0.5)
        self.s.reset_input_buffer()
        self.s.reset_output_buffer()

    def close(self):
        try:
            if self.s:
                self.s.close()
        except Exception:
            pass

    def wr(self, b):
        self.s.write(b)

    def rd(self, n, timeout=1.0):
        buf, end = b"", time.time() + timeout
        while len(buf) < n and time.time() < end:
            c = self.s.read(n - len(buf))
            if c:
                buf += c
        return buf

    def echo(self, b, timeout=0.5):
        self.wr(b)
        got = self.rd(len(b), timeout)
        return got == b, got


def handshake(link, tries=3):
    for _ in range(tries):
        link.s.reset_input_buffer()
        i, t0 = 0, time.time()
        while i < len(HS) and time.time() - t0 < 4.0:
            link.wr(bytes([HS[i]]))
            v = link.rd(1, 0.05)
            if v and v[0] == (~HS[i]) & 0xFF:
                i += 1
            else:
                i = 0
        if i == len(HS):
            return True
    return False


def read32(link, addr, dwords=1):
    ok, got = link.echo(bytes([CMD_READ32]))
    if not ok:
        return None, "读命令未回显"
    ok, _ = link.echo(struct.pack(">I", addr))
    if not ok:
        return None, "地址未回显"
    ok, _ = link.echo(struct.pack(">I", dwords))
    if not ok:
        return None, "长度未回显"
    st = link.rd(2, 1.0)
    if len(st) != 2:
        return None, "status 超时"
    data = link.rd(dwords * 4, 3.0)
    if len(data) != dwords * 4:
        return None, "数据不足"
    link.rd(2, 1.0)  # status2
    return b"".join(data[i:i + 4][::-1] for i in range(0, len(data), 4)), None


def write32(link, addr, values):
    """返回 (成功?, 说明)"""
    ok, got = link.echo(bytes([CMD_WRITE32]))
    if not ok:
        return False, "写命令 0xD4 未被回显（收到 %s）→ BROM 不支持裸写" % got.hex()
    ok, _ = link.echo(struct.pack(">I", addr))
    if not ok:
        return False, "地址未回显"
    ok, _ = link.echo(struct.pack(">I", len(values)))
    if not ok:
        return False, "长度未回显"

    st = link.rd(2, 1.0)
    if len(st) != 2:
        return False, "status 超时"
    status = struct.unpack(">H", st)[0]
    if status > 3:
        return False, "status=%d，命令被拒绝" % status

    for v in values:
        ok, _ = link.echo(struct.pack(">I", v))
        if not ok:
            return False, "数据回显失败（值 0x%08X）" % v

    st2 = link.rd(2, 1.0)
    status2 = struct.unpack(">H", st2)[0] if len(st2) == 2 else None
    if status2 is None:
        return False, "status2 超时"
    if status2 > 0xFF:
        return False, "status2=%s，写入失败" % status2
    return True, "status=%d status2=%s" % (status, status2)


def find_port(baseline, seconds):
    end = time.time() + seconds
    last = 0.0
    while time.time() < end:
        ports = list(list_ports.comports())
        for p in ports:
            if p.vid == MTK_VID and p.pid == BROM_PID:
                return p
        for p in ports:
            if p.device not in baseline:
                return p
        if time.time() - last > 5:
            print("  ... 等待新串口（剩余 %d 秒）" % int(end - time.time()))
            last = time.time()
        time.sleep(0.15)
    return None


def test_one(link, name, addr, val, expect_before=None):
    print("\n--- %s @ 0x%08X ---" % (name, addr))
    before, err = read32(link, addr, 1)
    if before is None:
        print("  写入前读取失败：%s" % err)
        return False
    b = struct.unpack("<I", before)[0]
    print("  写入前 = 0x%08X" % b)
    if expect_before is not None and b != expect_before:
        print("  警告：与预期 0x%08X 不符（可能已被写过）" % expect_before)

    ok, note = write32(link, addr, [val])
    print("  写入 0x%08X → %s  (%s)" % (val, "已发送" if ok else "失败", note))
    if not ok:
        return False

    time.sleep(0.05)
    after, err = read32(link, addr, 1)
    if after is None:
        print("  写入后读取失败：%s" % err)
        return False
    a = struct.unpack("<I", after)[0]
    print("  写入后 = 0x%08X" % a)
    if a == val:
        print("  ✅ 一致")
        return True
    print("  ❌ 不一致 —— 写入没有真正生效")
    return False


def main():
    ap = argparse.ArgumentParser(description="BROM 写能力测试（只碰 RAM 和空白保留区）")
    ap.add_argument("--port")
    ap.add_argument("--seconds", type=int, default=600)
    ap.add_argument("--ram-only", action="store_true", help="只测 RAM，不碰 flash")
    args = ap.parse_args()

    if args.port:
        dev = args.port
    else:
        base = {p.device for p in list_ports.comports()}
        print("已记录 %d 个现有串口，等待新设备……（请现在插线）" % len(base))
        p = find_port(base, args.seconds)
        if not p:
            print("超时")
            return 2
        dev = p.device
        print("发现 %s (%04X:%04X)" % (dev, p.vid or 0, p.pid or 0))

    link = Link(dev)
    link.open()
    print("握手……")
    if not handshake(link):
        print("握手失败 ❌")
        link.close()
        return 1
    print("握手成功 ✅")
    time.sleep(0.05)
    link.s.reset_input_buffer()

    results = {}
    results["RAM 写"] = test_one(link, "RAM 写测试", RAM_ADDR, RAM_VAL)

    if not args.ram_only:
        if results["RAM 写"]:
            results["flash 写"] = test_one(link, "flash 空白区写测试", FLASH_ADDR, FLASH_VAL,
                                           expect_before=0xFFFFFFFF)
        else:
            print("\nRAM 都写不进去，跳过 flash 测试（避免无意义的写入尝试）")
            results["flash 写"] = None

    print("\n=== 结论 ===")
    for k, v in results.items():
        print("  %-10s %s" % (k, "✅ 通过" if v else ("⏭ 跳过" if v is None else "❌ 失败")))
    link.close()
    return 0 if all(v for v in results.values() if v is not None) else 1


if __name__ == "__main__":
    sys.exit(main())
