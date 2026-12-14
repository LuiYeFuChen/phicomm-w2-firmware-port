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

#: 探测参数（--probe）；常量放这里是因为 W2Client.write_read_short 用它做默认值
PROBE_TIMEOUT = 0.3        # 单次 read 超时（秒）
PROBE_RETRY = 2            # 空读重试次数
PROBE_GAP = 0.12           # 每组之间 sleep（秒），避免把设备打爆
PROBE_ABORT_EMPTY = 10     # 连续空读超过这个数就判定设备异常并停止（原 5，真机误中止过）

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

    #: 首条命令的 read 重试次数（真机 W0 偶发首次空读，见 docs §2 超时表）
    FIRST_READ_RETRY = 3
    FIRST_READ_TIMEOUT = 0.5

    def __init__(self, addr: str, timeout: float = 8.0, verbose: bool = True) -> None:
        self.addr = addr
        self.timeout = timeout
        self.verbose = verbose
        self._client = None            # bleak.BleakClient
        self._first_done = False       # 首条命令是否已拿到过回包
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
        # 首条命令（W0）真机上偶发首次 read 空读，必须放宽超时并多重试
        first = not self._first_done
        for _ in range(self.FIRST_READ_RETRY if first else 4):
            try:
                if first:
                    chunk = bytes(await asyncio.wait_for(
                        self._client.read_gatt_char(CHAR_RX_UUID),
                        timeout=self.FIRST_READ_TIMEOUT))
                else:
                    chunk = bytes(await self._client.read_gatt_char(CHAR_RX_UUID))
            except asyncio.TimeoutError:
                chunk = b""
            if first and not chunk:
                await asyncio.sleep(0.02)
                continue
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
        if raw:
            self._first_done = True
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

    async def write_read_short(self, pkt: bytes, timeout: float = PROBE_TIMEOUT,
                               retries: int = PROBE_RETRY) -> bytes:
        """探测专用：写一条、按短超时读，空读重试。

        与 `_write_read` 的区别：单次 read 用 `asyncio.wait_for` 卡死超时，
        且**不做 4 次长循环**——探测要的是「有没有回包」，不是「收满一帧」。

        Args:
            pkt: 已编码的信封字节。
            timeout: 单次 read 的超时秒数。
            retries: 空读后的额外重试次数。

        Returns:
            累积到的原始字节（可能为空）。
        """
        if self._client is None:
            raise RuntimeError("未连接：先 await connect()")
        await self._client.write_gatt_char(CHAR_TX_UUID, pkt, response=True)
        raw = b""
        for attempt in range(retries + 1):
            try:
                chunk = bytes(await asyncio.wait_for(
                    self._client.read_gatt_char(CHAR_RX_UUID), timeout=timeout))
            except asyncio.TimeoutError:
                chunk = b""
            if chunk:
                raw += chunk
                break
            if attempt < retries:
                await asyncio.sleep(0.02)
        self.last_raw = raw
        return raw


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

    async def login(self, uid: int, tag: int = 1) -> dict:
        """登录：cmdid **0x03** + 与 bind 相同的 42 字节载荷（抓包 W3）。

        注意不是 cmd 0x01 —— 抓包 W3 的帧是 `A0 01 01 00 01 2C 03 2A …`，
        第 7 字节（cmdid）是 0x03。这一条是 bootstrap 的最后一环，
        **少了它后续数据请求会全部静默**（见 docs 实现方案 §5.0）。
        """
        return await self.send_frame(0x03, build_bind_payload(uid), tag=tag)

    async def unbind(self, tag: int = 2) -> dict:
        """解绑：cmdid 0x01，载荷一个 0x00。"""
        return await self.send_frame(0x01, b"\x00", tag=tag)

    # -- 内部 -------------------------------------------------------------
    def _log(self, msg: str) -> None:
        if self.verbose:
            print(msg)


def build_bind_payload(uid: int, nick: str = "Xiaomi 13 ", ts: int = 0) -> bytes:
    """构造 bind/login 的 **42 字节**载荷（布局对着抓包 W2/W3 逐字节反解）。

    精确布局（括号内是抓包实测值）::

        偏移 0..7    uid 十进制 ASCII，8 字节（"43630099"）
        偏移 8..11   00 00 00 00         保留
        偏移 12..19  8 字节时间戳，大端（7eff53f66d6e5c18）
        偏移 20..21  76 84               固定
        偏移 22..41  昵称，**UTF-16BE**，20 字节 = 10 个字符（"Xiaomi 13 "）

    Args:
        uid: 用户 id，1..8 位十进制；不足 8 位左补 0（补零行为【未】真机验证）。
        nick: 昵称，UTF-16BE 后补/截到 20 字节。抓包里是 "Xiaomi 13 "（注意尾部空格）。
        ts: 8 字节大端时间戳；抓包 W2/W3 用的是 0x7eff53f66d6e5c18。

    Returns:
        42 字节载荷。

    Raises:
        ValueError: uid 超出 8 位，或为负数。
    """
    if uid < 0:
        raise ValueError("uid 不能为负：%r" % (uid,))
    uid_str = "%08d" % uid
    if len(uid_str) > 8:
        raise ValueError("uid 最多 8 位十进制，收到 %r（%d 位）" % (uid, len(uid_str)))

    body = bytearray()
    body += uid_str.encode("ascii")                       # 0..7
    body += b"\x00\x00\x00\x00"                        # 8..11 保留
    body += (ts & 0xFFFFFFFFFFFFFFFF).to_bytes(8, "big")  # 12..19 时间戳
    body += b"\x76\x84"                                  # 20..21 固定
    nick_raw = nick.encode("utf-16-be")                   # UTF-16BE
    if len(nick_raw) > 20:                                # 22..41 昵称，固定 20 字节
        nick_raw = nick_raw[:20]
    body += nick_raw + b"\x00" * (20 - len(nick_raw))
    return bytes(body[:42])


# ---------------------------------------------------------------------------
# 数据探测（--probe）：遍历 cmd × 数据类型，找出哪些类型真的有数据
# ---------------------------------------------------------------------------

#: 探测只允许「读类」命令。白名单之外一律不发 —— 见下方 SAFETY_NOTES。
PROBE_CMDS: Tuple[int, ...] = (0x20, 0x22)
PROBE_TYPES: Tuple[int, ...] = tuple(range(0x01, 0x30))          # 0x01..0x2F，共 47 个

