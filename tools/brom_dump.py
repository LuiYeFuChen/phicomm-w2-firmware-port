#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
BROM 只读回读器（读 flash，不写）。

协议依据（已核对 mtkclient 源码）：
  - 握手：串口上依次发 A0 0A 50 05，每字节收按位取反（5F F5 AF FA）
  - 命令帧：Echo 式 —— 发什么，设备原样回什么，回不上就说明命令不被支持
  - READ32 = 0xD1，参数为 4 字节大端地址 + 4 字节大端 dword 数
      发 0xD1 → 回 0xD1
      发 addr(4) → 回 addr(4)
      发 cnt(4)  → 回 cnt(4)
      收 2 字节 status
      收 4*cnt 字节数据（每个 32 位字是大端，需翻转成小端）
      收 2 字节 status2
  - 其余用到的值：READ16=0xD0，WRITE32=0xD4（本脚本不发）

安全边界：本脚本只会发 0xD1（读），不会发 0xD2/0xD4（写）、0xD5/0xD6（跳转）。
即使参数写错，也只可能读到错误数据或让设备复位，不会改动 flash。

用法：
  python tools/brom_dump.py --peek                  # 只读 8 个字，验证命令是否被支持
  python tools/brom_dump.py                         # 读 0x08000000 起 64KB（bootloader）
  python tools/brom_dump.py --start 0x08010000 --len 0x40000 --out _dumps/app.bin
