#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""BROM 读取固件写进 flash 的诊断快照（0x083F1000）。"""
import sys, os, struct, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from serial.tools import list_ports
from brom_dump import Link, handshake, find_new_port, read32

ADDR = 0x08061000
EARLY_ADDR = 0x08060000
LEN = 4 * 40 * 4          # 阶段 0..3
STAGES = 4
FRAME_ADDR = 0x08062000   # 送帧时间序列单独一个扇区
FRAME_LEN = 40 * 4

SAMPLE_T = ["t=0", "+1ms", "+20ms", "+200ms"]
SAMPLE_F = ["DSI_INTSTA", "LCD_STA", "STATE_DBG0", "DSI_PSCON", "LCD_START"]
EXTRA = {
    22: "ROI_SIZE", 23: "ROI_CON", 24: "ROI_CMD_ADDR", 25: "ROI_DATA_ADDR",
    26: "LAYER0_ADDR", 27: "LAYER0_SIZE", 28: "LAYER0_CON", 29: "LAYER0_PITCH",
    30: "LCD_TECON", 31: "FLAGS",
}


def dump_timeline(blk):
    print("\n=== 阶段 4：送帧后的时间序列 ===")
    for k, tag in enumerate(SAMPLE_T):
        base = 2 + k * 5
        vals = blk[base:base + 5]
        intsta = vals[0]
        flag = []
        if intsta & (1 << 1):
            flag.append("CMD_DONE")
        if intsta & (1 << 2):
            flag.append("TE_RDY")
        if intsta & (1 << 4):
            flag.append("FRAME_DONE")
        if intsta & (1 << 7):
            flag.append("TE_TIMEOUT")
        if intsta & (1 << 31):
            flag.append("BUSY")
        print("  [%-6s] %s" % (tag, "  ".join(
            "%s=0x%08X" % (n, v) for n, v in zip(SAMPLE_F, vals))))
        if flag:
            print("           INTSTA 标志: %s" % ",".join(flag))
    print("  --- 引擎侧回读 ---")
    for i in range(22, 32):
        name = EXTRA.get(i)
        if name:
            print("  %-16s = 0x%08X" % (name, blk[i]))

NAMES = [
    "magic", "stage", "DSI_START", "DSI_STATUS", "DSI_INTSTA", "DSI_TXRX_CON",
    "DSI_MODE_CON", "DSI_COM_CON", "DSI_PSCON", "STATE_DBG0", "STATE_DBG1",
    "PHY_LCCON", "PHY_LD0CON", "TIMCON0", "TIMCON1", "TIMCON2", "TIMCON3",
    "CM_PDN_COND0", "MIPITX_CON0", "MIPITX_CON1", "MIPITX_CON2", "MIPITX_CON3",
    "MIPITX_CON4", "MIPITX_CON5", "MIPITX_CON6", "MIPITX_CON7", "MIPITX_CON8",
    "MIPITX_CON9", "LCDDS(PCW)", "LCDDS1", "LCDDS2", "LCD_START", "LCD_STATUS",
    "LCD_TECON", "MMSYS_0xA0480010", "FLAGS", "-", "-", "-", "end",
]
FLAG_BITS = ["TE_OK", "FD_SEEN", "RUN_SEEN", "INIT_RC_FAIL", "ROI_ZERO", "ULPS_OK"]


def main():
    limit = int(sys.argv[1]) if len(sys.argv) > 1 else 120
    base = {p.device for p in list_ports.comports()}
    link = None
    dl = time.time() + limit
    while time.time() < dl:
        p = find_new_port(base, max(1, int(dl - time.time())))
        if not p:
            break
        lnk = None
        try:
            lnk = Link(p.device, 115200)
            if not lnk.open_retry():
                base.add(p.device)
                time.sleep(0.2)
                continue
            if handshake(lnk):
                link = lnk
                print("BROM 握手成功: %s" % p.device)
                break
            lnk.close()
        except Exception:
            # BROM 窗口只有十几秒，握手被打断是常态，继续等下一轮
            try:
                if lnk is not None:
                    lnk.close()
            except Exception:
                pass
        base.add(p.device)
        time.sleep(0.3)

    if link is None:
        print("没等到 BROM")
        return 1

    data, st, note = read32(link, EARLY_ADDR, 8)
    if data and len(data) >= 8:
        m, t = struct.unpack('<2I', data[:8])
        tag = {0xA1: '开机早期标记（flash 写通路 OK）',
               0xA2: '自检跑到结尾',
               0xFFFFFFFF: '无标记（flash 从未写入）'}.get(t, '未知 0x%08X' % t)
        print("\n=== 早期标记 @0x%08X: magic=0x%08X tag=0x%08X  %s ==="
              % (EARLY_ADDR, m, t, tag))
    else:
        print("\n=== 早期标记读取失败: %s ===" % note)

    data, st, note = read32(link, ADDR, LEN)
    fdata, fst, fnote = read32(link, FRAME_ADDR, FRAME_LEN)
    link.close()
    if not data or len(data) < LEN:
        print("读 flash 失败: %s" % note)
        return 1

    words = struct.unpack('<%dI' % (LEN // 4), data[:LEN])
    ok = False
    for stage in range(STAGES):
        blk = words[stage * 40:(stage + 1) * 40]
        if blk[0] != 0x57324447:
            print("\n=== 阶段 %d: 无数据 (magic=0x%08X) ===" % (stage, blk[0]))
            continue
        ok = True
        print("\n=== 阶段 %d ===" % stage)
        for i, name in enumerate(NAMES):
            if name in ('-',):
                continue
            v = blk[i]
            extra = ''
            if name == 'FLAGS':
                bits = [FLAG_BITS[b] for b in range(len(FLAG_BITS)) if (v >> b) & 1]
                extra = '   [' + ','.join(bits) + ']'
            if name == 'end' and v != 0xDEADBEEF:
                extra = '   (异常)'
            if i in (2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16,
                     17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30,
                     31, 32, 33, 34):
                print("  %-20s = 0x%08X%s" % (name, v, extra))
            else:
                print("  %-20s = 0x%08X%s" % (name, v, extra))
    if fdata and len(fdata) >= FRAME_LEN:
        fw = struct.unpack('<40I', fdata[:FRAME_LEN])
        if fw[0] == 0x57324447:
            dump_timeline(fw)
        else:
            print("\n=== 送帧时间序列: 无数据 (magic=0x%08X) ===" % fw[0])
    else:
        print("\n=== 送帧时间序列读取失败: %s ===" % fnote)

    return 0 if ok else 2


if __name__ == '__main__':
    sys.exit(main())
