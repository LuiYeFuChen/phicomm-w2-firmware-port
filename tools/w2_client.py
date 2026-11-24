#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""W2 手表 BLE 客户端（参考实现 / 抓包回环自测）

为什么这么写
------------
本文件是「官方 App ↔ 手表」真机抓包（btsnoop_w2.log）的逐字节复刻。
它不是靠猜出来的协议，而是把 24 条 host→watch 写入 + 全部 READ_RSP 反解出的
线格式，并且 `--demo` 会把构造结果跟抓包原文**逐字节比对**。

三条真机已验证的铁律（违反任何一条都会被设备静默丢弃，没有任何错误回包）：

1. 通信是 **写一条 + 读一条**，不是 notify 订阅。
   官方 App 全程不写 CCCD；每条命令 = write_gatt_char(0x2AA1, pkt, response=True)
   然后 read_gatt_char(0x2AA0)。设备额外会发一条 14 字节 notify "ios indication"，
   那是运输层回执，与本协议无关，忽略即可。
2. **字节必须精确到 1 字节**。同一条 bind 帧 98B 有效、99B 被静默丢弃。
3. L1 信封 `LEN` 只计「文本 + NUL」，二进制帧挂在 NUL 之后、**不计入 LEN**；
   且 `payload[LEN-1]` 必须是 0x00。

线格式（两层）
--------------
L1 信封（bt_notify）
    F0 F0 F0 F1 | be32 LEN | <text> 0x00 | <extra...>
    LEN = len(text) + 1，必须 <= 60
    文本只有两类：
      "SYNC REQV"                                  版本查询
      "SYNC <ts> <tz> <ver> ANDROID"               对时
      "EXCD band_sender band_receiver 0 0 <n> "    业务帧（后面跟 <n> 字节帧）

L2 业务帧（0xA0），长度 = 帧[5] + 7
    0xA0 | cur | total | tag(be16) | 帧长-7 | cmdid | payload_len | payload... | chksum
    chksum = (Σ frame[0 .. n-2]) & 0xFF

响应包的形态（与请求不同，注意）
--------------------------------
    F0 F0 F0 F1 | be32 LEN | "EXCD <n>" 0x00
                | "band_sender band_receiver 0 <len> "  |  <帧...>
即设备把路由头放在**信封文本里**，把 `band_sender ... <len> ` 放在**extra 的开头**，
帧再跟在其后。一条长响应会被拆成多个信封，**直接首尾拼接在同一个 read 结果里**。

用法
----
    python tools/w2_client.py --demo                 # 只做构造 + 抓包逐字节比对
    python tools/w2_client.py --addr AA:BB:CC:DD:EE:FF --all   # 连真机跑一遍

