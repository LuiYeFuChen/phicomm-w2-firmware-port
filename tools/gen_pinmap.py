#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""
把「官方固件 AT+EGPIO=GPIO_GET 的原始输出」翻译成一张可读的引脚表。

输入：
  1) third_party/linkit_sdk/driver/chip/mt2523/inc/hal_pinmux_define.h
     —— 每个 pin 的 (mode -> 复用功能名) 对照表，芯片厂给的权威定义
  2) docs/atci_官方GPIO配置.txt
     —— 官方固件运行态下 49 个 pin 的 mode/dir/pull/output/input

输出：
  docs/官方引脚表.md           给人看的完整表格
  hal/drivers/w2_pinmap.h      给固件用的配置表（w2_gpio_init 消费）

重要坑（来自 at_command_gpio.c 的实现）：
  * 打印格式是 "%d %d %d%d%d %d %d" = mode dir pupd r1 r0 output input
  * 但 output/input 两列**只填了其中一列**：
        方向 = 输出 -> 只有 output 列有效
        方向 = 输入 -> 只有 input  列有效
    另一列是上一条循环残留的脏值，不能当数据用。
  * pin 0/1/2/3/10 只有一组上下拉，pull 打印成 "PUPD R0 *"；
    其余 pin 打印成 "PUPD R1 R0"。