"""

import argparse
import os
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
MTK_VID = 0x0E8D
BROM_PID = 0x0003


# ---------------- 基础收发 ----------------
class Link:
    def __init__(self, dev, baud=115200):
        self.dev = dev
        self.baud = baud
        self.s = None

    def open(self):
        self.s = serial.Serial(self.dev, self.baud, timeout=0.05, write_timeout=0.5)
        self.s.reset_input_buffer()
        self.s.reset_output_buffer()

    def open_retry(self, tries=8, delay=0.15):
        """端口刚枚举出来时 Windows 上可能还不可用，OSError(22) 很常见，重试即可。"""
        for i in range(tries):
            try:
                self.open()
                return True
            except Exception:
                self.close()
                if i == tries - 1:
                    return False
                time.sleep(delay)
        return False

    def close(self):
        try:
            if self.s:
                self.s.close()
        except Exception:
            pass
        self.s = None

    def wr(self, b):
        self.s.write(b)

    def rd(self, n, timeout=1.0):
        buf = b""
        end = time.time() + timeout
        while len(buf) < n and time.time() < end:
            chunk = self.s.read(n - len(buf))
            if chunk:
                buf += chunk
        return buf

    def echo(self, b, timeout=0.5):
        """发 b，期待原样回 b。"""
        self.wr(b)
        got = self.rd(len(b), timeout)
        return got == b, got


# ---------------- 握手 ----------------
def handshake(link, tries=3):
    for _ in range(tries):
        link.s.reset_input_buffer()
        i = 0
        t0 = time.time()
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


# ---------------- READ32 ----------------
def read32(link, addr, dwords, echo_timeout=0.5):
    """返回 (数据bytes, 状态码, 说明)。数据已翻转为小端。"""
    ok, got = link.echo(bytes([CMD_READ32]), echo_timeout)
    if not ok:
        return b"", None, "命令 0xD1 未被回显（实际收到 %s）" % got.hex()
    ok, got = link.echo(struct.pack(">I", addr), echo_timeout)
    if not ok:
        return b"", None, "地址未被回显（实际收到 %s）" % got.hex()
    ok, got = link.echo(struct.pack(">I", dwords), echo_timeout)
    if not ok:
        return b"", None, "长度未被回显（实际收到 %s）" % got.hex()

    st = link.rd(2, 1.0)
    if len(st) != 2:
        return b"", None, "读 status 超时"
    status = struct.unpack(">H", st)[0]

    data = link.rd(dwords * 4, 3.0)
    if len(data) != dwords * 4:
        return b"", status, "数据不足：要 %d 字节，只收到 %d" % (dwords * 4, len(data))

    st2 = link.rd(2, 1.0)
    status2 = struct.unpack(">H", st2)[0] if len(st2) == 2 else None

    # 每个 32 位字是大端，翻成小端
    out = b"".join(data[i:i + 4][::-1] for i in range(0, len(data), 4))
    note = "status=%s status2=%s" % (status, status2)
    if status != 0:
        note += "  <== 非 0，命令可能被拒绝"
    return out, status, note


# ---------------- 找设备 ----------------
def find_new_port(baseline, seconds):
    end = time.time() + seconds
    last = 0.0
    while time.time() < end:
        ports = list(list_ports.comports())
        # 优先：只要出现 0E8D:0003 就是 BROM，不管端口号是否复用
        for p in ports:
            if p.vid == MTK_VID and p.pid == BROM_PID:
                return p
        # 退路：任意新出现的串口
        for p in ports:
            if p.device not in baseline:
                return p
        if time.time() - last > 5:
            print("  ... 等待新串口（剩余 %d 秒）" % int(end - time.time()))
            last = time.time()
        time.sleep(0.15)
    return None


def read32_safe(link, addr, dwords, echo_timeout=0.5):
    """read32 的带异常版本：设备中途复位时写会抛异常，转成普通失败返回。"""
    try:
        return read32(link, addr, dwords, echo_timeout)
    except Exception as e:
        return b"", None, "读异常 %s（设备可能已复位）" % type(e).__name__


def main():
    ap = argparse.ArgumentParser(description="BROM 只读回读器")
    ap.add_argument("--port", help="直接指定端口")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=int, default=180, help="等待设备出现的秒数")
    ap.add_argument("--start", default="0x08000000")
    ap.add_argument("--len", default="0x10000")
    ap.add_argument("--chunk", type=int, default=256, help="每次读多少 dword（默认 256 = 1KB）")
    ap.add_argument("--out", default="")
    ap.add_argument("--peek", action="store_true", help="只读 8 个字做验证")
    args = ap.parse_args()

    start = int(args.start, 0)
    length = int(args.len, 0)

    deadline = time.time() + args.seconds
    link = None
    base = set()
    if not args.port:
        base = {p.device for p in list_ports.comports()}
        print("已记录 %d 个现有串口，等待新设备……（请现在插线）" % len(base))

    while time.time() < deadline:
        if args.port:
            dev = args.port
        else:
            p = find_new_port(base, max(1, int(deadline - time.time())))
            if not p:
                break
            dev = p.device
            print("发现 %s (%04X:%04X)" % (dev, p.vid or 0, p.pid or 0))

        lnk = Link(dev, args.baud)
        if not lnk.open_retry():
            print("  端口打不开（可能已消失），继续等……")
            base.add(dev)
            time.sleep(0.2)
            continue
        print("握手……")
        try:
            ok = handshake(lnk)
        except Exception as e:
            # 端口刚枚举出来时 CDC 还没就绪，写会超时；设备复位途中也会这样。
            # 这里绝不能让它冒出去把整个进程带走——现在设备可能在反复复位，
            # 必须能一直重试到抓稳一个完整会话。
            print("  握手异常（%s），继续等……" % type(e).__name__)
            ok = False
        if ok:
            link = lnk
            print("握手成功 ✅")
            break
        print("  握手失败，继续等……")
        try:
            lnk.close()
        except Exception:
            pass
        base.add(dev)
        time.sleep(0.2)

    if link is None:
        print("超时：没抓到一个可握手的 BROM 会话")
        return 2
    time.sleep(0.05)
    link.s.reset_input_buffer()

    # ---- peek ----
    if args.peek:
        for a in (0x08000000, 0x08000004, 0x0800FFF0, 0x00000000):
            d, st, note = read32(link, a, 8)
            print("\n地址 %08X  %s" % (a, note))
            if d:
                print("  小端: %s" % d.hex())
                print("  按字: %s" % " ".join("%08X" % v for v in struct.unpack("<8I", d)))
        link.close()
        return 0

    # ---- 正式回读 ----
    out_path = args.out or ("_dumps/read_%08X_%X.bin" % (start, length))
    os.makedirs(os.path.dirname(out_path) or ".", exist_ok=True)

    buf = bytearray()
    pos = start
    end = start + length
    t0 = time.time()
    chunk_bytes = args.chunk * 4
    while pos < end:
        dwords = min(args.chunk, (end - pos) // 4)
        if dwords <= 0:
            break
        d, st, note = read32_safe(link, pos, dwords)
        if not d:
            print("\n在 %08X 处失败：%s" % (pos, note))
            print("已读 %d 字节" % len(buf))
            break
        buf += d
        if len(buf) == len(d):
            # 第一块到手，先自检，避免闷头读 64KB 拿到一坨垃圾
            head = bytes(buf[:32])
            print("  首块 %08X: %s" % (start, head.hex()))
            if head == b"\xff" * len(head) or head == b"\x00" * len(head):
                print("  警告：整块都是 %s，可能读到了空区或命令未被真正支持"
                      % ("0xFF" if head[0] == 0xFF else "0x00"))
            else:
                print("  首个 32 位字（小端）= 0x%08X" % struct.unpack("<I", head[:4])[0])
        pos += len(d)
        done = len(buf)
        pct = done * 100.0 / length
        sys.stdout.write("\r  %6d / %d 字节  %5.1f%%  用时 %.1fs   " % (done, length, pct, time.time() - t0))
        sys.stdout.flush()

    print()
    if not buf:
        print("没读到任何数据 ❌")
        link.close()
        return 1

    with open(out_path, "wb") as f:
        f.write(buf)
    print("已保存 %s（%d 字节）" % (out_path, len(buf)))

    # 头 32 字节，便于肉眼判断是否是有效代码
    print("头 32 字节: %s" % buf[:32].hex())
    link.close()
    return 0 if len(buf) == length else 3


if __name__ == "__main__":
    sys.exit(main())
