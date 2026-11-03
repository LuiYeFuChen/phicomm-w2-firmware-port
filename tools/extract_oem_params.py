#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
从官方 W2 固件文件系统里提取可用的 UI / 校准参数，生成 C 头文件。

数据来源：斐讯 W2 手表 U 盘分区导出的 SYSTEM 文件系统（原厂 V2.44），典型结构：
    wpanel/<id>.txt          每套表盘的布局参数（纯文本，可直接读）
    wpanel/WpanelConfig.txt  表盘注册表（WatchPanelNumber + 缩略图/预览映射）
    amg_cali/bias_data.bin   磁力计（AMG）校准数据，float32 LE
    battery/batinfo.bin      电池计量记录（8 字节头 + 100 条 108 字节记录）
    GNSS/epo.bin             MediaTek EPO 星历（145152 字节）
    font/*bpp.bin            CJK 点阵字库

只提取【能确认语义】的部分：
  1. 表盘布局（wpanel/*.txt）      → apps/watchface/w2_panel_oem.h
  2. 磁力计校准（bias_data.bin）    → hal/drivers/w2_oem_calib.h
其余文件只做统计写进 JSON，不生成代码（避免凭空猜测语义）。

用法：
    python tools/extract_oem_params.py <OEM_SYSTEM_DIR> [--out-json docs/oem/wpanel_dump.json]
"""

import argparse
import json
import os
import struct
import sys

# ============================================================ 字段定义（唯一真源）
# (C 字段名, 官方键名, 类型)
#   类型: str | int | xy | xywh | rgb
# 生成结构体与初始化列表都以本表为准，避免两边写岔。
FIELDS = [
    ("id",           None,                                   "str"),   # 面板编号
    ("clock_type",   None,                                   "int"),   # 0=digital 1=analog
    ("registered",   None,                                   "int"),   # 是否在注册表里

    ("bg_image",     "DigitalClock_BGImage",                 "str"),
    ("bg_loc",       "DigitalClock_BGLocation",              "xy"),
    ("time_loc",     "DigitalClock_TimeLocation",            "xy"),
    ("time_color",   "DigitalClock_TimeColor",               "rgb"),
    ("minute_loc",   "DigitalClock_MinuteLocation",          "xy"),
    ("minute_color", "DigitalClock_MinuteColor",             "rgb"),
    ("second_loc",   "DigitalClock_SecondLocation",          "xy"),
    ("ampm_loc",     "DigitalClock_AMPMLocation",            "xy"),
    ("ampm_12h",     "DigitalClock_AMPMType",                "int"),

    ("analog_bg",     "SimulationClock_BGImage",             "str"),
    ("analog_bg_loc", "SimulationClock_BGLocation",          "xy"),
    ("hand_h_img",    "SimulationClock_HandHourImage",       "str"),
    ("hand_h_loc",    "SimulationClock_HandHourLocation",    "xy"),
    ("hand_m_img",    "SimulationClock_HandMinuteImage",     "str"),
    ("hand_m_loc",    "SimulationClock_HandMinuteLocation",  "xy"),
    ("hand_s_img",    "SimulationClock_HandSecondImage",     "str"),
    ("hand_s_loc",    "SimulationClock_HandSecondLocation",  "xy"),

    ("date_loc",      "Date_Location",                       "xy"),
    ("date_type",     "Date_Type",                           "int"),
    ("date_color",    "Date_Color",                          "rgb"),
    ("week_loc",      "Week_Location",                       "xy"),
    ("week_type",     "Week_Type",                           "int"),
    ("week_color",    "Week_Color",                          "rgb"),
    ("week_img_rect", "Week_ImageRect",                      "xywh"),

    ("batt_rect",     "Battery_Rect",                        "xywh"),
    ("batt_img_loc",  "Battery_ImageLocation",               "xy"),
    ("batt_txt_rect", "Battery_TextRect",                    "xywh"),
    ("batt_txt_loc",  "Battery_TextLocation",                "xy"),
    ("batt_type",     "Battery_Type",                        "int"),

    ("step_rect",     "StepNumber_Rect",                     "xywh"),
    ("step_img_loc",  "StepNumber_ImageLocation",            "xy"),
    ("step_txt_rect", "StepNumber_TextRect",                 "xywh"),
    ("step_txt_loc",  "StepNumber_TextLocation",             "xy"),
    ("step_type",     "StepNumber_Type",                     "int"),

    ("hr_rect",       "HeartRate_Rect",                      "xywh"),
    ("hr_img_loc",    "HeartRate_ImageLocation",             "xy"),
    ("hr_txt_rect",   "HeartRate_TextRect",                  "xywh"),
    ("hr_txt_loc",    "HeartRate_TextLocation",              "xy"),

    ("dist_rect",     "Distance_Rect",                       "xywh"),
    ("dist_img_loc",  "Distance_ImageLocation",              "xy"),
    ("dist_txt_rect", "Distance_TextRect",                   "xywh"),
    ("dist_txt_loc",  "Distance_TextLocation",               "xy"),

    ("cal_rect",      "Calories_Rect",                       "xywh"),
    ("cal_img_loc",   "Calories_ImageLocation",              "xy"),
    ("cal_txt_rect",  "Calories_TextRect",                   "xywh"),
    ("cal_txt_loc",   "Calories_TextLocation",               "xy"),
    ("cal_type",      "Calories_Type",                       "int"),

    ("wx_rect",       "Weather_Rect",                        "xywh"),
    ("wx_img_loc",    "Weather_ImageLocation",               "xy"),
    ("wx_txt_rect",   "Weather_TextRect",                    "xywh"),
    ("wx_txt_loc",    "Weather_TextLocation",                "xy"),

    ("status_rect",   "ConnectStatus_Rect",                  "xywh"),
    ("status_img_loc","ConnectStatus_ImageLocation",         "xy"),
    ("status_txt_loc","ConnectStatus_TextLocation",          "xy"),
]

KEY2FIELD = {k: n for n, k, _ in FIELDS if k}

INT_SENTINEL = -1
COLOR_SENTINEL = 0xFFFFFFFF


def _ints(v):
    return [int(x) for x in v.split(",")]


def panel_to_fields(pid, raw, registered):
    """把一套表盘的键值转成字段 dict"""
    f = {"id": pid, "registered": registered,
         "clock_type": 0 if raw.get("Clock_Type", "digital") == "digital" else 1}

    # 先全部置哨兵
    for name, key, kind in FIELDS:
        if name in ("id", "clock_type", "registered"):
            continue
        if kind == "str":
            f[name] = ""
        elif kind == "int":
            f[name] = INT_SENTINEL
        elif kind == "rgb":
            f[name] = COLOR_SENTINEL
        elif kind == "xy":
            f[name + "_x"] = INT_SENTINEL
            f[name + "_y"] = INT_SENTINEL
        elif kind == "xywh":
            for s in ("_x", "_y", "_w", "_h"):
                f[name + s] = INT_SENTINEL

    for name, key, kind in FIELDS:
        if key is None or key not in raw:
            continue
        v = raw[key]
        try:
            if kind == "str":
                f[name] = v
            elif kind == "int":
                f[name] = int(v)
            elif kind == "rgb":
                r, g, b = _ints(v)[:3]
                f[name] = (r << 16) | (g << 8) | b
            elif kind == "xy":
                f[name + "_x"], f[name + "_y"] = _ints(v)[:2]
            elif kind == "xywh":
                a, b, c, d = _ints(v)[:4]
                f[name + "_x"], f[name + "_y"], f[name + "_w"], f[name + "_h"] = a, b, c, d
        except (ValueError, IndexError):
            pass   # 值解析不了就保持哨兵，不猜
    return f


def parse_panel(pid, path, registered):
    """返回 (字段 dict, 原始键值 dict, 未映射键集合)"""
    raw = {}
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            line = line.strip()
            if not line or " " not in line:
                continue
            k, _, v = line.partition(" ")
            raw[k.strip()] = v.strip()
    unknown = {k for k in raw
               if k not in KEY2FIELD and k != "Clock_Type" and not k.startswith("WPanel_")}
    return panel_to_fields(pid, raw, registered), raw, unknown


def parse_registry(path):
    """wpanel/WpanelConfig.txt —— 表盘注册表"""
    count, thumb, preview = 0, {}, {}
    with open(path, "r", encoding="utf-8", errors="replace") as fh:
        for line in fh:
            line = line.strip()
            if " " not in line:
                continue
            k, _, v = line.partition(" ")
            k, v = k.strip(), v.strip()
            if k == "WatchPanelNumber":
                count = int(v)
            elif k.startswith("WPanel_I_"):
                thumb[k[len("WPanel_I_"):]] = v
            elif k.startswith("WPanel_T_"):
                preview[k[len("WPanel_T_"):]] = v
    return count, thumb, preview


# ------------------------------------------------------------------ C 代码生成

def ctype_of(kind):
    return {"str": "const char *", "int": "int16_t", "rgb": "uint32_t",
            "xy": "int16_t", "xywh": "int16_t"}[kind]


def emit_panel_header(panels, registry_count, src_note):
    """返回 (头文件文本, 源文件文本)。数据放 .c，避免多个 TU 重复定义。"""
    H = []
    w = H.append
    w("/*")
    w(" * 官方表盘布局参数（自动生成，勿手改）")
    w(" *")
    w(" * 数据来源：斐讯 W2 原厂固件文件系统 wpanel/<id>.txt（%s）" % src_note)
    w(" * 生成方式：python tools/extract_oem_params.py <OEM_SYSTEM_DIR>")
    w(" * 数据本体在同目录 w2_panel_oem.c。")
    w(" *")
    w(" * 约定：")
    w(" *   - 坐标均为【绝对左上角像素】（屏幕 320x320），对应 LVGL 的 lv_obj_set_pos()")
    w(" *   - 整数 -1 表示该面板的该字段在官方配置里没有定义")
    w(" *   - 颜色为 0xRRGGBB；0xFFFFFFFF 表示未定义（官方原本写成 \"R,G,B\"）")
    w(" *   - *_loc 是文本/图标左上角，*_rect 是 \"x,y,w,h\" 区域")
    w(" *   - ampm_12h 来自 DigitalClock_AMPMType：0=24 小时制，1=12 小时制")
    w(" *     （由\"只有 12 小时制面板才给 AMPM 坐标\"反推，见 docs/官方固件参数提取.md）")
    w(" *   - registered=0 表示该布局文件存在但不在官方 wpanel/WpanelConfig.txt 里")
    w(" */")
    w("#ifndef W2_PANEL_OEM_H")
    w("#define W2_PANEL_OEM_H")
    w("")
    w("#include <stdint.h>")
    w("")
    w("#ifdef __cplusplus")
    w('extern "C" {')
    w("#endif")
    w("")
    w("/* 官方注册表声明的表盘套数（WatchPanelNumber） */")
    w("#define W2_PANEL_OEM_REGISTRY_COUNT  %d" % registry_count)
    w("/* 本次实际提取到的布局条目数 */")
    w("#define W2_PANEL_OEM_COUNT           %d" % len(panels))
    w("")
    w("typedef struct {")
    for name, key, kind in FIELDS:
        if kind == "xy":
            w("    %-14s %s_x, %s_y;%s" % (ctype_of(kind), name, name,
                                          ("  /* %s */" % key) if key else ""))
        elif kind == "xywh":
            w("    %-14s %s_x, %s_y, %s_w, %s_h;%s" % (ctype_of(kind), name, name, name, name,
                                                      ("  /* %s */" % key) if key else ""))
        else:
            w("    %-14s %s;%s" % (ctype_of(kind), name,
                                   ("  /* %s */" % key) if key else ""))
    w("} w2_panel_oem_t;")
    w("")
    w("extern const w2_panel_oem_t w2_panel_oem[W2_PANEL_OEM_COUNT];")
    w("")
    w("/* 出厂默认表盘（面板 0） */")
    w("extern const w2_panel_oem_t w2_panel_oem_default;")
    w("")
    w("#ifdef __cplusplus")
    w("}")
    w("#endif")
    w("")
    w("#endif /* W2_PANEL_OEM_H */")

    C = []
    w = C.append
    w("/*")
    w(" * 官方表盘布局数据（自动生成，勿手改）")
    w(" * 原始来源见 w2_panel_oem.h 与 docs/官方固件参数提取.md")
    w(" */")
    w('#include "w2_panel_oem.h"')
    w("")
    w("const w2_panel_oem_t w2_panel_oem[W2_PANEL_OEM_COUNT] = {")
    for f in panels:
        w("    {   /* panel %s (%s%s) */" % (
            f["id"], "digital" if f["clock_type"] == 0 else "analog",
            "" if f["registered"] else ", 未注册"))
        w('        .id = "%s", .clock_type = %d, .registered = %d,' %
          (f["id"], f["clock_type"], f["registered"]))
        for name, key, kind in FIELDS:
            if name in ("id", "clock_type", "registered"):
                continue
            if kind == "str":
                w('        .%s = "%s",' % (name, f[name]))
            elif kind == "int":
                w("        .%s = %d," % (name, f[name]))
            elif kind == "rgb":
                w("        .%s = 0x%08Xu," % (name, f[name]))
            elif kind == "xy":
                w("        .%s_x = %d, .%s_y = %d," % (name, f[name + "_x"], name, f[name + "_y"]))
            elif kind == "xywh":
                w("        .%s_x = %d, .%s_y = %d, .%s_w = %d, .%s_h = %d," %
                  (name, f[name + "_x"], name, f[name + "_y"],
                   name, f[name + "_w"], name, f[name + "_h"]))
        w("    },")
    w("};")
    w("")
    w("const w2_panel_oem_t w2_panel_oem_default = w2_panel_oem[0];")
    return "\n".join(H) + "\n", "\n".join(C) + "\n"


