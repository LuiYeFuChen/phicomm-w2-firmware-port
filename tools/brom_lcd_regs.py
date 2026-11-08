#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""用 BROM READ32 读显示子系统运行态寄存器（只读，不写 flash）。

前提：固件用 W2_LCD_SELFTEST_KEEP_POWER 编译，selftest 送帧后保持 DSI 上电，
然后进入死循环 → 15s 后看门狗复位 → BROM 出现 0x0E8D:0003。
趁这 15s 窗口读寄存器，就能看到 DSI 的真实运行态（是否发波、PLL 是否开）。
"""
import sys, os, struct, time
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from serial.tools import list_ports
from brom_dump import Link, handshake, find_new_port, MTK_VID, BROM_PID

REGS = [
    # DSI 控制器（基址 0xA04A0000）
    (0xA04A0000, "DSI_START      (bit0 启动)"),
    (0xA04A0004, "DSI_STATUS     (RUN/BUSY)"),
    (0xA04A0008, "DSI_INTEN"),
    (0xA04A000C, "DSI_INTSTA     (FRAME_DONE 等)"),
    (0xA04A0010, "DSI_COM_CON"),
    (0xA04A0014, "DSI_MODE_CON"),
    (0xA04A0018, "DSI_TXRX_CON   (LANE_NUM)"),
    (0xA04A0084, "DSI_RX_RACK"),
    (0xA04A0104, "PHY_LCCON"),
    (0xA04A0108, "PHY_LD0CON"),
    (0xA04A0148, "STATE_DBG0     (DPHY 状态)"),
    (0xA04A014C, "STATE_DBG1     (DPHY 逃逸态)"),
    # LCD 控制器（基址 0xA0450000）
    (0xA0450000, "LCD_START      (bit0 启动)"),
    (0xA0450004, "LCD_STATUS     (RUN)"),
    (0xA045000C, "LCD_INTSTA"),
    (0xA0450030, "LCD_ROI_SIZE"),
    # MIPITX / DSI PHY（基址 0xA2090000）
    (0xA2090000, "MIPITX_CON0    (PLL_EN/VOD_EN/DDSFBK)"),
    (0xA2090004, "MIPITX_CON1    (CALZ)"),
    (0xA2090008, "MIPITX_CON2    (PLL_FBKDIV)"),
    (0xA209000C, "MIPITX_CON3"),
    (0xA2090010, "MIPITX_CON4    (26M_REQ_EN)"),
    (0xA2090040, "MIPITX_CON6    (LNT_BGR_EN)"),
    (0xA2090044, "MIPITX_CON7    (LP 校准)"),
    (0xA2090050, "MIPITX_CON8    (HS_CZ 驱动强度)"),
    (0xA2090054, "MIPITX_CON9    (LN_META_CTRL)"),
    (0xA2090084, "MIPI_LCDDS     (PLL 频率字)"),
    (0xA2090088, "MIPI_LCDDS1    (PWDB/SSC)"),
    (0xA209008C, "MIPI_LCDDS2"),
    (0xA209009C, "MIPI_PLL_PWR   (DDS_PWR_ON)"),
    (0xA2090098, "MIPI_DBG_OUT"),
    # 时钟门控
    (0xA20A0000, "CM_PDN_COND0   (显示时钟门控)"),
    # 数据通路
    (0xA0480010, "MMSYS_DP       (数据通路位)"),
]

def main():
    seconds = int(sys.argv[1]) if len(sys.argv) > 1 else 180
    print("等待 BROM 0E8D:0003（保持上电版固件每 ~70s 复位一次）...", flush=True)
    base = {p.device for p in list_ports.comports()}
    deadline = time.time() + seconds
    link = None
    while time.time() < deadline:
        p = find_new_port(base, max(1, int(deadline - time.time())))
        if not p:
            break
        lnk = Link(p.device, 115200)
        if not lnk.open_retry():
            base.add(p.device); time.sleep(0.2); continue
        try:
            ok = handshake(lnk)
        except Exception:
            ok = False
        if ok:
            link = lnk
            print("握手成功 ✅ (%s)" % p.device, flush=True)
            break
        try: lnk.close()
        except Exception: pass
        base.add(p.device); time.sleep(0.2)

    if link is None:
        print("未抓到 BROM 会话")
        return 2

    from brom_dump import read32
    link.s.reset_input_buffer()
    print("\n%-10s %-42s %s" % ("地址", "名称", "值"), flush=True)
    print("-" * 74, flush=True)
    for addr, name in REGS:
        d, st, note = read32(link, addr, 1, 0.4)
        if d:
            v = struct.unpack("<I", d)[0]
            print("0x%08X %-42s 0x%08X" % (addr, name, v), flush=True)
        else:
            print("0x%08X %-42s 读失败(%s)" % (addr, name, note), flush=True)
    link.close()
    return 0

if __name__ == "__main__":
    sys.exit(main())
