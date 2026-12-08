# -*- coding: utf-8 -*-
"""解析 Android btsnoop_hci.log，提取 BLE ATT 层 GATT 写入/通知原始字节。

用法：
    python tools/parse_btsnoop.py <btsnoop_hci.log> [--handle 0x25]

输出：
    - 每条 ATT 写操作（Write Request 0x12 / Write Command 0x52 / Write Signed 0xD2）
    - 每条 Handle Value Notification (0x1B) / Indication (0x1D)
    - 十六进制 + 可打印 ASCII，便于与协议规格比对

btsnoop 记录格式（大端）：
    header 16B: orig_len(4) incl_len(4) flags(4) drops(4) ts(8 in v1)
    之后是 incl_len 字节的 HCI 包：type(1) + hci_hdr + payload
    type 1=Command 2=ACL 3=SCO 4=Event
ACL 包：handle(2, flags in low 2 bits) + dlen(2) + data(l2cap)
L2CAP：len(2) + cid(2) + payload；ATT cid = 0x0004
ATT opcode：
    0x12 Write Request      : opcode + handle(2) + value
    0x52 Write Command      : opcode + handle(2) + value
    0xD2 Write Signed       : ...
    0x1B Handle Value Notif : opcode + handle(2) + value
    0x1D Handle Value Indic : opcode + handle(2) + value
    0x10/0x11 Read Request/Response
"""
import struct
import sys


def parse(path, filt_handle=None):
    data = open(path, 'rb').read()
    if not data.startswith(b'btsnoop'):
        print('不是 btsnoop 文件（缺少 btsnoop 魔数）')
        return
    # 文件头 16 字节：magic(8) version(4) datalink(4)
    pos = 16
    n = 0
    writes = []
    notifies = []
    while pos + 24 <= len(data):
        orig, incl, flags, drops, ts = struct.unpack('>IIIIq', data[pos:pos + 24])
        pos += 24
        pkt = data[pos:pos + incl]
        pos += incl
        n += 1
        if not pkt:
            continue
        ptype = pkt[0]
        if ptype != 2:          # 只看 ACL
            continue
        body = pkt[1:]
        if len(body) < 5:
            continue
        # ACL: handle(2) + dlen(2)
        acl_handle = struct.unpack('<H', body[0:2])[0] & 0x0FFF
        dlen = struct.unpack('<H', body[2:4])[0]
        acl = body[4:4 + dlen]
        if len(acl) < 4:
            continue
        l2_len, l2_cid = struct.unpack('<HH', acl[0:4])
        if l2_cid != 0x0004:    # ATT
            continue
        att = acl[4:4 + l2_len]
        if not att:
            continue
        op = att[0]
        if op in (0x12, 0x52, 0xD2):
            if len(att) < 3:
                continue
            h = struct.unpack('<H', att[1:3])[0]
            val = att[3:]
            if filt_handle is not None and h != filt_handle:
                continue
            writes.append((ts, op, h, val))
        elif op in (0x1B, 0x1D):
            if len(att) < 3:
                continue
            h = struct.unpack('<H', att[1:3])[0]
            val = att[3:]
            if filt_handle is not None and h != filt_handle:
                continue
            notifies.append((ts, op, h, val))
    print('records=%d  writes=%d  notifies=%d' % (n, len(writes), len(notifies)))
    print('\n===== HOST -> WATCH (GATT writes) =====')
    for ts, op, h, val in writes:
        print('t=%d op=0x%02X h=0x%04X len=%d' % (ts, op, h, len(val)))
        print('   hex: %s' % val.hex(' '))
        asc = ''.join(chr(b) if 32 <= b < 127 else '.' for b in val)
        print('   asc: %s' % asc)
    print('\n===== WATCH -> HOST (notifications) =====')
    for ts, op, h, val in notifies:
        print('t=%d op=0x%02X h=0x%04X len=%d' % (ts, op, h, len(val)))
        print('   hex: %s' % val.hex(' '))
        asc = ''.join(chr(b) if 32 <= b < 127 else '.' for b in val)
        print('   asc: %s' % asc)


if __name__ == '__main__':
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(1)
    fh = None
    if '--handle' in sys.argv:
        i = sys.argv.index('--handle')
        fh = int(sys.argv[i + 1], 0)
    parse(sys.argv[1], fh)