"""
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
PINMUX_H = os.path.join(ROOT, "third_party/linkit_sdk/driver/chip/mt2523/inc/hal_pinmux_define.h")
DUMP_TXT = os.path.join(ROOT, "docs/atci_官方GPIO配置.txt")
OUT_MD = os.path.join(ROOT, "docs/官方引脚表.md")
OUT_H = os.path.join(ROOT, "hal/drivers/w2_pinmap.h")

# pin 0/1/2/3/10 走 pullsel（只有一组电阻），其余走 PUPD+R0+R1
PINS_WITH_PULLSEL = {0, 1, 2, 3, 10}

RE_DEF = re.compile(r"^#define\s+HAL_GPIO_(\d+)_([A-Za-z0-9_]+)\s+(\d+)\s*$")
RE_ROW = re.compile(r"^\s*(\d+)\s+(\d+)\s+(\d+)\s+(\d{2}\*|\d{3})\s+(\d+)\s+(\d+)\s*$")


def parse_pinmux():
    """-> {pin: {mode_int: func_name}}"""
    table = {}
    with open(PINMUX_H, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = RE_DEF.match(line.strip())
            if not m:
                continue
            pin, name, mode = int(m.group(1)), m.group(2), int(m.group(3))
            table.setdefault(pin, {})[mode] = name
    return table


def parse_dump():
    """-> {pin: dict(mode, dir, pull, out, in)}"""
    rows = {}
    with open(DUMP_TXT, "r", encoding="utf-8", errors="replace") as f:
        for line in f:
            m = RE_ROW.match(line)
            if not m:
                continue
            pin = int(m.group(1))
            if pin > 48:
                continue
            rows[pin] = {
                "mode": int(m.group(2)),
                "dir": int(m.group(3)),
                "pull": m.group(4),
                "out": int(m.group(5)),
                "in": int(m.group(6)),
            }
    return rows


def pull_decode(pin, pull):
    """把 pull 字段翻成人话 + 归还 (pupd, r1, r0)。"""
    pull = pull.replace("*", "0")   # 单档引脚的 "*" 只是占位符
    pupd, b, c = int(pull[0]), int(pull[1]), int(pull[2])
    if pin in PINS_WITH_PULLSEL:
        # 打印的是 "PUPD R0 *"，中间位其实是 R0
        r0, r1 = b, 0
        if pupd == 0:
            text = "无上下拉"
        elif r0:
            text = "上拉(单档)"
        else:
            text = "下拉(单档)"
    else:
        r1, r0 = b, c
        if pupd == 0:
            text = "无上下拉"
        else:
            # R1:R0 -> 阻值档位，MT2523 上 11 是最常用的上拉
            text = "上拉(档%s%s)" % (r1, r0) if (r1 or r0) else "上拉/下拉未选档"
            if (r1, r0) == (0, 1):
                text = "下拉(档01)"
            elif (r1, r0) == (1, 0):
                text = "上拉(档10)"
            elif (r1, r0) == (1, 1):
                text = "上拉(档11)"
            elif (r1, r0) == (0, 0):
                text = "上下拉使能但未选档"
    return text, pupd, r1, r0


# 人工标注：从别的证据（原理图/逆向/现象）确认的引脚用途。
# 只写确定的部分，猜的写 "?"。
KNOWN = {
    16: "UART0 RX（官方把它复用成 U0RXD，说明这颗芯片的调试口就引在这里）",
    17: "UART0 TX",
    36: "I2C0 SCL  ← 传感器总线时钟",
    37: "I2C0 SDA  ← 传感器总线数据",
    43: "面板 TE 撕裂信号（LPTE，输入）",
    44: "背光升压 EN（输出高=开）",
}


def main():
    pinmux = parse_pinmux()
    rows = parse_dump()

    missing = [p for p in range(49) if p not in rows]
    md = []
    md.append("# 官方固件引脚表（AT+EGPIO=GPIO_GET 实测 + SDK pinmux 定义翻译）\n")
    md.append("数据来源：`docs/atci_官方GPIO配置.txt`（官方固件运行态，屏幕正常点亮）\n")
    md.append("复用名来源：`hal_pinmux_define.h`（MT2523 芯片定义）\n")
    if missing:
        md.append("\n> 缺少这些 pin 的数据：%s\n" % missing)
    md.append("| PIN | mode | 复用功能 | 方向 | 上下拉 | 输出电平 | 备注 |")
    md.append("|----:|-----:|---------|------|--------|---------:|------|")

    entries = []
    for pin in range(49):
        r = rows.get(pin)
        if not r:
            continue
        fname = pinmux.get(pin, {}).get(r["mode"], "?")
        dir_txt = "输出" if r["dir"] else "输入"
        pull_txt, pupd, r1, r0 = pull_decode(pin, r["pull"])
        level = r["out"] if r["dir"] else r["in"]
        note = KNOWN.get(pin, "")
        md.append("| %d | %d | %s | %s | %s | %d | %s |" %
                  (pin, r["mode"], fname, dir_txt, pull_txt, level, note))
        entries.append(dict(pin=pin, mode=r["mode"], dir=r["dir"],
                            pupd=pupd, r0=r0, r1=r1, out=r["out"], fname=fname, note=note))

    # ---- 关键结论 ----
    md.append("\n## 由这张表直接得出的结论\n")
    md.append("1. **I2C0 在 pin 36/37**：官方把 36 复用成 `SCL0`(mode 1)、37 复用成 `SDA0`(mode 1)。"
              "本工程 `w2_i2c_init()` 只开了 I2C 控制器、**从没给这两个脚做 pinmux**，"
              "所以 I2C 信号根本没接到焊盘上——这就是扫描 0 个器件 ACK 的原因。\n")
    md.append("2. 官方 I2C 两脚 `dir=输入`、`无上下拉`：I2C 是开漏，方向由控制器驱动，"
              "板上已有外部上拉，所以这里不需要内部上下拉。照抄即可。\n")
    md.append("3. pin 16/17 在官方是 `U0RXD/U0TXD`（mode 1）：芯片的 UART0 被引到了这两个脚。"
              "若表壳上能找到这两个测试点，就能拿到真正的串口日志。\n")

    with open(OUT_MD, "w", encoding="utf-8") as f:
        f.write("\n".join(md) + "\n")

    # ---- C 头文件 ----
    lines = []
    lines.append("/*")
    lines.append(" * w2_pinmap.h —— 由 tools/gen_pinmap.py 自动生成，请勿手改。")
    lines.append(" *")
    lines.append(" * 数据来源：官方固件运行态 AT+EGPIO=GPIO_GET（屏幕正常点亮时）")
    lines.append(" *          + hal_pinmux_define.h 的复用功能定义。")
    lines.append(" *")
    lines.append(" * 用途：w2_gpio_init() 按这张表把 49 个引脚一次性恢复成官方状态。")
    lines.append(" *       官方是靠 bsp_ept_gpio_setting_init() 做的，那个函数从未编进本固件。")
    lines.append(" */")
    lines.append("#ifndef W2_PINMAP_H")
    lines.append("#define W2_PINMAP_H")
    lines.append("")
    lines.append("#include <stdint.h>")
    lines.append("")
    lines.append("typedef struct {")
    lines.append("    uint8_t  pin;      /* GPIO 编号 */")
    lines.append("    uint8_t  mode;     /* pinmux 功能号（0=纯 GPIO） */")
    lines.append("    uint8_t  dir;      /* 0=输入 1=输出 */")
    lines.append("    uint8_t  pupd;     /* 上下拉使能 */")
    lines.append("    uint8_t  r0;       /* 电阻档位 R0 */")
    lines.append("    uint8_t  r1;       /* 电阻档位 R1 */")
    lines.append("    uint8_t  out;      /* 输出电平（仅 dir=1 有意义） */")
    lines.append("    const char *func;  /* 复用功能名，调试用 */")
    lines.append("} w2_pin_cfg_t;")
    lines.append("")
    lines.append("#define W2_PIN_COUNT %d" % len(entries))
    lines.append("")
    lines.append("static const w2_pin_cfg_t w2_pinmap[W2_PIN_COUNT] = {")
    for e in entries:
        lines.append("    { %2d, %2d, %d, %d, %d, %d, %d, \"%s\" }," % (
            e["pin"], e["mode"], e["dir"], e["pupd"], e["r0"], e["r1"],
            e["out"], e["fname"]))
    lines.append("};")
    lines.append("")
    lines.append("#endif /* W2_PINMAP_H */")

    with open(OUT_H, "w", encoding="utf-8") as f:
        f.write("\n".join(lines) + "\n")

    print("已生成:")
    print("  ", OUT_MD)
    print("  ", OUT_H)
    print("引脚数:", len(entries))

    # 控制台里顺手把最关键的几条打出来
    print("\n关键引脚:")
    for p in (16, 17, 36, 37, 43, 44):
        if p in rows:
            print("  pin %-2d mode=%d dir=%d  %s" %
                  (p, rows[p]["mode"], rows[p]["dir"],
                   pinmux.get(p, {}).get(rows[p]["mode"], "?")))
    return 0


if __name__ == "__main__":
    sys.exit(main())