#: 探测禁发清单（只用于文档/报告展示，代码里靠白名单而不是黑名单兜底）
SAFETY_NOTES = {
    0x01: "状态/绑定/登录，探测中只发 bind 前置那一条",
    0x04: "配置读写，含 FOTA 相关字段",
    0x27: "删除音乐（破坏性）",
    0x29: "删除运动计划（破坏性）",
    0xFE: "结束/清空标志（破坏性）",
}

#: 抓包实测的 cmdID → tag 对照（用于探测时选 tag，也用于报告里的对照表）
TAG_BY_CMD = {
    0x01: 1,    # bind 帧（W2/W3）；单字节查询用的是 6，见 TAG_ALT_CMD01
    0x03: 1,    # W3 登录/校验
    0x04: 2,    # W7
    0x05: 2,    # W8
    0x06: 6,    # W11 / W21
    0x07: 6,    # W23
    0x08: 2,    # W9
    0x20: 3,    # W13/W14/W17 请求数据
    0x22: 3,    # W16/W20 请求数据
    0x21: 3,    # 数据块回包
    0x28: 2,    # W12
    0x31: 2,    # W22
    0xFE: 3,    # W15/W18/W19
}
#: cmdID 0x01 在抓包里同时出现过 tag=1（bind，42B 载荷）和 tag=6（1B 查询）
TAG_ALT_CMD01 = 6


def tag_of(cmd: int) -> int:
    """返回探测某 cmdid 时应使用的 tag（来自抓包实测表，查不到就用 1）。"""
    return TAG_BY_CMD.get(cmd, TAG_DEFAULT)


def build_probe_frame(cmd: int, dtype: int, tag: Optional[int] = None) -> bytes:
    """构造一条探测帧：payload 只有一个字节（数据类型）。

    Args:
        cmd: 只允许 PROBE_CMDS 里的值，否则抛 ValueError（白名单保护）。
        dtype: 数据类型字节。
        tag: 不传则按 `tag_of(cmd)` 取。

    Returns:
        完整信封字节（可直接 write 到 0x2AA1）。

    Raises:
        ValueError: cmd 不在白名单内，或 dtype 越界。
    """
    if cmd not in PROBE_CMDS:
        raise ValueError("探测白名单只允许 %s，拒绝发送 cmd=0x%02X"
                         % (["0x%02X" % c for c in PROBE_CMDS], cmd))
    if not 0 <= dtype <= 0xFF:
        raise ValueError("dtype 必须是 0..255")
    return build_excd(cmd, bytes([dtype]), tag=tag_of(cmd) if tag is None else tag)


@dataclass
class ProbeResult:
    """一组探测的结果。"""
    cmd: int
    dtype: int
    tag: int
    sent_hex: str
    raw_len: int = 0
    envelopes: int = 0
    texts: Tuple[str, ...] = ()
    frame_len: int = 0
    resp_cmd: int = -1
    plen: int = -1
    payload: bytes = b""
    checksum_ok: bool = False
    raw_hex: str = ""          # 原始 read 全文（多信封复现用）
    error: str = ""

    @property
    def has_data(self) -> bool:
        """有非空回包（要么带帧且 payload 非空，要么有 extra 文本）。"""
        if self.error:
            return False
        if self.frame_len and len(self.payload) > 0:
            return True
        return bool(self.raw_len)

    def row(self) -> str:
        """markdown 表格一行。"""
        if self.error:
            return "| 0x%02X | 0x%02X | 0x%02X | ERR | - | - | - | %s |" % (
                self.cmd, self.dtype, self.tag, self.error)
        text = self.texts[0] if self.texts else ""
        head = self.payload[:40].hex().upper()
        if len(self.payload) > 40:
            head += "…"
        return "| 0x%02X | 0x%02X | 0x%02X | %s | %d | %d | %s | `%s` |" % (
            self.cmd, self.dtype, self.tag, text or "-", self.frame_len,
            self.plen, "✔" if self.checksum_ok else ("✘" if self.frame_len else "-"),
            head or "-")


#: 数据同步 type → 语义（docs/BLE下行数据解析.md §3.4，反汇编硬证据定名）
DATA_TYPE_NAMES = {
    0x20: "total count 总量计数",
    0x21: "sports data 运动记录",
    0x22: "PLAN sports 计划运动",
    0x23: "HR data 心率",
    0x24: "SLEEP data 睡眠",
    0x25: "STATISTICS 统计",
    0x26: "TIME STEP 时间步数",
}


