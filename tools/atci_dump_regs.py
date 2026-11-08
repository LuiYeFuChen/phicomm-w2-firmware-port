#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""在官方固件正常运行态下，用 AT+EREG 读出 DSI / MIPITX / LCD 真实寄存器值。

AT+EREG=0,<addr>  -> "+EREG:0xADDR,0xVALUE"
AT+EREG=1,<addr>,<val>

目的：拿到官方"点亮时"的真实配置，和自研固件按 SDK 源码算出来的值逐位对比。

用法:
    python -u tools/atci_dump_regs.py            # 安全模式（跳过读清除寄存器）
    python -u tools/atci_dump_regs.py --unsafe   # 包含 INTSTA 等读清除寄存器
"""
import json
import os
import re
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from atci_probe import open_port, exchange  # noqa: E402

ATCI_PORT = "COM5"
OUT_JSON = os.path.join("docs", "atci_官方运行态_DSI寄存器.json")

MIPITX = 0xA2090000
DSI = 0xA04A0000
LCD = 0xA0450000
MMSYS = 0xA0480000

# (地址, 名称, 是否安全读)
REGS = [
    # ---- MIPITX：DSI PHY / PLL ----
    (MIPITX + 0x00, "MIPITX_CON0  (PLL_EN b0, DDSFBK_EN b15)", True),
    (MIPITX + 0x04, "MIPITX_CON1", True),
    (MIPITX + 0x08, "MIPITX_CON2", True),
    (MIPITX + 0x0C, "MIPITX_CON3", True),
    (MIPITX + 0x10, "MIPITX_CON4", True),
    (MIPITX + 0x14, "MIPITX_CON5", True),
    (MIPITX + 0x40, "MIPITX_CON6", True),
    (MIPITX + 0x44, "MIPITX_CON7", True),
    (MIPITX + 0x50, "MIPITX_CON8", True),
    (MIPITX + 0x54, "MIPITX_CON9  (LN_META_CTRL b15)", True),
    (MIPITX + 0x84, "MIPI_LCDDS   (PW_DIV / PCW)", True),
    (MIPITX + 0x88, "MIPI_LCDDS1  (PCW_NCPO)", True),
    (MIPITX + 0x8C, "MIPI_LCDDS2", True),
    # ---- DSI 控制器 ----
    (DSI + 0x00, "DSI_START        (b0 START)", True),
    (DSI + 0x04, "DSI_STATUS", True),
    (DSI + 0x0C, "DSI_INTSTA       (读清除)", False),
    (DSI + 0x10, "DSI_COM_CON", True),
    (DSI + 0x14, "DSI_MODE_CON     (SLEEP_MODE)", True),
    (DSI + 0x18, "DSI_TXRX_CON     (EXT_TE_EN b9, HSTX_CKLP_EN)", True),
    (DSI + 0x1C, "DSI_PSCON", True),
    (DSI + 0x20, "DSI_VSA_NL", True),
    (DSI + 0x24, "DSI_VBP_NL", True),
    (DSI + 0x28, "DSI_VFP_NL", True),
    (DSI + 0x2C, "DSI_VACT_NL", True),
    (DSI + 0x30, "DSI_LFR_CON", True),
    (DSI + 0x50, "DSI_HSA_WC", True),
    (DSI + 0x54, "DSI_HBP_WC", True),
    (DSI + 0x58, "DSI_HFP_WC", True),
    (DSI + 0x5C, "DSI_BLLP_WC", True),
    (DSI + 0x60, "DSI_CMDQ_CON", True),
    (DSI + 0x64, "DSI_HSTX_CKLP_WC", True),
    (DSI + 0xA0, "DSI_TIME_CON0", True),
    (DSI + 0xA4, "DSI_TIME_CON1", True),
    (DSI + 0x100, "DSI_PHY_LCPAT", True),
    (DSI + 0x104, "DSI_PHY_LCCON  (CK_ZERO b0)", True),
    (DSI + 0x108, "DSI_PHY_LD0CON (L0_ULPM_EN b4)", True),
    (DSI + 0x148, "DSI_STATE_DBG0 (DPHY_CTL_STATE_C b0..8)", True),
    (DSI + 0x14C, "DSI_STATE_DBG1", True),
    # ---- 其他 ----
    (MMSYS + 0x10, "MMSYS_0xA0480010 (数据通路 b0)", True),
    (LCD + 0x00, "LCD_START", True),
    (LCD + 0x30, "LCD_TECON", True),
]

RE_RESP = re.compile(r"\+EREG:0x([0-9a-fA-F]+),0x([0-9a-fA-F]+)")


def read_reg(s, addr):
    r = exchange(s, "AT+EREG=0,0x%08X" % addr, 0.35)
    m = RE_RESP.search(r)
    if not m:
        return None, r.replace("\r", "").replace("\n", " | ").strip()
    return int(m.group(2), 16), ""


def main():
    unsafe = "--unsafe" in sys.argv

    s = open_port(ATCI_PORT, 115200)
    if s is None:
        print("!! %s 打不开（被 monitor_state.py 占用？）" % ATCI_PORT)
        return 1

    print("=== 0) 探活 ===")
    ok = False
    for i in range(4):
        r = exchange(s, "AT", 0.6).strip()
        print("  AT #%d -> %r" % (i + 1, r[:90]))
        if "OK" in r:
            ok = True
            break
        time.sleep(0.6)
    if not ok:
        print("!! ATCI 无响应，先冷启动（关机 -> 插线）")
        s.close()
        return 1

    print("\n=== 1) 检查 AT+EREG 是否可用 ===")
    val, err = read_reg(s, DSI + 0x00)
    if val is None:
        print("  !! AT+EREG 不可用（固件可能没编 HAL_REG_MODULE_ENABLED）: %s" % err[:120])
        s.close()
        return 2
    print("  OK，DSI_START = 0x%08X" % val)

    print("\n=== 2) 采集寄存器（%d 个）===" % len(REGS))
    result = {}
    for addr, name, safe in REGS:
        if not safe and not unsafe:
            print("  %-46s 0x%08X  跳过(读清除)" % (name, addr))
            continue
        val, err = read_reg(s, addr)
        if val is None:
            print("  %-46s 0x%08X  <读取失败: %s>" % (name, addr, err[:60]))
            result["0x%08X" % addr] = {"name": name, "value": None, "error": err[:120]}
        else:
            print("  %-46s 0x%08X = 0x%08X" % (name, addr, val))
            result["0x%08X" % addr] = {"name": name, "value": "0x%08X" % val}
        time.sleep(0.05)

    s.close()

    os.makedirs(os.path.dirname(OUT_JSON), exist_ok=True)
    with open(OUT_JSON, "w", encoding="utf-8") as f:
        json.dump(result, f, indent=2, ensure_ascii=False)
    print("\n已保存: %s" % OUT_JSON)
    return 0


if __name__ == "__main__":
    sys.exit(main())