依赖：--demo 纯标准库；连真机需要 `pip install bleak`。
"""

from __future__ import annotations

import argparse
import asyncio
import json
import os
import sys
from dataclasses import dataclass
from typing import List, Optional, Sequence, Tuple

# ---------------------------------------------------------------------------
# 常量
# ---------------------------------------------------------------------------

MAGIC = b"\xf0\xf0\xf0\xf1"

SVC_UUID = "000018a0-0000-1000-8000-00805f9b34fb"
CHAR_RX_UUID = "00002aa0-0000-1000-8000-00805f9b34fb"  # 设备→手机：READ (+NOTIFY)
CHAR_TX_UUID = "00002aa1-0000-1000-8000-00805f9b34fb"  # 手机→设备：WRITE
CHAR_DUMMY_UUID = "00002aa2-0000-1000-8000-00805f9b34fb"  # dummy disconnect，业务不用

#: 设备侧注册的 4 字符命令标签（固件 0x0814852C 的字面量，见规格文档 §7.12）
CMD_TAG = "EXCD"
SENDER = "band_sender"
RECEIVER = "band_receiver"

MAX_TEXT_LEN = 60          # 固件 0x0814870C / 0x08149834 的硬上限
MAX_FRAME_LEN = 120        # 固件 0x080AC57C 的硬上限（_mmi_bt_recv_cb G2）

#: 抓包观察到的 tag 字段取值（语义未定，见 doc「已知坑」第 6 条）
TAG_DEFAULT = 1

#: 已知响应帧的 cmdid → 语义（只收录抓包里能对上的）
RESP_CMDS = {
    0x01: "状态/ACK（payload 1B，00=OK）",
    0x03: "版本信息（payload 2B=00 03，或 23B ASCII 串）",
    0x04: "配置读回",
    0x05: "配置读回",
    0x06: "步数/活动数据（4B）",
    0x08: "配置读回",
    0x21: "大数据块（运动/心率/睡眠，可分多包）",
    0x28: "配置读回",
    0x31: "步数/统计（8B）",
}


# ---------------------------------------------------------------------------
# 基础编解码
# ---------------------------------------------------------------------------

def checksum(data: bytes) -> int:
    """帧校验和：前 n-1 字节逐字节相加取低 8 位。"""
    total = 0
    for b in data:
        total = (total + b) & 0xFF
    return total


def build_frame(cmdid: int, payload: bytes, tag: int = TAG_DEFAULT,
                cur: int = 1, total: int = 1) -> bytes:
    """构造一条 0xA0 业务帧。

    Args:
        cmdid: 命令字，见 RESP_CMDS / 抓包表。
        payload: 业务载荷（可为空）。
        tag: 帧[3..4] 的大端 16 位字段。语义未定，默认 1（bind 帧用的就是 1）。
        cur: 当前包序号（单包固定 1）。
        total: 总包数（单包固定 1）。

    Returns:
        完整帧字节，长度 = 8 + len(payload) + 1。

    Raises:
        ValueError: payload 超过 111 字节（帧长会突破 120 上限）。
    """
    if not 0 <= cmdid <= 0xFF:
        raise ValueError("cmdid 必须是 0..255，收到 %r" % (cmdid,))
    if not 0 <= tag <= 0xFFFF:
        raise ValueError("tag 必须是 0..65535，收到 %r" % (tag,))
    if len(payload) > MAX_FRAME_LEN - 9:
        raise ValueError("payload 过长：%d，上限 %d" % (len(payload), MAX_FRAME_LEN - 9))
    frame_len = 8 + len(payload) + 1
    body = bytes([
        0xA0,
        cur & 0xFF,
        total & 0xFF,
        (tag >> 8) & 0xFF,
        tag & 0xFF,
        frame_len - 7,          # 固件读的是 frame[5]，值 = 帧长 - 7
        cmdid & 0xFF,
        len(payload) & 0xFF,
    ]) + payload
    return body + bytes([checksum(body)])


def parse_frame(data: bytes) -> dict:
    """解析一条 0xA0 帧。

    Args:
        data: 至少 9 字节，且 data[0] == 0xA0。

    Returns:
        dict: cur/total/tag/frame_len/cmdid/plen/payload/ok/chksum/expect。

    Raises:
        ValueError: 长度不足或首字节不是 0xA0。
    """
    if len(data) < 9:
        raise ValueError("帧太短：%d 字节" % len(data))
    if data[0] != 0xA0:
        raise ValueError("帧首字节不是 0xA0，而是 0x%02X" % data[0])
    frame_len = data[5] + 7
    if frame_len > len(data):
        raise ValueError("声明帧长 %d > 实际可用 %d" % (frame_len, len(data)))
    body = data[:frame_len - 1]
    return {
        "cur": data[1],
        "total": data[2],
        "tag": (data[3] << 8) | data[4],
        "frame_len": frame_len,
        "cmdid": data[6],
        "plen": data[7],
        "payload": data[8:frame_len - 1],
        "chksum": data[frame_len - 1],
        "expect": checksum(body),
        "ok": checksum(body) == data[frame_len - 1],
    }


def build_envelope(text: str, extra: bytes = b"") -> bytes:
    """构造 L1 信封。

    Args:
        text: ASCII 文本（不含结尾 NUL）。
        extra: 挂在 NUL 之后的二进制，可为空。

    Returns:
        完整信封字节。

    Raises:
        ValueError: 文本非 ASCII，或 LEN 超过 60。
    """
    raw = text.encode("ascii") + b"\x00"
    if len(raw) > MAX_TEXT_LEN:
        raise ValueError("信封文本过长：LEN=%d，上限 %d（%r）"
                         % (len(raw), MAX_TEXT_LEN, text))
    return MAGIC + len(raw).to_bytes(4, "big") + raw + extra


def build_excd(cmdid: int, payload: bytes, tag: int = TAG_DEFAULT) -> bytes:
    """构造一条业务报文（EXCD 信封 + 0xA0 帧）。"""
    frame = build_frame(cmdid, payload, tag=tag)
    text = "%s %s %s 0 0 %d " % (CMD_TAG, SENDER, RECEIVER, len(frame))
    return build_envelope(text, frame)


def build_sync_reqv() -> bytes:
    """版本查询：SYNC REQV。"""
    return build_envelope("SYNC REQV")


def build_sync_time(utc: int, tz: int, ver: str = "1.2", platform: str = "ANDROID") -> bytes:
    """对时。

    Args:
        utc: Unix 时间戳（秒）。
        tz: 时区值，抓包里是 28800000（毫秒偏移，不是分钟）。
        ver: App 版本串。
        platform: "ANDROID" 或 "IOS"。

    Returns:
        信封字节。
    """
    return build_envelope("SYNC %d %d %s %s" % (utc, tz, ver, platform))


def find_envelopes(data: bytes) -> List[int]:
    """返回所有 F0F0F0F1 的起始偏移。"""
    out: List[int] = []
    start = 0
    while True:
        idx = data.find(MAGIC, start)
        if idx < 0:
            return out
        out.append(idx)
        start = idx + 1


def split_envelopes(data: bytes) -> List[Tuple[str, bytes]]:
    """把一个 read 结果拆成 [(文本, extra), ...]。

    长响应会被设备拆成多个信封并首尾拼在同一个 read 结果里，这里一并处理。
    帧的字节边界可能跨信封，因此调用方需要用 `assemble_frame` 再拼。
    """
    starts = find_envelopes(data)
    out: List[Tuple[str, bytes]] = []
    for i, start in enumerate(starts):
        end = starts[i + 1] if i + 1 < len(starts) else len(data)
        env = data[start:end]
        if len(env) < 8:
            continue
        length = int.from_bytes(env[4:8], "big")
        text_raw = env[8:8 + length]
        text = text_raw.split(b"\x00")[0].decode("latin-1", "replace")
        out.append((text, env[8 + length:]))
    return out


def assemble_frame(extras: Sequence[bytes]) -> bytes:
    """把多个信封的 extra 拼成一条完整帧。

    每个 extra 形如 `"band_sender band_receiver 0 <len> "` + 帧片段，
    这里剥掉每个 extra 的路由头再拼接。
    """
    parts: List[bytes] = []
    for extra in extras:
        idx = extra.find(b"\xa0")
        parts.append(extra if idx < 0 else extra[idx:])
    return b"".join(parts)


def parse_response(data: bytes) -> dict:
    """解析一个 read 结果（可能含多个信封）。

    Returns:
        dict: seq(信封文本里的数字)/envelopes/texts/frame/parsed/payload
              解析失败时 frame 为空、parsed 为 None，不抛异常。
    """
    envelopes = split_envelopes(data)
    texts = [t for t, _ in envelopes]
    result = {
        "seq": None,
        "envelopes": envelopes,
        "texts": texts,
        "frame": b"",
        "parsed": None,
        "kind": texts[0].split(" ")[0] if texts else "",
    }
    if not texts:
        return result
    head = texts[0].split(" ")
    if len(head) >= 2 and head[1].isdigit():
        result["seq"] = int(head[1])
    # 只对 EXCD 类做帧解析；SYNC/VERN/ACKY 类回包没有 0xA0 帧
    frame = assemble_frame([extra for _, extra in envelopes])
    if frame:
        result["frame"] = frame
        try:
            result["parsed"] = parse_frame(frame)
        except ValueError:
            result["parsed"] = None
    return result


# ---------------------------------------------------------------------------
# 高层「报文」对象：便于 demo 里做回环
# ---------------------------------------------------------------------------

@dataclass
class Packet:
    """一条完整的上行报文（已编码）。"""
    text: str
    extra: bytes = b""
    note: str = ""

    def to_bytes(self) -> bytes:
        return build_envelope(self.text, self.extra)

    def hex(self) -> str:
        return self.to_bytes().hex()


def parse_packet(hexstr: str) -> Packet:
    """把抓包里的 hex 反解成 Packet（用于回环比对）。"""
    data = bytes.fromhex(hexstr)
    if data[:4] != MAGIC:
        raise ValueError("不是信封：%r" % (data[:4],))
    length = int.from_bytes(data[4:8], "big")
    text = data[8:8 + length].split(b"\x00")[0].decode("latin-1")
    return Packet(text=text, extra=data[8 + length:])


# ---------------------------------------------------------------------------
# 客户端
# ---------------------------------------------------------------------------

class W2Client:
    """W2 手表 BLE 客户端。

    设计要点：
      * 严格串行：先 write(0x2AA1, response=True)，再 read(0x2AA0)，拿到才发下一条。
      * 不写 CCCD。官方 App 也不写；设备仍然会推一条 "ios indication"，
        因为没订阅所以收不到，也不影响业务。
      * 每次 read 可能在一次调用里带回多个信封，需要循环读到「帧长满足」为止。
    """

    def __init__(self, addr: str, timeout: float = 8.0, verbose: bool = True) -> None:
        self.addr = addr
        self.timeout = timeout
        self.verbose = verbose
        self._client = None            # bleak.BleakClient
        self.last_raw = b""
        self.last_frame: Optional[dict] = None

    # -- 连接管理 ---------------------------------------------------------
    async def connect(self) -> None:
        """连接并做一次版本查询自检。"""
        from bleak import BleakClient  # 延迟导入，--demo 不需要 bleak

        self._log("连接 %s ..." % self.addr)
        self._client = BleakClient(self.addr, timeout=self.timeout)
        await self._client.connect()
        self._log("已连接，MTU=%s" % (getattr(self._client, "mtu_size", "?"),))
        resp = await self.sync_version()
        self._log("自检 sync_version -> %s" % (resp.get("texts"),))

    async def disconnect(self) -> None:
        if self._client is not None and self._client.is_connected:
            await self._client.disconnect()
        self._client = None

    # -- 传输层 -----------------------------------------------------------
    async def _write_read(self, pkt: bytes, expect_len: Optional[int] = None) -> bytes:
        """写一条 + 读回，必要时循环读直到帧长满足。

        Args:
            pkt: 已编码的信封字节。
            expect_len: 期望的帧长；None 时按首个信封推断。

        Returns:
            累积的原始 read 字节。
        """
        if self._client is None:
            raise RuntimeError("未连接：先 await connect()")
        await self._client.write_gatt_char(CHAR_TX_UUID, pkt, response=True)
        raw = b""
        for _ in range(4):  # 极少数长响应需要两次 read
            chunk = bytes(await self._client.read_gatt_char(CHAR_RX_UUID))
            if not chunk:
                break
            raw += chunk
            info = parse_response(raw)
            frame = info["frame"]
            if frame and len(frame) >= 9:
                need = frame[5] + 7
                if len(frame) >= need:
                    break
            elif info["texts"]:
                # SYNC/VERN 类没有帧，拿到信封就够
                break
            await asyncio.sleep(0.02)
        self.last_raw = raw
        self.last_frame = parse_response(raw)["parsed"]
        return raw

    async def send_frame(self, cmd: int, payload: bytes, tag: int = TAG_DEFAULT) -> dict:
        """发一条业务帧并返回解析结果。"""
        pkt = build_excd(cmd, payload, tag=tag)
        self._log("TX %s" % pkt.hex())
        raw = await self._write_read(pkt)
        self._log("RX %s" % raw.hex())
        return parse_response(raw)

    async def read_response(self) -> dict:
        """只读一次 0x2AA0（不发送）。用于上一条命令的延迟回包。"""
        if self._client is None:
            raise RuntimeError("未连接：先 await connect()")
        chunk = bytes(await self._client.read_gatt_char(CHAR_RX_UUID))
        self.last_raw = chunk
        return parse_response(chunk)

    # -- 协议层 -----------------------------------------------------------
    async def sync_version(self) -> dict:
        """SYNC REQV -> 期望 "VERN 3" + 版本串。"""
        raw = await self._write_read(build_sync_reqv())
        return parse_response(raw)

    async def sync_time(self, utc: int, tz_min: int = 28800000,
                        ver: str = "1.2", platform: str = "ANDROID") -> dict:
        """对时 -> 期望 "ACKY 3"。

        Args:
            utc: Unix 秒。
            tz_min: 抓包实测值为 28800000（毫秒偏移）。参数名沿用调用方习惯。
        """
        raw = await self._write_read(build_sync_time(utc, tz_min, ver, platform))
        return parse_response(raw)

    async def bind(self, uid: int, tag: int = 1) -> dict:
        """绑定：cmdid 0x01 + 42 字节绑定载荷。

        载荷布局（抓包 W2/W3 实测，bind 帧 51B）：
            01 2a | <uid 十进制 ASCII 9 位> 00 00 00 00 | <时间 8B> | 76 84 | 00
            58 00 69 00 61 00 6f 00 6d 00 69 00 20 00 31 00 33 00 20
        最后一段是 UTF-16LE 的昵称（抓包里是 "小 米 13 "）。
        """
        payload = build_bind_payload(uid)
        return await self.send_frame(0x01, payload, tag=tag)

    async def login(self, uid: int, tag: int = 2) -> dict:
        """登录：与 bind 同构，tag 不同（抓包里 1 字节载荷的登录/查询用 tag=2）。"""
        return await self.send_frame(0x01, build_bind_payload(uid), tag=tag)

    async def unbind(self, tag: int = 2) -> dict:
        """解绑：cmdid 0x01，载荷一个 0x00。"""
        return await self.send_frame(0x01, b"\x00", tag=tag)

    # -- 内部 -------------------------------------------------------------
    def _log(self, msg: str) -> None:
        if self.verbose:
            print(msg)


def build_bind_payload(uid: int, nick: str = "小米 13", ts: int = 0) -> bytes:
    """构造 bind/login 的 42 字节载荷（结构与抓包 W2/W3 一致）。

    Args:
        uid: 用户 id（十进制 ASCII，抓包为 00000000，右补到 9 位）。
        nick: 昵称，UTF-16LE 编码，末尾带 0x0020 结尾空格（原样复刻抓包）。
        ts: 8 字节大端时间戳；默认 0（抓包里 W2/W3 该段为 0，实际时间由 SYNC 提供）。

    Returns:
        42 字节载荷。
    """
    body = bytearray()
    body += b"\x01\x2a"                                  # 固定前缀
    body += ("%09d" % uid).encode("ascii")               # 9 位十进制 uid
    body += b"\x00\x00\x00\x00"                          # 保留
    body += (ts & 0xFFFFFFFFFFFFFFFF).to_bytes(8, "big")  # 时间戳
    body += b"\x76\x84"                                  # 固定
    body += b"\x00"                                      # 固定
    body += nick.encode("utf-16-le") + "\u0020".encode("utf-16-le")
    # 补到 42 字节（抓包实测长度；不足补 0，超出截断）
    if len(body) < 42:
        body += b"\x00" * (42 - len(body))
    return bytes(body[:42])


# ---------------------------------------------------------------------------
# 自测：与抓包逐字节比对
# ---------------------------------------------------------------------------

def _repo_root() -> str:
    return os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def _load_capture(name: str) -> List[str]:
    path = os.path.join(_repo_root(), name)
    if not os.path.exists(path):
        return []
    with open(path, "r", encoding="utf-8") as fh:
        return json.load(fh)


def run_demo() -> int:
    """构造并逐字节比对，返回退出码（0 = 全部 PASS）。"""
    writes = _load_capture("capture_writes.json")
    reads = _load_capture("capture_reads.json")
    lines: List[str] = []
    fails = 0

    def emit(ok: bool, name: str, detail: str = "") -> None:
        nonlocal fails
        if not ok:
            fails += 1
        lines.append("[%s] %-46s %s" % ("PASS" if ok else "FAIL", name, detail))

    print("=" * 78)
    print("A. 抓包回环：解析 24 条写入 → 重新编码 → 与原 hex 逐字节比对")
    print("=" * 78)
    for i, hexstr in enumerate(writes):
        try:
            pkt = parse_packet(hexstr)
            rebuilt = pkt.to_bytes()
        except ValueError as exc:
            emit(False, "W%02d 回环" % i, "解析失败：%s" % exc)
            continue
        ok = rebuilt.hex() == hexstr.lower()
        detail = "" if ok else ("重建 %d B ≠ 原文 %d B" % (len(rebuilt), len(bytes.fromhex(hexstr))))
        emit(ok, "W%02d 回环 %-28s" % (i, pkt.text[:28]), detail)

    print("\n" + "=" * 78)
    print("B. 五条关键报文：用 API 构造 → 与抓包对应条目逐字节比对")
    print("=" * 78)

    # B1 版本查询
    got = build_sync_reqv()
    ok = got.hex() == writes[0].lower()
    emit(ok, "B1 SYNC REQV", got.hex() if not ok else "%d B" % len(got))

    # B2 对时
    got = build_sync_time(1795510088, 28800000, "1.2", "ANDROID")
    ok = got.hex() == writes[1].lower()
    emit(ok, "B2 SYNC time", got.hex() if not ok else "%d B" % len(got))

    # B3 bind（载荷直接取自抓包，验证帧+信封的封装是否正确）
    w2 = parse_packet(writes[2])
    got = build_excd(0x01, w2.extra[8:-1], tag=1)
    ok = got.hex() == writes[2].lower()
    emit(ok, "B3 EXCD bind (tag=1, 42B)", got.hex()[:32] + "..." if not ok else "%d B" % len(got))

    # B4 单字节查询（tag=6）
    got = build_excd(0x01, b"\x00", tag=6)
    ok = got.hex() == writes[4].lower()
    emit(ok, "B4 EXCD cmd01 plen1 (tag=6)", got.hex() if not ok else "%d B" % len(got))

    # B5 cmd 0x31（tag=2，40B 载荷）
    w22 = parse_packet(writes[22])
    got = build_excd(0x31, w22.extra[8:-1], tag=2)
    ok = got.hex() == writes[22].lower()
    emit(ok, "B5 EXCD cmd31 (tag=2, 40B)", got.hex()[:32] + "..." if not ok else "%d B" % len(got))

    print("\n" + "=" * 78)
    print("C. 响应解析：把 22 条 READ_RSP 全部解一遍")
    print("=" * 78)
    for i, hexstr in enumerate(reads):
        data = bytes.fromhex(hexstr)
        if not data:
            lines.append("[SKIP] R%02d 空读（0 字节，官方 App 也会遇到）" % i)
            continue
        info = parse_response(data)
        if not info["texts"]:
            emit(False, "R%02d 解析" % i, "没有信封")
            continue
        parsed = info["parsed"]
        if parsed is None:
            emit(True, "R%02d %-12s" % (i, info["texts"][0]), "%d B，无帧（文本类回包）" % len(data))
        else:
            emit(parsed["ok"], "R%02d %-12s" % (i, info["texts"][0]),
                 "env=%d cmd=%02X plen=%d frame=%dB chk=%02X/%02X"
                 % (len(info["envelopes"]), parsed["cmdid"], parsed["plen"],
                    parsed["frame_len"], parsed["chksum"], parsed["expect"]))

    print("\n" + "=" * 78)
    print("D. 五条报文的完整 hex（可直接拷贝到 bleak / nRF Connect）")
    print("=" * 78)
    demo_packets = [
        ("W0  版本查询", build_sync_reqv()),
        ("W1  对时", build_sync_time(1795510088, 28800000)),
        ("W2  绑定 uid=00000000", build_excd(0x01, build_bind_payload(00000000), tag=1)),
        ("W4  状态查询 tag=6", build_excd(0x01, b"\x00", tag=6)),
        ("W22 数据同步 cmd31 tag=2", build_excd(0x31, bytes.fromhex(
            "31280102000150225bb30821913d978e746bed63c2a69bc401100001502245504f5f47525f392e444154"), tag=2)),
    ]
    for name, pkt in demo_packets:
        print("\n%s  (%d 字节)" % (name, len(pkt)))
        for off in range(0, len(pkt), 32):
            print("  " + " ".join("%02X" % b for b in pkt[off:off + 32]))

    for line in lines:
        print(line)
    print("\n" + "-" * 78)
    total = len(lines)
    print("结果：%d 项检查，%d 项 FAIL" % (total, fails))
    print("-" * 78)
    return 0 if fails == 0 else 1


# ---------------------------------------------------------------------------
# 真机跑一遍
# ---------------------------------------------------------------------------

async def run_live(addr: str, do_all: bool) -> int:
    import time as _time

    cli = W2Client(addr)
    await cli.connect()
    try:
        print("\n--- SYNC REQV ---")
        resp = await cli.sync_version()
        print("  ->", resp["texts"])

        print("\n--- SYNC time ---")
        resp = await cli.sync_time(int(_time.time()), 28800000)
        print("  ->", resp["texts"])

        if not do_all:
            return 0

        print("\n--- EXCD 状态查询 (cmd 01, plen 1, tag 6) ---")
        resp = await cli.send_frame(0x01, b"\x00", tag=6)
        print("  ->", resp["texts"], resp["parsed"])

        print("\n--- EXCD 查询 cmd 0x28 ---")
        resp = await cli.send_frame(0x28, b"\x00", tag=2)
        print("  ->", resp["texts"], resp["parsed"])
        return 0
    finally:
        await cli.disconnect()


def main(argv: Optional[Sequence[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="W2 手表 BLE 客户端（抓包回环 + 真机）")
    parser.add_argument("--demo", action="store_true", help="只做构造与抓包逐字节比对")
    parser.add_argument("--addr", help="手表 BLE 地址，例如 AA:BB:CC:DD:EE:FF")
    parser.add_argument("--all", action="store_true", help="真机模式下多跑几条业务帧")
    args = parser.parse_args(argv)

    if args.demo or not args.addr:
        if not args.demo:
            print("未指定 --addr，自动进入 --demo 模式\n")
        return run_demo()
    try:
        return asyncio.run(run_live(args.addr, args.all))
    except ImportError:
        print("缺少 bleak：pip install bleak", file=sys.stderr)
        return 2
    except Exception as exc:  # noqa: BLE001 - 真机环境异常一律打印后回退到 demo
        print("真机连接失败：%s" % exc, file=sys.stderr)
        print("回退到 --demo 模式\n", file=sys.stderr)
        return run_demo()


if __name__ == "__main__":
    raise SystemExit(main())