async def run_fetch_type(addr: str, dtype: int, uid: int = 0,
                         verbose: bool = True) -> int:
    """针对性请求一个数据 type（0x20..0x26），收齐所有分包后结构化解析。

    真机一通即可攻 0x23 心率 / 0x24 睡眠——这两个反汇编证实存在、但抓包从没抓到过的类型。
    与 --probe 的区别：probe 是遍历发现（且 payload 结构未定），这里是精确取一个已知 type。

    Returns: 0=拿到数据并解析; 1=无回包/该 type 无数据; 2=连接或参数错误。
    """
    import time as _time

    if dtype not in DATA_TYPE_NAMES:
        print("不支持的 type 0x%02X（可用 0x20..0x26）" % dtype, file=sys.stderr)
        return 2

    cli = W2Client(addr, verbose=verbose)
    try:
        await cli.connect()
    except Exception as exc:  # noqa: BLE001
        print("连接失败：%s" % exc, file=sys.stderr)
        return 2

    try:
        # ---- bootstrap 最小集 W0-W3 ----
        resp = await cli.sync_version()
        print("bootstrap sync_version -> %s" % (" ".join(resp["texts"]) or "<空>"))
        resp = await cli.sync_time(int(_time.time()), 28800000)
        print("bootstrap sync_time    -> %s" % (" ".join(resp["texts"]) or "<空>"))
        if uid:
            try:
                await cli.bind(uid)
                await cli.login(uid)
                print("bootstrap bind/login(uid=%d) OK" % uid)
            except Exception as exc:  # noqa: BLE001
                print("⚠ bind/login 失败（%s），数据请求可能静默" % exc, file=sys.stderr)
        else:
            print("⚠ 未给 --uid：缺 login 时数据请求会全部静默（实现方案 §5.0）",
                  file=sys.stderr)

        # ---- 0xfe 清空/进入数据模式（真机实测：不加则 0x23/0x24 静默）----
        # 必须把 0xfe 的回包读干净（读到空为止），否则状态机没复位，
        # 后续数据请求会静默。只读一次是不够的。
        await cli._client.write_gatt_char(
            CHAR_TX_UUID, build_excd(0xfe, b"\x00", tag=3), response=True)
        for _ in range(8):
            try:
                _chunk = bytes(await asyncio.wait_for(
                    cli._client.read_gatt_char(CHAR_RX_UUID), timeout=0.5))
            except asyncio.TimeoutError:
                break
            if not _chunk:
                break
        await asyncio.sleep(0.6)

        # ---- 请求指定 type ----
        tag = tag_of(0x20)
        pkt = build_probe_frame(0x20, dtype, tag=tag)
        print("\n请求 type=0x%02X (%s)  cmd=0x20 tag=%d" % (
            dtype, DATA_TYPE_NAMES[dtype], tag))
        print("TX %s" % pkt.hex())
        await cli._client.write_gatt_char(CHAR_TX_UUID, pkt, response=True)

        # ---- 循环读，收齐所有信封 ----
        raw = b""
        empty_streak = 0
        for _ in range(20):
            try:
                chunk = bytes(await asyncio.wait_for(
                    cli._client.read_gatt_char(CHAR_RX_UUID), timeout=0.6))
            except asyncio.TimeoutError:
                chunk = b""
            if not chunk:
                empty_streak += 1
                if empty_streak >= 3:
                    break
                continue
            empty_streak = 0
            raw += chunk
            if verbose:
                print("RX[%d] %s" % (len(raw), chunk.hex()))

        if not raw:
            print("⚠ 无回包：该 type 可能无数据，或缺 bind/login", file=sys.stderr)
            return 1

        # 每个信封里各带一帧；按帧[2]（序号）收集 payload 再拼。
        # 帧头 A0 [1]=总数 [2]=序号（设备回包方向与请求相反，见实现方案 §4）。
        by_seq: dict = {}
        for _text, extra in split_envelopes(raw):
            i = extra.find(b"\xa0")
            if i < 0:
                continue
            fr = extra[i:]
            try:
                p = parse_frame(fr)
            except ValueError:
                continue
            seq = p["total"]   # frame[2] 实为包序号
            by_seq.setdefault(seq, p["payload"])
        payload = b"".join(by_seq[k] for k in sorted(by_seq))

        print("\n收齐 %d 包，组装 payload %d B" % (len(by_seq), len(payload)))
        print("payload: %s" % payload.hex(" "))

        # ---- 结构化解析 ----
        try:
            here = os.path.dirname(os.path.abspath(__file__))
            if here not in sys.path:
                sys.path.insert(0, here)
            import w2_data_parser as dp
            d = dp.parse_payload(payload)
            print("\n=== 结构化解析 ===")
            print(json.dumps(d, ensure_ascii=False, indent=2, default=str))
        except Exception as exc:  # noqa: BLE001
            print("⚠ 解析失败：%s" % exc, file=sys.stderr)
        return 0
    finally:
        await cli.disconnect()


async def run_probe(addr: str, out_path: str, uid: int = 0,
                    verbose: bool = True) -> int:
    """真机探测：cmd × dtype 遍历，把结果写成 markdown 报告。

    Args:
        addr: 手表 BLE 地址。
        out_path: 报告输出路径。
        uid: 绑定时用的用户 id（0 表示跳过 bind）。
        verbose: 是否实时打印。

    Returns:
        进程退出码：0 = 跑完；1 = 中途因设备异常中止；2 = 连接失败。
    """
    import time as _time

    results: List[ProbeResult] = []
    started = _time.time()
    aborted = ""
    version = ""
    cli = W2Client(addr, verbose=verbose)

    try:
        await cli.connect()
    except Exception as exc:  # noqa: BLE001
        print("连接失败：%s" % exc, file=sys.stderr)
        return 2

    try:
        # ---- 前置：版本 + 对时 +（可选）绑定 ----
        resp = await cli.sync_version()
        version = " ".join(resp["texts"])
        print("前置 sync_version -> %s" % (version or "<无回包>"))

        resp = await cli.sync_time(int(_time.time()), 28800000)
        print("前置 sync_time    -> %s" % (" ".join(resp["texts"]) or "<无回包>"))

        if uid:
            try:
                resp = await cli.bind(uid)
                print("前置 bind(uid=%d)  -> %s" % (uid, " ".join(resp["texts"]) or "<无回包>"))
            except Exception as exc:  # noqa: BLE001
                print("⚠ bind 失败（%s），继续探测" % exc, file=sys.stderr)
            try:
                resp = await cli.login(uid)
                print("前置 login(uid=%d) -> %s" % (uid, " ".join(resp["texts"]) or "<无回包>"))
            except Exception as exc:  # noqa: BLE001
                print("⚠ login 失败（%s），继续探测" % exc, file=sys.stderr)
        else:
            print("⚠ 未提供 --uid：跳过 bind/login。真机实测缺这两步时数据请求会**全部静默**，"
                  "探测结果将没有意义，请带 --uid 重跑。", file=sys.stderr)

        # ---- 探测主体 ----
        total = len(PROBE_CMDS) * len(PROBE_TYPES)
        n = 0
        empty_streak = 0
        for cmd in PROBE_CMDS:
            for dtype in PROBE_TYPES:
                n += 1
                pkt = build_probe_frame(cmd, dtype)
                tag = tag_of(cmd)
                res = ProbeResult(cmd=cmd, dtype=dtype, tag=tag, sent_hex=pkt.hex())
                try:
                    raw = await cli.write_read_short(
                        pkt, timeout=PROBE_TIMEOUT, retries=PROBE_RETRY)
                    res.raw_len = len(raw)
                    res.raw_hex = raw.hex().upper()
                    info = parse_response(raw)
                    res.envelopes = len(info["envelopes"])
                    res.texts = tuple(info["texts"])
                    if info["parsed"]:
                        p = info["parsed"]
                        res.frame_len = p["frame_len"]
                        res.resp_cmd = p["cmdid"]
                        res.plen = p["plen"]
                        res.payload = p["payload"]
                        res.checksum_ok = p["ok"]
                except Exception as exc:  # noqa: BLE001
                    res.error = type(exc).__name__

                results.append(res)
                if verbose:
                    print("[%3d/%d] %s" % (n, total, res.row()))

                if res.error or (res.raw_len == 0 and not res.envelopes):
                    empty_streak += 1
                    if empty_streak > PROBE_ABORT_EMPTY:
                        aborted = ("连续 %d 组无任何回包（cmd=0x%02X type=0x%02X），"
                                   "判定设备异常，已停止探测"
                                   % (empty_streak, cmd, dtype))
                        print("\n!! " + aborted, file=sys.stderr)
                        break
                else:
                    empty_streak = 0
                await asyncio.sleep(PROBE_GAP)
            if aborted:
                break
    finally:
        try:
            await cli.disconnect()
        except Exception:  # noqa: BLE001
            pass

    elapsed = _time.time() - started
    report = render_probe_report(addr, version, results, elapsed, aborted,
                                 len(PROBE_CMDS) * len(PROBE_TYPES))
    with open(out_path, "w", encoding="utf-8") as fh:
        fh.write(report)
    print("\n" + "=" * 78)
    print("探测完成：%d/%d 组，耗时 %.1fs，有数据 %d 组"
          % (len(results), len(PROBE_CMDS) * len(PROBE_TYPES), elapsed,
             sum(1 for r in results if r.has_data)))
    print("报告已写入 %s" % out_path)
    print("=" * 78)
    return 1 if aborted else 0