def emit_calib_header(bias_path, display_name):
    d = open(bias_path, "rb").read()
    n = len(d) // 4
    f = list(struct.unpack_from("<%df" % n, d, 0))

    def at(off):
        return f[off // 4]

    groups = [
        (0x0C, "BIAS_A",  "第一组偏移量（量级 1e-3，看着像 µT 级硬铁偏移）"),
        (0x24, "MATRIX_A","第二组（量级 ~1，像软铁矩阵的一行）"),
        (0xF0, "BIAS_B",  "第三组偏移量（量级 1e-3）"),
    ]
    L = []
    w = L.append
    w("/*")
    w(" * 磁力计（AMG）校准参数（自动生成，勿手改）")
    w(" *")
    w(" * 数据来源：%s（%d 字节）" % (display_name, len(d)))
    w(" * 生成方式：python tools/extract_oem_params.py <OEM_SYSTEM_DIR>")
    w(" *")
    w(" * 格式：整文件是一串 float32（小端），绝大多数为 0，只有下面几组有值。")
    w(" *")
    w(" * 【置信度说明 —— 务必看】")
    w(" *   数值本身是原厂跑 8 字校准后的真实结果，可信；")
    w(" *   但【每个 float 的语义】是从布局反推的，权威解释在传感器协处理器")
    w(" *   cmh1000 的固件里（代码未开源、逆向未完成）。")
    w(" *   因此这些常量只用于\"先把校准链路接上\"，真机精度仍需实测验证。")
    w(" */")
    w("#ifndef W2_OEM_CALIB_H")
    w("#define W2_OEM_CALIB_H")
    w("")
    w("#ifdef __cplusplus")
    w('extern "C" {')
    w("#endif")
    w("")
    for off, name, note in groups:
        w("/* %s：文件偏移 0x%02X —— %s */" % (name, off, note))
        w("#define W2_MAG_%s_X  (%+.6ff)" % (name, at(off)))
        w("#define W2_MAG_%s_Y  (%+.6ff)" % (name, at(off + 4)))
        w("#define W2_MAG_%s_Z  (%+.6ff)" % (name, at(off + 8)))
        w("")
    w("/* 文件偏移 0xEC：量级 ~32。地球磁场总场强典型 25~65 µT，")
    w(" * 故判断为标定时的【参考场强 (µT)】，可用于归一化 / 航向解算 */")
    w("#define W2_MAG_FIELD_UT  (%.6ff)" % at(0xEC))
    w("")
    w("#ifdef __cplusplus")
    w("}")
    w("#endif")
    w("")
    w("#endif /* W2_OEM_CALIB_H */")
    return "\n".join(L) + "\n", {
        "size": len(d),
        "float32_count": n,
        "nonzero": [{"offset": i * 4, "value": v} for i, v in enumerate(f) if v != 0.0],
    }


# ------------------------------------------------------------------ 其它资源统计

def survey(root):
    out = {}
    bat = os.path.join(root, "battery", "batinfo.bin")
    if os.path.exists(bat):
        d = open(bat, "rb").read()
        out["battery"] = {
            "file": "battery/batinfo.bin", "size": len(d),
            "guess": "8 字节文件头 + %d 条 x 108 字节记录（记录以 ?? f1 a1 5c 开头）"
                     % ((len(d) - 8) // 108),
            "note": "内容是计数/时间戳样式的历史记录，不像 电压->电量 查表，故未生成代码",
        }
    epo = os.path.join(root, "GNSS", "epo.bin")
    if os.path.exists(epo):
        d = open(epo, "rb").read()
        out["epo"] = {
            "file": "GNSS/epo.bin", "size": len(d), "head_hex": d[:8].hex(),
            "guess": "MediaTek EPO 星历二进制（145152 字节是 MTK 7 天 EPO 的典型大小）",
            "note": "需要 MTK GNSS HAL 的 EPO 注入 API；链接脚本里另有 ROM_EPO_RESERVED 区",
        }
    fonts = os.path.join(root, "font")
    if os.path.isdir(fonts):
        out["font"] = {
            "dir": "font/", "files": sorted(os.listdir(fonts)),
            "note": "*bpp.bin 是 CJK 点阵字库（244bpp=24x24、284bpp=28x28 等），"
                    "oem2uni/uni2oem 是 GBK<->Unicode 映射表",
        }
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("oem_dir", help="官方固件 SYSTEM 目录（含 wpanel/、amg_cali/ 等）")
    ap.add_argument("--proj", default=os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                    help="移植工程根目录，默认脚本上一级")
    ap.add_argument("--out-json", default=None, help="额外输出 JSON 报告路径")
    args = ap.parse_args()

    root = args.oem_dir
    wp = os.path.join(root, "wpanel")
    if not os.path.isdir(wp):
        sys.exit("找不到 %s —— 请指向官方 SYSTEM 目录（里面有 wpanel/）" % wp)

    txts = {os.path.splitext(f)[0]: os.path.join(wp, f)
            for f in os.listdir(wp) if f.endswith(".txt")}
    if not txts:
        sys.exit("wpanel/ 下没有 .txt 配置文件")

    reg_count, reg_thumb, reg_preview = 0, {}, {}
    if "WpanelConfig" in txts:
        reg_count, reg_thumb, reg_preview = parse_registry(txts["WpanelConfig"])
        ids = [str(i) for i in range(reg_count) if str(i) in txts]
    else:
        ids = sorted([k for k in txts if k.isdigit()], key=int)

    panels, unknown_all, dump = [], set(), {}
    for pid in ids:
        f, raw, unk = parse_panel(pid, txts[pid], 1)
        panels.append(f)
        unknown_all |= unk
        dump[pid] = raw

    # 未注册但存在的布局（如 D_6.txt）：也编进表里，但 registered=0
    extras = sorted(k for k in txts if k not in ids and k != "WpanelConfig")
    for pid in extras:
        f, raw, unk = parse_panel(pid, txts[pid], 0)
        panels.append(f)
        unknown_all |= unk
        dump[pid] = raw

    h1, c1 = emit_panel_header(panels, reg_count or len(panels), "原厂 V2.44")
    d1 = os.path.join(args.proj, "apps", "watchface")
    os.makedirs(d1, exist_ok=True)
    p1 = os.path.join(d1, "w2_panel_oem.h")
    p1c = os.path.join(d1, "w2_panel_oem.c")
    open(p1, "w", encoding="utf-8", newline="\n").write(h1)
    open(p1c, "w", encoding="utf-8", newline="\n").write(c1)
    print("[ok] %s" % p1)
    print("[ok] %s" % p1c)
    print("     注册表声明 %d 套；提取到 %d 条（其中 %d 条未注册：%s）"
          % (reg_count, len(panels), len(extras), ", ".join(extras) or "无"))

    bias = os.path.join(root, "amg_cali", "bias_data.bin")
    calib_report = None
    if os.path.exists(bias):
        h2, calib_report = emit_calib_header(bias, "amg_cali/bias_data.bin")
        p2 = os.path.join(args.proj, "hal", "drivers", "w2_oem_calib.h")
        os.makedirs(os.path.dirname(p2), exist_ok=True)
        open(p2, "w", encoding="utf-8", newline="\n").write(h2)
        print("[ok] %s" % p2)
    else:
        print("[skip] 没有 amg_cali/bias_data.bin")

    report = {
        "source": os.path.abspath(root),
        "registry_count": reg_count,
        "panels": [f["id"] for f in panels],
        "unregistered_layouts": extras,
        "panels_dump": dump,
        "unmapped_keys": sorted(unknown_all),
        "mag_calib": calib_report,
        "other": survey(root),
    }
    if args.out_json:
        os.makedirs(os.path.dirname(args.out_json), exist_ok=True)
        with open(args.out_json, "w", encoding="utf-8") as fh:
            json.dump(report, fh, ensure_ascii=False, indent=2)
        print("[ok] %s" % args.out_json)

    print("\n%-5s %-8s %-12s %-12s %-12s %-12s %s" %
          ("面板", "类型", "时间", "日期", "电量文本", "步数文本", "状态槽"))
    for f in panels:
        print("%-5s %-8s %-12s %-12s %-12s %-12s %s" % (
            f["id"], "digital" if f["clock_type"] == 0 else "analog",
            "(%d,%d)" % (f["time_loc_x"], f["time_loc_y"]),
            "(%d,%d)" % (f["date_loc_x"], f["date_loc_y"]),
            "(%d,%d)" % (f["batt_txt_loc_x"], f["batt_txt_loc_y"]),
            "(%d,%d)" % (f["step_txt_loc_x"], f["step_txt_loc_y"]),
            "(%d,%d,%dx%d)" % (f["status_rect_x"], f["status_rect_y"],
                               f["status_rect_w"], f["status_rect_h"])))
    if unknown_all:
        print("\n[提示] 未映射的键（原始值已进 JSON）：%s" % ", ".join(sorted(unknown_all)))


if __name__ == "__main__":
    main()
