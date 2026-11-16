#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""w2_ble_proto.py —— 斐讯 W2 手表 BLE 协议参考实现（纯标准库、不依赖设备）。

协议字节级规格见 docs/Gadgetbridge接入_W2协议规格.md。三层：
  L1 信封   F0F0F0F1 + len(u32 BE) + ASCII 文本 + NUL
  L2 业务帧 0xA0 + 分包头(6B) + payload + 累加和
  L3 载荷表 512 字节/条目；op@+5、数据@+7、len(u16 LE)@+0x408+2i、count@+0x40C

用法：
  python tools/w2_ble_proto.py --selftest     # 自测（含 ACK 回归比对）
  python tools/w2_ble_proto.py --demo         # 打印五条关键报文的 hex

置信度标记与规格文档一致：【证】反汇编实证 /【推】推断 /【未】待真机验证。
"""

import struct
import sys

# ----------------------------------------------------------------------------
# 常量（证据见规格文档 §2/§3/§4）
# ----------------------------------------------------------------------------
ENVELOPE_MAGIC = b"\xF0\xF0\xF0\xF1"     # 【证】libCommand.so 0x1170
FRAME_SYNC     = 0xA0                    # 【证】_mmi_bt_recv_cb：buf[0] & 0xF0
FRAME_MAX_LEN  = 120                     # 【证】单帧 ≤ 120 字节

# cmdID（L2 帧 subcmd 字段 / 信封路由层给出）【证】0x080AC744
CMD_BIND       = 0x01   # 绑定/解绑/登录
CMD_COMMON     = 0x02   # 通用 subcmd 分发
CMD_SYNC       = 0x03   # 数据同步
CMD_FOTA       = 0x04
CMD_EPO        = 0x05
CMD_WATCHFACE  = 0x06
CMD_MODE_SW    = 0x07
CMD_ECHO       = 0xDD

# 绑定类 op（payload[5]）【证】0x080ADA04
BIND_OP_BIND   = 1
BIND_OP_LOGIN  = 2
BIND_OP_UNBIND = 3

# 通用 subcmd（payload[5]，TBH 0x080ACE16）【证】附录 A
SUB_TIME       = 0x01
SUB_USER_INFO  = 0x04
SUB_HIGH_SPEED = 0x10
SUB_WEATHER    = 0x21
SUB_WIFI_START = 0x22
SUB_SPP_TRANS  = 0x31

# 载荷表布局【证】0x080ADA04 / 0x080ACD60
ENTRY_STRIDE   = 0x200
ENTRY_OP_OFF   = 0x05
ENTRY_DATA_OFF = 0x07
LEN_TBL_OFF    = 0x408
LEN_TBL_STRIDE = 2
COUNT_OFF      = 0x40C
MIN_PAYLOAD    = COUNT_OFF + 1           # 单条目最小表长

# 时间字段序候选（规格 §5.4，【未】待真机二分）
TIME_FMT_LE = "le"   # 候选 A：utc u32 LE + tz i16 LE（推荐）
TIME_FMT_BE = "be"   # 候选 B：utc u32 BE + tz i16 BE

# 载荷表锚点在 L2 帧内的两个候选（规格 §4 ⚠）
ANCHOR_BUF6 = 6      # 单帧路径代码事实：memcpy(dst, buf+6, len-7)
ANCHOR_BUF8 = 8      # 多帧路径：从 buf[8] 起拼


# ----------------------------------------------------------------------------
# L3 载荷表
# ----------------------------------------------------------------------------
def checksum(data):
    """累加和 = Σ 所有字节 & 0xFF（初值 0，无取反）。

    【证】0x080AC5C8：接收侧对 buf[0..len-2] 求和，与 buf[buf[5]+6] 比较；
         0x080AC8D0：ACK 侧对 buf[0..5] 求和写入 buf[6]。
    """
    return sum(data) & 0xFF


def build_payload_table(entries):
    """构造 L3 载荷表。

    entries: [(op, data_bytes), ...]，最多 2 条（len 表 0x408..0x40B 只容 2 项）。
    返回：至少 MIN_PAYLOAD 字节的表。
    """
    if not entries:
        raise ValueError("entries 不能为空")
    if len(entries) > 2:
        raise ValueError("最多 2 条目（len 表只有 4 字节）")

    size = LEN_TBL_OFF + LEN_TBL_STRIDE * len(entries)
    size = max(size, MIN_PAYLOAD)
    table = bytearray(size)

    for i, (op, data) in enumerate(entries):
        base = i * ENTRY_STRIDE
        table[base + ENTRY_OP_OFF] = op & 0xFF
        table[base + ENTRY_DATA_OFF:base + ENTRY_DATA_OFF + len(data)] = data
        # u16 小端（ldrh 直读，非 App 打包侧的 BE）
        struct.pack_into("<H", table, LEN_TBL_OFF + LEN_TBL_STRIDE * i,
                         len(data) & 0xFFFF)
    table[COUNT_OFF] = len(entries)
    return bytes(table)


def parse_payload_table(payload):
    """反解 L3 载荷表 → (count, [(op, data), ...])。"""
    if len(payload) <= COUNT_OFF:
        raise ValueError("payload 太短，不是载荷表")
    count = payload[COUNT_OFF]
    out = []
    for i in range(count):
        base = i * ENTRY_STRIDE
        op = payload[base + ENTRY_OP_OFF]
        n = struct.unpack_from("<H", payload, LEN_TBL_OFF + LEN_TBL_STRIDE * i)[0]
        data = payload[base + ENTRY_DATA_OFF:base + ENTRY_DATA_OFF + n]
        out.append((op, data))
    return count, out


# ----------------------------------------------------------------------------
# L2 业务帧（多包）
# ----------------------------------------------------------------------------
# 【自测发现】L3 载荷表最小 0x40D=1037 字节，远超单帧上限 120 →
# 五条关键报文**全部必须多包**（total_pack > 1）。多包重组路径从 buf[8]
# 起拼接 payload（0x080AC648），故装配后的表 = 各帧 [8:8+pkt_len] 顺序拼接。
MAX_PKT_PAYLOAD = FRAME_MAX_LEN - 9      # 120 - (6头 + subcmd + pkt_len + chk) = 111


def build_frames(subcmd, payload, pkt_payload=MAX_PKT_PAYLOAD,
                 total_len_mode="payload"):
    """把 payload 切成多包 0xA0 帧列表。

    单帧： [0]=A0 [1]=cur [2]=total [3..4]=total_len(BE) [5]=帧长-7
           [6]=subcmd [7]=pkt_len [8..8+pkt_len]=payload [last]=Σ[0..len-2]
    total_len_mode: "payload"（整条消息总长=拼装后 payload 长，默认【推】）
                    "frame"  （取首帧帧长，真机被拒时的备用候选）
    """
    if pkt_payload < 1 or pkt_payload > MAX_PKT_PAYLOAD:
        raise ValueError("pkt_payload 必须在 1..%d" % MAX_PKT_PAYLOAD)
    chunks = [payload[i:i + pkt_payload]
              for i in range(0, len(payload), pkt_payload)]
    if not chunks:
        chunks = [b""]
    total = len(chunks)
    if total > 0xFF:
        raise ValueError("分包数 > 255")

    frames = []
    for idx, chunk in enumerate(chunks, start=1):
        frame_len = 6 + 2 + len(chunk) + 1
        if total_len_mode == "payload":
            tl = len(payload)
        else:
            tl = frame_len
        head = bytearray([FRAME_SYNC, idx, total])
        head += struct.pack(">H", tl & 0xFFFF)      # [3..4] u16 BE
        head.append((frame_len - 7) & 0xFF)         # [5] 校验位置 = +6
        head.append(subcmd & 0xFF)                  # [6]
        head.append(len(chunk) & 0xFF)              # [7]
        frame = bytes(head) + chunk
        frame += bytes([checksum(frame)])           # Σ[0..len-2] & 0xFF
        assert len(frame) <= FRAME_MAX_LEN
        frames.append(frame)
    return frames


def build_frame(subcmd, payload, **kw):
    """单帧便捷入口：payload 必须能装进一帧，否则抛错（提示用 build_frames）。"""
    frames = build_frames(subcmd, payload, **kw)
    if len(frames) != 1:
        raise ValueError("payload %d 字节需要 %d 包，请用 build_frames()"
                         % (len(payload), len(frames)))
    return frames[0]


def parse_frame(frame):
    """解析单帧 → dict（严格按固件接收侧规则）。校验不过抛 ValueError。"""
    if len(frame) < 8:
        raise ValueError("帧太短")
    if (frame[0] & 0xF0) != FRAME_SYNC:
        raise ValueError("同步头错误（buf[0]&0xF0 != 0xA0）")
    if len(frame) > FRAME_MAX_LEN:
        raise ValueError("帧长 > 120")

    total_len = struct.unpack(">H", frame[3:5])[0]
    body_len = frame[5]
    chk_pos = body_len + 6
    pkt_len = frame[7]

    if chk_pos >= len(frame):
        raise ValueError("chk_pos(%d) 越界（帧长 %d）" % (chk_pos, len(frame)))
    expect = frame[chk_pos]
    actual = checksum(frame[:len(frame) - 1])
    if expect != actual:
        raise ValueError("校验和不等：帧内 0x%02X，实算 0x%02X" % (expect, actual))

    return {
        "cur_pack": frame[1],
        "total_pack": frame[2],
        "total_len": total_len,
        "body_len": body_len,
        "subcmd": frame[6],
        "pkt_len": pkt_len,
        "payload": frame[8:8 + pkt_len],
        "checksum": expect,
    }


def assemble_frames(frames):
    """多包重组 → (subcmd, payload)。规则同固件：subcmd 一致、按 cur 顺序、累加到达 total。"""
    if not frames:
        raise ValueError("空帧列表")
    parsed = [parse_frame(f) for f in frames]
    total = parsed[0]["total_pack"]
    if len(parsed) != total:
        raise ValueError("包数不符：收到 %d / 应为 %d" % (len(parsed), total))
    subcmd = parsed[0]["subcmd"]
    for p in parsed:
        if p["subcmd"] != subcmd:
            raise ValueError("多包 subcmd 不一致（0x%02X vs 0x%02X）"
                             % (subcmd, p["subcmd"]))
    payload = b"".join(p["payload"] for p in parsed)
    return subcmd, payload


def build_ack_frame():
    """设备默认 ACK：A0 01 01 00 FE 01 A1（0x080AC8B2 逐字节【证】）。
    注意 buf[5]=0x01 不满足数据帧的 chk_pos 规则（校验在 [6]=Σ[0..5]），
    接收侧要能容忍这个形态。"""
    head = bytearray([FRAME_SYNC, 0x01, 0x01, 0x00, 0xFE, 0x01])
    head.append(checksum(head))            # Σ[0..5]
    return bytes(head)


# ----------------------------------------------------------------------------
# L1 信封
# ----------------------------------------------------------------------------
def build_envelope(text):
    """F0F0F0F1 + len(u32 BE) + ASCII 文本 + NUL；len = strlen+1。【证】"""
    if isinstance(text, str):
        text = text.encode("ascii")
    payload = bytes(text) + b"\x00"
    return ENVELOPE_MAGIC + struct.pack(">I", len(payload)) + payload


def parse_envelope(data):
    """解析 L1 信封 → (text_bytes, tail_bytes)。tail = 文本 NUL 之后的剩余字节。"""
    if not data.startswith(ENVELOPE_MAGIC):
        raise ValueError("信封魔数不符")
    n = struct.unpack(">I", data[4:8])[0]
    body = data[8:8 + n]
    text = body.split(b"\x00", 1)[0]
    tail = data[8 + n:]
    return text, tail


def wrap_frame(frame, cmd_word="DATA"):
    """把 L2 帧装进 L1 信封。两种衔接候选（规格 §0.1）：
      - 候选 A（默认）：文本段 = "<cmd_word> <len?> <二进制裸附>"——
        目前最保守实现：文本 = cmd_word 本身，二进制帧附在文本 NUL 之后（tail）。
      - 若真机要求全文本（候选 B），改用 send_frame_raw()（不加信封）。
    """
    if isinstance(cmd_word, str):
        cmd_word = cmd_word.encode("ascii")
    payload = cmd_word + b"\x00"
    return ENVELOPE_MAGIC + struct.pack(">I", len(payload)) + payload + frame


def send_frame_raw(frame):
    """候选 B：0xA0 帧不带信封直接写 0x2AA1。"""
    return frame


# ----------------------------------------------------------------------------
# 五条关键报文构造器（全部多包；返回 "0xA0 帧列表"）
# ----------------------------------------------------------------------------
def build_handshake():
    """握手：文本 band_shaker（0x080AC524 比较字面量【证】）。

    【未】BAND_SHAKE_CMD 与 band_shaker 两个候选都提供，真机二分。
    返回 (envelope_band_shaker, envelope_BAND_SHAKE_CMD) 供两种尝试。
    """
    return build_envelope("band_shaker"), build_envelope("BAND_SHAKE_CMD")


def build_bind(op, uid, subcmd=CMD_BIND, **kw):
    """绑定(1)/登录(2)/解绑(3)。uid = 十进制 ASCII 字符串（如 "10086"）。

    【证】payload[5]=op、[7..]=uid ASCII、[0x408..]=len(u16 LE)、[0x40C]=1；
    表长 0x40D > 120 → 必然多包（total_pack>1，subcmd 全包一致）。
    返回帧列表。
    """
    uid_b = uid.encode("ascii") if isinstance(uid, str) else bytes(uid)
    if len(uid_b) > 17:
        raise ValueError("uid 长度 > 17（设备侧阈值）")
    table = build_payload_table([(op, uid_b)])
    return build_frames(subcmd, table, **kw)


def build_time(utc_sec, tz_offset_min, fmt=TIME_FMT_LE, **kw):
    """对时 subcmd 0x01，6 字节时间（字段序两候选，规格 §5.4【未】）。"""
    if fmt == TIME_FMT_LE:
        data = struct.pack("<Ih", utc_sec & 0xFFFFFFFF, int(tz_offset_min))
    elif fmt == TIME_FMT_BE:
        data = struct.pack(">Ih", utc_sec & 0xFFFFFFFF, int(tz_offset_min))
    else:
        raise ValueError("fmt 必须是 'le' 或 'be'")
    table = build_payload_table([(SUB_TIME, data)])
    return build_frames(CMD_COMMON, table, **kw)


def build_user_info(weight_kg, height_cm, birthday, sex, **kw):
    """用户信息 subcmd 0x04，10 字节全大端（App 侧【证】，规格 §5.5）。"""
    data = struct.pack(">HHIBB",
                       int(weight_kg) & 0xFFFF,
                       int(height_cm) & 0xFFFF,
                       int(birthday) & 0xFFFFFFFF,     # YYYYMMDD
                       1 if int(sex) == 0 else int(sex) & 0xFF,
                       0)
    table = build_payload_table([(SUB_USER_INFO, data)])
    return build_frames(CMD_COMMON, table, **kw)


# ----------------------------------------------------------------------------
# 自测
# ----------------------------------------------------------------------------
def _hex(b):
    return " ".join("%02X" % x for x in b)


def selftest():
    ok = 0

    # ① ACK 回归：与固件 0x080AC8B2 的实读字节逐字节一致
    ack = build_ack_frame()
    assert ack == bytes.fromhex("A0010100FE01A1"), _hex(ack)
    ok += 1
    print("[1] ACK 回归      :", _hex(ack), "== A0 01 01 00 FE 01 A1  OK")

    # ② ACK 的校验和规则：Σ[0..5]
    assert checksum(ack[:6]) == 0xA1
    ok += 1
    print("[2] ACK 校验和    : sum[0..5]=0x%02X OK" % checksum(ack[:6]))

    # ③ 信封往返
    env = build_envelope("DATA 1")
    assert env[:4] == ENVELOPE_MAGIC and env[-1] == 0
    text, tail = parse_envelope(env)
    assert text == b"DATA 1" and tail == b""
    ok += 1
    print("[3] 信封往返      : len=%d text=%r OK" % (
        struct.unpack(">I", env[4:8])[0], text))

    # ④ 载荷表往返
    table = build_payload_table([(SUB_USER_INFO, bytes(range(10)))])
    cnt, entries = parse_payload_table(table)
    assert cnt == 1 and entries[0][0] == SUB_USER_INFO and len(entries[0][1]) == 10
    assert len(table) == MIN_PAYLOAD
    ok += 1
    print("[4] 载荷表往返    : count=%d op=0x%02X len=%d 表长=%d OK" % (
        cnt, entries[0][0], len(entries[0][1]), len(table)))

    # ⑤ 绑定报文：多包构造 + 逐帧校验 + 重组 + 表解析
    frames = build_bind(BIND_OP_BIND, "10086")
    assert len(frames) > 1, "载荷表 0x40D 字节，必须多包"
    for f in frames:
        assert len(f) <= FRAME_MAX_LEN
    subcmd, payload = assemble_frames(frames)
    cnt, entries = parse_payload_table(payload)
    assert subcmd == CMD_BIND
    assert cnt == 1 and entries[0] == (BIND_OP_BIND, b"10086")
    ok += 1
    print("[5] 绑定报文      : %d 包, 重组 payload=%d 字节, uid=%r OK" % (
        len(frames), len(payload), entries[0][1]))

    # ⑥ 校验和负例：改坏一字节必须被拒
    bad = bytearray(frames[0])
    bad[-1] ^= 0xFF
    try:
        parse_frame(bytes(bad))
        raise AssertionError("改坏校验和后仍解析成功——校验失效")
    except ValueError:
        ok += 1
        print("[6] 校验负例      : 改坏校验字节被拒 OK")

    # ⑦ subcmd 不一致必须被拒（多包规则）
    two = [build_frames(CMD_BIND, b"A" * 10)[0],
           build_frames(CMD_COMMON, b"B" * 10)[0]]
    two[0] = bytearray(two[0]); two[0][2] = 2; two[0][1] = 1
    two[1] = bytearray(two[1]); two[1][2] = 2; two[1][1] = 2
    try:
        assemble_frames([bytes(two[0]), bytes(two[1])])
        raise AssertionError("subcmd 不一致未报错")
    except ValueError:
        ok += 1
        print("[7] subcmd 一致   : 多包 subcmd 不一致被拒 OK")

    # ⑧ 对时两种字段序都可编可解
    for fmt in (TIME_FMT_LE, TIME_FMT_BE):
        tf = build_time(1731000000, 480, fmt=fmt)
        sc, pl = assemble_frames(tf)
        c, e = parse_payload_table(pl)
        assert sc == CMD_COMMON and c == 1 and e[0][0] == SUB_TIME and len(e[0][1]) == 6
    ok += 1
    print("[8] 对时报文      : LE/BE 两候选均可编解 OK")

    # ⑨ 用户信息字段序校验（大端逐字段回读）
    uf = build_user_info(65, 175, 19900101, 1)
    _, pl = assemble_frames(uf)
    _, ent = parse_payload_table(pl)
    w, h, bd, sx, rsv = struct.unpack(">HHIBB", ent[0][1])
    assert (w, h, bd, sx, rsv) == (65, 175, 19900101, 1, 0)
    ok += 1
    print("[9] 用户信息      : 65/175/19900101/男/0 大端往返 OK")

    # ⑩ 握手两候选
    e1, e2 = build_handshake()
    assert parse_envelope(e1)[0] == b"band_shaker"
    assert parse_envelope(e2)[0] == b"BAND_SHAKE_CMD"
    ok += 1
    print("[10] 握手候选     : band_shaker / BAND_SHAKE_CMD OK")

    print("\n自测通过：%d/10" % ok)
    return 0


def demo():
    def dump(title, frames):
        print("== %s ==  %d 包" % (title, len(frames)))
        for i, f in enumerate(frames, 1):
            print("  #%d %s" % (i, _hex(f)))
        print()

    e1, _ = build_handshake()
    print("== 握手（候选1：band_shaker）==\n  %s\n" % _hex(e1))
    dump("绑定 uid=10086（cmdID 0x01, op=1）", build_bind(BIND_OP_BIND, "10086"))
    dump("登录 uid=10086", build_bind(BIND_OP_LOGIN, "10086"))
    dump("对时 UTC=1731000000 tz=+480min（候选A: LE）",
         build_time(1731000000, 480))
    dump("用户信息 65kg/175cm/19900101/男（全大端）",
         build_user_info(65, 175, 19900101, 1))
    print("== 设备 ACK（对照参考）==\n  %s" % _hex(build_ack_frame()))
    return 0


def main(argv):
    if "--selftest" in argv:
        return selftest()
    if "--demo" in argv:
        return demo()
    print(__doc__)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