def render_probe_report(addr: str, version: str, results: Sequence[ProbeResult],
                        elapsed: float, aborted: str, planned: int) -> str:
    """把探测结果渲染成 markdown。

    多信封长响应的处理：表格里只放前 40 字节 + `frame_len`/`envelopes` 两列，
    完整 hex 统一放到文末「附录 A：完整回包」，这样表格不会被打散也不丢数据。
    """
    import time as _time

    hits = [r for r in results if r.has_data]
    lines: List[str] = []
    lines.append("# W2 数据探测报告")
    lines.append("")
    lines.append("| 项 | 值 |")
    lines.append("|---|---|")
    lines.append("| 设备 | `%s` |" % addr)
    lines.append("| 时间 | %s |" % _time.strftime("%Y-%m-%d %H:%M:%S"))
    lines.append("| 固件版本 | `%s` |" % (version or "<未取到>"))
    lines.append("| 计划探测 | %d 组（cmd × type） |" % planned)
    lines.append("| 实际完成 | %d 组 |" % len(results))
    lines.append("| 耗时 | %.1f s |" % elapsed)
    lines.append("| 有非空回包 | **%d 组** |" % len(hits))
    if aborted:
        lines.append("| 中止原因 | ⚠ %s |" % aborted)
    lines.append("")
    lines.append("> 探测只发「读类」命令 `cmd 0x20 / 0x22`（payload 单字节 = 数据类型），")
    lines.append("> 删除/解绑/写配置/FOTA 一律不在白名单内（`build_probe_frame` 会直接抛异常）。")
    lines.append("")

    lines.append("## 1. 可用数据类型（有非空回包）")
    lines.append("")
    if hits:
        lines.append("| cmd | type | 回包 cmd | 帧长 | payload_len | payload 前 40B |")
        lines.append("|---|---|---|---|---|---|")
        for r in hits:
            lines.append("| 0x%02X | 0x%02X | 0x%02X | %d | %d | `%s` |"
                         % (r.cmd, r.dtype, r.resp_cmd, r.frame_len, r.plen,
                            r.payload[:40].hex().upper()))
    else:
        lines.append("（无）")
    lines.append("")

    lines.append("## 2. 全量结果")
    lines.append("")
    lines.append("| cmd | type | tag | 回包文本 | 帧长 | plen | chk | payload 前 40B |")
    lines.append("|---|---|---|---|---|---|---|---|")
    for r in results:
        lines.append(r.row())
    lines.append("")

    lines.append("## 3. `cmdID → tag` 对照表")
    lines.append("")
    lines.append("| cmdID | 抓包实测 tag | 探测时用的 tag | 来源 |")
    lines.append("|---|---|---|---|")
    for cmd in sorted(TAG_BY_CMD):
        src = "capture_writes.json"
        if cmd in PROBE_CMDS:
            src = "capture + 本次探测"
        lines.append("| 0x%02X | %d | %d | %s |"
                     % (cmd, TAG_BY_CMD[cmd], tag_of(cmd), src))
    lines.append("")
    lines.append("> `cmd 0x01` 在抓包里出现过两个 tag：**1**（bind，42B 载荷）与 **6**（1B 查询）。")
    lines.append("> 姑且认为 tag 与「载荷形态」相关而非与 cmd 相关 —— 待更多样本归纳。")
    lines.append("")

    long_hits = [r for r in results
                 if r.envelopes > 1 or r.frame_len > 60 or r.raw_len > 96]
    lines.append("## 附录 A：完整回包（多信封 / 长响应）")
    lines.append("")
    if long_hits:
        lines.append("共 %d 组回包超过 1 个信封或超过 60 字节。" % len(long_hits))
        lines.append("")
        for r in long_hits:
            lines.append("### cmd=0x%02X type=0x%02X" % (r.cmd, r.dtype))
            lines.append("")
            lines.append("- 原始 read 长度：%d B，信封数：%d" % (r.raw_len, r.envelopes))
            lines.append("- 帧长：%d B，payload_len：%d，校验：%s"
                         % (r.frame_len, r.plen, "OK" if r.checksum_ok else "FAIL"))
            lines.append("")
            lines.append("```")
            lines.append("发送: " + r.sent_hex.upper())
            lines.append("原始 read (%d B, %d 信封):" % (r.raw_len, r.envelopes))
            for off in range(0, len(r.raw_hex), 64):
                lines.append("  " + r.raw_hex[off:off + 64])
            lines.append("帧 payload (%d B):" % len(r.payload))
            for off in range(0, len(r.payload.hex().upper()), 64):
                lines.append("  " + r.payload.hex().upper()[off:off + 64])
            lines.append("```")
            lines.append("")
    else:
        lines.append("（本次没有多信封回包）")
        lines.append("")
    return "\n".join(lines) + "\n"


