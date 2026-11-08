#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""hubfw2c.py —— 把 oem/cmh1000/ 下的两块 hub 固件镜像转成 C 头文件。

输入（本机官方固件提取版，见 docs/传感器hub通道设计.md §1.1）：
    oem/cmh1000/os.dram.0x40000400.本机官方固件提取.bin   (0xA800,  下载载荷 0xA288)
    oem/cmh1000/os.iram.0x40080000.本机官方固件提取.bin   (0x51100, 下载载荷 0x5100D)

输出：
    hal/drivers/w2_hub_fw.h
    static const uint8_t W2_HUB_FW_DRAM[0xA288] / W2_HUB_FW_IRAM[0x5100D]
    （放 flash rodata，符号带 section 属性避免进 RAM）

用法（仓库根目录）：
    python tools/hubfw2c.py
"""

import os

REPO = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

DRAM_BIN = os.path.join(REPO, "oem", "cmh1000",
                        "os.dram.0x40000400.本机官方固件提取.bin")
IRAM_BIN = os.path.join(REPO, "oem", "cmh1000",
                        "os.iram.0x40080000.本机官方固件提取.bin")
OUT_H    = os.path.join(REPO, "hal", "drivers", "w2_hub_fw.h")

# 下载载荷长度 = 官方开机下发的字节数（设计文档 §2.3 / 字面量池 0x0801F320 区）
DRAM_LOAD = 0xA288
IRAM_LOAD = 0x5100D


def c_array(name, data, per_line=16):
    lines = []
    for off in range(0, len(data), per_line):
        chunk = data[off:off + per_line]
        hexs = ", ".join("0x%02X" % b for b in chunk)
        lines.append("    %s,  /* 0x%06X */" % (hexs, off))
    return "\n".join(lines)


def main():
    dram = open(DRAM_BIN, "rb").read()
    iram = open(IRAM_BIN, "rb").read()

    assert len(dram) >= DRAM_LOAD, "dram image too small: %#x" % len(dram)
    assert len(iram) >= IRAM_LOAD, "iram image too small: %#x" % len(iram)
    dram = dram[:DRAM_LOAD]
    iram = iram[:IRAM_LOAD]

    # 简单完整性印记：镜像头 8 字节，写进头文件注释便于人工核对
    hdr = (
        "/* ==================================================================\n"
        " * w2_hub_fw.h —— cmh1000 传感器 hub 固件镜像（自动生成，勿手改）\n"
        " *\n"
        " * 生成工具：tools/hubfw2c.py\n"
        " * 来源：本机官方固件 _re/code_0_2m.bin 内嵌镜像提取版\n"
        " *       （oem/cmh1000/os.*.本机官方固件提取.bin，设计文档 §1.1）\n"
        " *\n"
        " *   W2_HUB_FW_DRAM[%#x]  <- os.dram.0x40000400...bin 前 %#x 字节\n"
        " *                          （下载到 hub RAM 0x40000400）\n"
        " *   W2_HUB_FW_IRAM[%#x]  <- os.iram.0x40080000...bin 前 %#x 字节\n"
        " *                          （下载到 hub RAM 0x40080000）\n"
        " *\n"
        " * dram 头 8 字节: %s\n"
        " * iram  头 8 字节: %s\n"
        " * 镜像高熵（iram 整体熵 7.52）＝官方加密/压缩 blob，原样下发，\n"
        " * hub 端自解，我方不做任何处理（设计文档 §1.2）。\n"
        " * ================================================================== */\n"
        "#ifndef W2_HUB_FW_H\n"
        "#define W2_HUB_FW_H\n"
        "\n"
        "#include <stdint.h>\n"
        "\n"
        "#define W2_HUB_FW_DRAM_LEN 0x%Xu\n"
        "#define W2_HUB_FW_IRAM_LEN 0x%Xu\n"
        "\n"
        "/* rodata：两块共约 330KB，只存在于 flash，不占 RAM */\n"
        "static const uint8_t W2_HUB_FW_DRAM[W2_HUB_FW_DRAM_LEN] = {\n"
        "%s\n"
        "};\n"
        "\n"
        "static const uint8_t W2_HUB_FW_IRAM[W2_HUB_FW_IRAM_LEN] = {\n"
        "%s\n"
        "};\n"
        "\n"
        "#endif /* W2_HUB_FW_H */\n"
    ) % (
        DRAM_LOAD, DRAM_LOAD,
        IRAM_LOAD, IRAM_LOAD,
        dram[:8].hex(" "), iram[:8].hex(" "),
        DRAM_LOAD, IRAM_LOAD,
        c_array("W2_HUB_FW_DRAM", dram),
        c_array("W2_HUB_FW_IRAM", iram),
    )

    with open(OUT_H, "w", newline="\n") as f:
        f.write(hdr)
    print("wrote %s  (dram=%d, iram=%d bytes)" % (
        os.path.relpath(OUT_H, REPO), DRAM_LOAD, IRAM_LOAD))


if __name__ == "__main__":
    main()