def dry_run_probe(uid: int = 0, verbose: bool = True) -> int:
    """只打印将要发送的 94 组帧，不连设备。"""
    print("=" * 78)
    print("--probe --dry-run：只打印将要发送的帧，不连接设备")
    print("=" * 78)
    if uid:
        print("前置 bind(uid=%d):" % uid)
        print("  " + build_excd(0x01, build_bind_payload(uid), tag=1).hex().upper())
    print()
    n = 0
    for cmd in PROBE_CMDS:
        print("--- cmd=0x%02X (tag=%d) ---" % (cmd, tag_of(cmd)))
        for dtype in PROBE_TYPES:
            n += 1
            pkt = build_probe_frame(cmd, dtype)
            if verbose:
                print("[%3d] type=0x%02X  %s" % (n, dtype, pkt.hex().upper()))
    print()
    print("合计 %d 组（%d 个 cmd × %d 个 type），单帧长度 %d B"
          % (n, len(PROBE_CMDS), len(PROBE_TYPES), len(build_probe_frame(PROBE_CMDS[0], 1))))
    est_lo = n * (PROBE_GAP + 0.12)
    est_hi = n * (PROBE_GAP + PROBE_TIMEOUT * (PROBE_RETRY + 1))
    print("真机预计耗时：%.0f s ~ %.0f s（每组 gap %.0fms + 读写）"
          % (est_lo, est_hi, PROBE_GAP * 1000))
    return 0


# ---------------------------------------------------------------------------
# 真机重放回归（--replay）：按官方抓包顺序重放 24 条，与 replay_results.json 比对
# ---------------------------------------------------------------------------

REPLAY_FILE = "replay_results.json"
REPLAY_GAP = 0.12          # 重放时每条之间 sleep（秒）

#: 真机消融确定的最小 bootstrap 集（W0/W1/W2/W3）+ 判据帧（W13）
#: 依据 docs/Gadgetbridge接入_实现方案.md §5.0 / §10.5
MINIMAL_BOOTSTRAP: Tuple[int, ...] = (0, 1, 2, 3)
MINIMAL_PROBE_IDX = 13

#: 重放比对结论。真机状态会变（payload 是实时数据），所以不能要求逐字节相同。
VERDICT_SAME = "SAME"      # 长度与信封文本都一致
VERDICT_OK = "OK"          # 都非空、帧校验通过（数据本身不同）
VERDICT_DIFF = "DIFF"      # 都非空但长度/文本不同（仍可用，仅记录）
VERDICT_MISS = "MISS"      # 期望有回包，实际空读 —— 回归失败
VERDICT_EXTRA = "EXTRA"    # 期望空读，实际有回包（行为变化，仅记录）
VERDICT_ERR = "ERR"        # 发送/读取异常 —— 回归失败


@dataclass
class ReplayItem:
    """重放计划里的一条。"""
    idx: int
    sent_hex: str
    expect_len: int = -1
    expect_text: str = ""

    @property
    def sent_len(self) -> int:
        return len(self.sent_hex) // 2


def load_replay_plan(capture_name: str = "capture_writes.json",
                     replay_name: str = REPLAY_FILE) -> Tuple[List[ReplayItem], str]:
    """加载重放计划：以抓包写入为准，用 replay_results.json 补期望值。

    Returns:
        (计划列表, 错误信息)。错误信息为空表示一切正常。
    """
    writes = _load_capture(capture_name)
    if not writes:
        return [], "找不到 %s（重放需要官方抓包）" % capture_name
    results = _load_capture(replay_name)
    by_idx = {}
    for row in results:
        try:
            by_idx[int(row.get("idx", -1))] = row
        except (TypeError, ValueError):
            continue
    plan: List[ReplayItem] = []
    for i, hexstr in enumerate(writes):
        item = ReplayItem(idx=i, sent_hex=hexstr.lower())
        row = by_idx.get(i)
        if row:
            item.expect_len = int(row.get("resp_len", -1))
            resp = row.get("resp") or ""
            if resp:
                info = parse_response(bytes.fromhex(resp))
                item.expect_text = info["texts"][0] if info["texts"] else ""
        plan.append(item)
    return plan, ("" if results else "缺少 %s，比对将退化为「只报长度」" % replay_name)


def _parse_idx_list(text: str) -> Tuple[int, ...]:
    """把 "4,5,12" 解析成 (4, 5, 12)；空串返回空元组。"""
    out = []
    for part in (text or "").split(","):
        part = part.strip()
        if not part:
            continue
        try:
            out.append(int(part, 0))
        except ValueError:
            raise ValueError("--replay-skip 只接受整数列表，收到 %r" % part)
    return tuple(out)


def judge_replay(item: ReplayItem, raw: bytes) -> Tuple[str, str]:
    """判定一条重放结果。

    Args:
        item: 期望值。
        raw: 实际读到的字节。

    Returns:
        (结论码, 说明)。结论码见 VERDICT_*。
    """
    got_len = len(raw)
    expect_has = item.expect_len > 0
    got_has = got_len > 0
    if not expect_has and not got_has:
        return VERDICT_SAME, "两侧都空读（官方亦如此）"
    if expect_has and not got_has:
        return VERDICT_MISS, "期望 %d B，实际空读" % item.expect_len
    if not expect_has and got_has:
        return VERDICT_EXTRA, "期望空读，实际 %d B" % got_len
    info = parse_response(raw)
    text = info["texts"][0] if info["texts"] else ""
    parsed = info["parsed"]
    if parsed is not None and not parsed["ok"]:
        return VERDICT_ERR, "帧校验和错（%02X≠%02X）" % (parsed["chksum"], parsed["expect"])
    if got_len == item.expect_len and text == item.expect_text:
        return VERDICT_SAME, "%d B `%s`" % (got_len, text)
    if parsed is not None:
        return VERDICT_OK, ("%d B `%s` cmd=%02X（期望 %d B `%s`，数据不同属正常）"
                            % (got_len, text, parsed["cmdid"], item.expect_len, item.expect_text))
    return VERDICT_DIFF, "%d B `%s`（期望 %d B `%s`）" % (got_len, text, item.expect_len,
                                                         item.expect_text)


def check_minimal_set(plan: Sequence[ReplayItem]) -> List[Tuple[bool, str, str]]:
    """校验「最小 bootstrap 集」的结构：W0/W1/W2/W3 + W13。

    这条断言的作用：以后若有人改动 capture_writes.json 或最小集常量，
    立刻能在 `--replay --dry-run` 里发现（不需要真机）。

    Returns:
        [(是否通过, 检查名, 说明), ...]
    """
    out: List[Tuple[bool, str, str]] = []
    by_idx = {it.idx: it for it in plan}
    need = list(MINIMAL_BOOTSTRAP) + [MINIMAL_PROBE_IDX]
    missing = [i for i in need if i not in by_idx]
    out.append((not missing, "最小集条目齐全",
                "W%s" % "/W".join("%02d" % i for i in need) if not missing
                else "缺 W%s" % ",".join("%02d" % i for i in missing)))
    if missing:
        return out

    # 逐条结构断言
    expect = {
        0: ("SYNC REQV", None, None),
        1: ("SYNC ", None, None),
        2: ("EXCD", 0x01, 42),
        3: ("EXCD", 0x03, 42),
        MINIMAL_PROBE_IDX: ("EXCD", 0x20, 1),
    }
    for idx in need:
        it = by_idx[idx]
        try:
            raw = bytes.fromhex(it.sent_hex)
        except ValueError:
            out.append((False, "W%02d 最小集帧可解析" % idx, "hex 非法"))
            continue
        if raw[:4] != MAGIC:
            out.append((False, "W%02d 最小集帧可解析" % idx, "缺 F0F0F0F1"))
            continue
        length = int.from_bytes(raw[4:8], "big")
        text = raw[8:8 + length].split(b"\x00")[0].decode("latin-1")
        frame = raw[8 + length:]
        head, want_cmd, want_plen = expect[idx]
        if not text.startswith(head):
            out.append((False, "W%02d 最小集文本前缀" % idx,
                        "期望以 %r 开头，实际 %r" % (head, text)))
            continue
        if want_cmd is None:
            out.append((True, "W%02d 最小集结构" % idx, "文本命令 %d B" % len(raw)))
            continue
        parsed = None
        try:
            parsed = parse_frame(frame)
        except ValueError as exc:
            out.append((False, "W%02d 最小集结构" % idx, "帧解析失败：%s" % exc))
            continue
        ok = (parsed["cmdid"] == want_cmd and parsed["plen"] == want_plen
              and parsed["ok"] and parsed["cur"] == 1 and parsed["total"] == 1)
        out.append((ok, "W%02d 最小集结构" % idx,
                    "cmd=%02X plen=%d chk=%s" % (parsed["cmdid"], parsed["plen"],
                                                 "OK" if parsed["ok"] else "BAD")
                    if ok else
                    "期望 cmd=%02X plen=%d，实际 cmd=%02X plen=%d chk=%s"
                    % (want_cmd, want_plen, parsed["cmdid"], parsed["plen"],
                       "OK" if parsed["ok"] else "BAD")))
    return out


def check_replay_offline(capture_name: str = "capture_writes.json",
                         replay_name: str = REPLAY_FILE) -> int:
    """`--replay --dry-run`：不连设备，只做结构自检 + 打印重放计划。"""
    plan, warn = load_replay_plan(capture_name, replay_name)
    lines: List[str] = []
    fails = 0

    def emit(ok: bool, name: str, detail: str = "") -> None:
        nonlocal fails
        if not ok:
            fails += 1
        lines.append("[%s] %-40s %s" % ("PASS" if ok else "FAIL", name, detail))

    print("=" * 78)
    print("重放结构自检（不连设备）")
    print("=" * 78)
    if warn:
        print("⚠ " + warn)
    emit(bool(plan), "抓包写入可加载", "%d 条" % len(plan))
    if not plan:
        for line in lines:
            print(line)
        return 1
    with_resp = sum(1 for it in plan if it.expect_len > 0)
    emit(with_resp > 0, "期望回包条目", "%d 条有回包 / %d 条空读" % (with_resp, len(plan) - with_resp))

    print("\n%-3s %-4s %-5s %-12s %s" % ("idx", "sent", "resp", "期望文本", "结论"))
    for it in plan:
        try:
            ok = bytes.fromhex(it.sent_hex)[:4] == MAGIC
        except ValueError:
            ok = False
        emit(ok, "W%02d 发送帧是合法信封" % it.idx, "%d B" % it.sent_len)
        print("%-3d %-4d %-5s %-12s %s" % (
            it.idx, it.sent_len,
            str(it.expect_len) if it.expect_len >= 0 else "?",
            it.expect_text or "<空读>",
            "信封合法" if ok else "!! 非法"))

    # 用录制的真实回包反过来考 judge_replay()：期望与输入同源，结论必须是 SAME/EXTRA
    results = _load_capture(replay_name)
    judged = 0
    for row in results:
        idx = int(row.get("idx", -1))
        if not (0 <= idx < len(plan)):
            continue
        resp = row.get("resp") or ""
        got = bytes.fromhex(resp) if resp else b""
        code, detail = judge_replay(plan[idx], got)
        judged += 1
        emit(code in (VERDICT_SAME, VERDICT_EXTRA), "judge_replay(W%02d) 判定自洽" % idx, code)
        if code not in (VERDICT_SAME, VERDICT_EXTRA):
            print("    !! %s %s" % (code, detail))

    # 判定矩阵自检：五种结论各造一个样本，必须判对
    if results:
        probe_item = next((it for it in plan if it.expect_len > 0), None)
        by_idx = {int(r.get("idx", -1)): r for r in results}
        good = b""
        if probe_item is not None:
            rec = by_idx.get(probe_item.idx) or {}
            good = bytes.fromhex(rec.get("resp") or "")
        empty_item = next((it for it in plan if it.expect_len == 0), None)
        if probe_item and good:
            emit(judge_replay(probe_item, good)[0] == VERDICT_SAME,
                 "判定矩阵 SAME", "录制回包应判 SAME")
            # 只有带 0xA0 帧的回包才有累加和，挑一条 EXCD 的来做 ERR
            frame_item = next((it for it in plan if it.expect_text.startswith("EXCD")
                               and it.expect_len > 0), None)
            if frame_item is not None:
                rec2 = by_idx.get(frame_item.idx) or {}
                frame_raw = bytes.fromhex(rec2.get("resp") or "")
                corrupt = bytearray(frame_raw)
                corrupt[-1] ^= 0xFF
                emit(judge_replay(frame_item, bytes(corrupt))[0] == VERDICT_ERR,
                     "判定矩阵 ERR", "翻转帧校验字节应判 ERR")
            emit(judge_replay(probe_item, b"")[0] == VERDICT_MISS,
                 "判定矩阵 MISS", "期望有回包却空读应判 MISS")
        if empty_item and good:
            emit(judge_replay(empty_item, good)[0] == VERDICT_EXTRA,
                 "判定矩阵 EXTRA", "期望空读却有回包应判 EXTRA")

    # 最小集断言：W0/W1/W2/W3 + W13（§5.0 / §10.5）
    for ok, name, detail in check_minimal_set(plan):
        emit(ok, name, detail)

    # 绑定载荷构造器必须能整包复现抓包 W2/W3（§5.3）
    by_idx = {it.idx: it for it in plan}
    if 2 in by_idx and 3 in by_idx:
        pay = build_bind_payload(43630099, "Xiaomi 13 ", 0x7EFF53F66D6E5C18)
        emit(build_excd(0x01, pay, 1).hex() == by_idx[2].sent_hex,
             "build_bind_payload 复现 W2", "%d B 载荷" % len(pay))
        emit(build_excd(0x03, pay, 1).hex() == by_idx[3].sent_hex,
             "build_bind_payload 复现 W3(login)")

    print()
    for line in lines:
        print(line)
    print("\n" + "-" * 78)
    print("结构自检：%d 项（含 %d 条 judge_replay 自洽 + 最小集断言），%d 项 FAIL；"
          "计划重放 %d 条（预计 %.1f s）"
          % (len(lines), judged, fails, len(plan), len(plan) * REPLAY_GAP))
    print("-" * 78)
    return 0 if fails == 0 else 1


async def run_replay(addr: str, out_path: str = "replay_live.json",
                     capture_name: str = "capture_writes.json",
                     replay_name: str = REPLAY_FILE,
                     upto: int = 0, skip: Sequence[int] = ()) -> int:
    """真机重放：按抓包顺序发 24 条，逐条与 replay_results.json 比对。

    Returns:
        0 = 没有 MISS/ERR（允许 SAME/OK/DIFF/EXTRA）；1 = 有回归；2 = 连接失败。
    """
    plan, warn = load_replay_plan(capture_name, replay_name)
    if not plan:
        print(warn or "无可重放内容", file=sys.stderr)
        return 2
    if upto > 0:
        plan = plan[:upto]
    if skip:
        skip_set = set(skip)
        plan = [it for it in plan if it.idx not in skip_set]
    if warn:
        print("⚠ " + warn)
    if upto or skip:
        print("（消融模式：实际发送 %d 条：%s）"
              % (len(plan), ",".join("W%02d" % it.idx for it in plan)))

    cli = W2Client(addr, verbose=False)
    try:
        await cli.connect()
    except Exception as exc:  # noqa: BLE001
        print("连接失败：%s" % exc, file=sys.stderr)
        return 2

    rows: List[dict] = []
    print("=" * 78)
    print("%-3s %-4s %-5s %-9s %s" % ("idx", "sent", "resp", "结论", "说明"))
    print("=" * 78)
    try:
        for it in plan:
            raw = b""
            err = ""
            try:
                raw = await cli.write_read_short(bytes.fromhex(it.sent_hex),
                                                 timeout=0.6, retries=2)
            except Exception as exc:  # noqa: BLE001
                err = "%s: %s" % (type(exc).__name__, exc)
            if err:
                code, detail = VERDICT_ERR, err
            else:
                code, detail = judge_replay(it, raw)
            rows.append({
                "idx": it.idx,
                "sent_len": it.sent_len,
                "sent": it.sent_hex,
                "resp_len": len(raw),
                "resp": raw.hex(),
                "expect_len": it.expect_len,
                "expect_text": it.expect_text,
                "verdict": code,
                "detail": detail,
            })
            print("%-3d %-4d %-5d %-9s %s" % (it.idx, it.sent_len, len(raw), code, detail))
            await asyncio.sleep(REPLAY_GAP)
    finally:
        try:
            await cli.disconnect()
        except Exception:  # noqa: BLE001
            pass

    counts = {}
    for r in rows:
        counts[r["verdict"]] = counts.get(r["verdict"], 0) + 1
    bad = counts.get(VERDICT_MISS, 0) + counts.get(VERDICT_ERR, 0)
    print("\n" + "-" * 78)
    print("汇总：" + "，".join("%s=%d" % (k, counts[k]) for k in
                              (VERDICT_SAME, VERDICT_OK, VERDICT_DIFF,
                               VERDICT_EXTRA, VERDICT_MISS, VERDICT_ERR) if k in counts))
    print("通过率：%d/%d 非空回包一致（MISS/ERR 视为回归）"
          % (len(rows) - bad, len(rows)))
    print("-" * 78)

    with open(out_path, "w", encoding="utf-8") as fh:
        json.dump(rows, fh, ensure_ascii=False, indent=2)
    print("本次实际结果已写入 %s" % out_path)
    return 0 if bad == 0 else 1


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
        ("W2  绑定 uid=43630099", build_excd(0x01, build_bind_payload(43630099), tag=1)),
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

    # E 组不计入 A~C 的 51 项，单独一行（避免和既有基线混淆）
    ok_e, msg_e = _selfcheck_report()
    print("[%s] E  离线报告渲染自检（含多信封长响应）           %s"
          % ("PASS" if ok_e else "FAIL", msg_e))
    if not ok_e:
        fails += 1

    print("\n" + "-" * 78)
    total = len(lines)
    print("结果：%d 项检查，%d 项 FAIL" % (total, fails))
    print("-" * 78)
    return 0 if fails == 0 else 1


def _selfcheck_report() -> Tuple[bool, str]:
    """离线验证探测报告渲染：不改设备、不需要 bleak。

    覆盖三件事：正常行、错误行、以及**多信封长响应**落到附录 A。
    """
    long_payload = bytes(range(91))
    raw = build_envelope("EXCD 132", b"band_sender band_receiver 0 100 "
                         + build_frame(0x21, long_payload, tag=3))
    info = parse_response(raw)
    parsed = info["parsed"] or {}
    results = [
        ProbeResult(cmd=0x20, dtype=0x20, tag=3, sent_hex="aabb",
                    raw_len=len(raw), envelopes=len(info["envelopes"]),
                    texts=tuple(info["texts"]), frame_len=parsed.get("frame_len", 0),
                    resp_cmd=parsed.get("cmdid", -1), plen=parsed.get("plen", -1),
                    payload=parsed.get("payload", b""),
                    checksum_ok=parsed.get("ok", False),
                    raw_hex=raw.hex().upper()),
        ProbeResult(cmd=0x20, dtype=0x01, tag=3, sent_hex="ccdd"),          # 空回包
        ProbeResult(cmd=0x22, dtype=0x02, tag=3, sent_hex="eeff",
                    error="TimeoutError"),                                   # 异常行
    ]
    try:
        report = render_probe_report("AA:BB:CC:DD:EE:FF", "VERN 3 350", results,
                                     12.3, "", 94)
    except Exception as exc:  # noqa: BLE001
        return False, "渲染抛异常：%s" % exc
    need = ["# W2 数据探测报告", "可用数据类型", "## 2. 全量结果",
            "附录 A：完整回包", "tag` 对照表", "0x20", "TimeoutError",
            "原始 read (%d B" % len(raw),
            long_payload.hex().upper()[:64]]
    missing = [k for k in need if k not in report]
    if missing:
        return False, "报告缺字段：%s" % missing
    return True, "3 行（正常/空/异常）+ 多信封附录 OK，%d 字节" % len(report)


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
    parser = argparse.ArgumentParser(description="W2 手表 BLE 客户端（抓包回环 + 真机 + 数据探测）")
    parser.add_argument("--demo", action="store_true", help="只做构造与抓包逐字节比对")
    parser.add_argument("--addr", help="手表 BLE 地址，例如 AA:BB:CC:DD:EE:FF")
    parser.add_argument("--all", action="store_true", help="真机模式下多跑几条业务帧")
    parser.add_argument("--probe", action="store_true",
                        help="数据探测：遍历 cmd 0x20/0x22 × type 0x01..0x2F，输出 probe_report.md")
    parser.add_argument("--dry-run", action="store_true",
                        help="配合 --probe：只打印将要发送的帧，不连设备")
    parser.add_argument("--probe-dry-run", action="store_true",
                        help="等价于 --probe --dry-run")
    parser.add_argument("--uid", type=int, default=0,
                        help="探测前置 bind 用的用户 id（0 = 跳过 bind）")
    parser.add_argument("--report", default="probe_report.md",
                        help="探测报告输出路径（默认 probe_report.md）")
    parser.add_argument("--replay", action="store_true",
                        help="按官方抓包顺序重放 24 条，与 replay_results.json 比对")
    parser.add_argument("--replay-out", default="replay_live.json",
                        help="重放实际结果输出路径（默认 replay_live.json）")
    parser.add_argument("--replay-upto", type=int, default=0, metavar="N",
                        help="只重放前 N 条（bootstrap 消融用）")
    parser.add_argument("--replay-skip", default="", metavar="4,5",
                        help="跳过指定 idx，逗号分隔（bootstrap 消融用）")
    parser.add_argument("--fetch-type", type=lambda s: int(s, 0), metavar="TYPE",
                        help="针对性请求一个数据 type（0x20..0x26，如 0x23 心率/0x24 睡眠；"
                             "也接受十进制），收齐分包后结构化解析；配合 --dry-run 只打印将发的帧")
    args = parser.parse_args(argv)

    probe = args.probe or args.probe_dry_run or args.dry_run
    dry = args.dry_run or args.probe_dry_run

    # 0a) fetch-type + 干跑：打印将发的帧，不连设备
    if args.fetch_type is not None and dry:
        dt = args.fetch_type
        if dt not in DATA_TYPE_NAMES:
            print("不支持的 type 0x%02X（可用 0x20..0x26）" % dt, file=sys.stderr)
            return 2
        pkt = build_probe_frame(0x20, dt, tag=tag_of(0x20))
        print("--fetch-type 0x%02X (%s) --dry-run：将发送" % (dt, DATA_TYPE_NAMES[dt]))
        print("TX %s" % pkt.hex(" "))
        return 0

    # 0b) fetch-type + 地址：连真机针对性取一个 type
    if args.fetch_type is not None and args.addr and not dry:
        try:
            return asyncio.run(run_fetch_type(args.addr, args.fetch_type,
                                              uid=args.uid))
        except ImportError:
            print("缺少 bleak：pip install bleak", file=sys.stderr)
            return 2
        except Exception as exc:  # noqa: BLE001
            print("真机连接失败：%s" % exc, file=sys.stderr)
            return 2

    # 0) 重放 + 干跑：只做结构自检
    if args.replay and dry:
        return check_replay_offline()

    # 1) 探测 + 干跑：不连设备
    if probe and dry:
        return dry_run_probe(uid=args.uid)

    # 2) 纯 --demo
    if args.demo and not probe:
        return run_demo()

    # 3) 没有地址：演示模式
    if not args.addr:
        print("未指定 --addr，自动进入 --demo 模式")
        print("（数据探测用法：--addr <MAC> --probe --uid <id>）\n")
        return run_demo()

    try:
        if args.replay:
            return asyncio.run(run_replay(args.addr, args.replay_out,
                                          upto=args.replay_upto,
                                          skip=_parse_idx_list(args.replay_skip)))
        if probe:
            return asyncio.run(run_probe(args.addr, args.report, uid=args.uid))
        return asyncio.run(run_live(args.addr, args.all))
    except ImportError:
        print("缺少 bleak：pip install bleak", file=sys.stderr)
        return 2
    except Exception as exc:  # noqa: BLE001 - 真机环境异常一律打印后回退到 demo
        print("真机连接失败：%s" % exc, file=sys.stderr)
        if probe or args.replay:
            return 2
        print("回退到 --demo 模式\n", file=sys.stderr)
        return run_demo()


if __name__ == "__main__":
    raise SystemExit(main())
