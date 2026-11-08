#!/usr/bin/env python
# -*- coding: utf-8 -*-
"""BROM 读取固件写下的「开机自检报告」（0x08063000）。"""
import sys, os, struct, time, json
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from serial.tools import list_ports
from brom_dump import Link, handshake, find_new_port, read32

ADDR = 0x08380000
# 报告 68 个 word：word63=实际主频(kHz) word64=dvfs 返回码 word67=结束标记
# （旧版是 64 个 word、END 在 word63；固件把 word63 让给主频后 END 后移）
LEN = 68 * 4
MAGIC = 0x57325250
END = 0x454E4421
W_EXPECT_WC = 320 * 3          # 320 像素 × RGB888 3 字节 = 960
PMU_ADDR = 0x08390000          # 固件写的 PMU 快照：4 字节 magic + 256 字节寄存器
PMU_MAGIC = 0x554D5057         # "WPMU"
PMU_REF = os.path.join(os.path.dirname(os.path.dirname(os.path.abspath(__file__))),
                       "docs", "atci_官方PMU寄存器.json")


def main():
    limit = int(sys.argv[1]) if len(sys.argv) > 1 else 120
    # --port COMx：跳过"等新串口"，直接连指定口。
    # 设备在同一个 COM 号上反复插拔时，按"新端口"发现会永远等不到。
    fixed = None
    if "--port" in sys.argv:
        i = sys.argv.index("--port")
        if i + 1 < len(sys.argv):
            fixed = sys.argv[i + 1]
    base = {p.device for p in list_ports.comports()}
    link = None
    dl = time.time() + limit
    if fixed:
        lnk = Link(fixed, 115200)
        if lnk.open_retry() and handshake(lnk):
            link = lnk
            print("BROM 握手成功: %s（指定端口）" % fixed)
        else:
            try:
                lnk.close()
            except Exception:
                pass
    while link is None and not fixed and time.time() < dl:
        p = find_new_port(base, max(1, int(dl - time.time())))
        if not p:
            break
        lnk = None
        try:
            lnk = Link(p.device, 115200)
            if not lnk.open_retry():
                base.add(p.device); time.sleep(0.2); continue
            if handshake(lnk):
                link = lnk
                print("BROM 握手成功: %s" % p.device)
                break
            lnk.close()
        except Exception:
            try:
                if lnk: lnk.close()
            except Exception:
                pass
        base.add(p.device); time.sleep(0.3)

    if link is None:
        print("没等到 BROM")
        return 1

    data, st, note = read32(link, ADDR, LEN)
    pmu_raw = None
    try:
        pmu_raw, _st, _n = read32(link, PMU_ADDR, 4 + 256)
    except Exception:
        pmu_raw = None
    link.close()
    if not data or len(data) < LEN:
        print("读取失败: %s" % note)
        return 1

    w = struct.unpack('<68I', data[:LEN])
    if w[0] != MAGIC:
        print("报告魔数不符: 0x%08X（该扇区可能还没被写过）" % w[0])
        return 2

    print("\n================ 开机自检报告 ================")
    print("  构建指纹(build id)  = 0x%08X" % w[2])
    print("  启动次数            = %d" % w[1])
    print("  执行到第几步        = %d / 6" % w[3])
    print("  SystemCoreClock     = %u Hz (%u MHz)  ← 本工程恒 0，不作主频判据" % (w[4], w[4] // 1000000))
    print("  实际主频(word63)     = %u kHz (%u MHz)  %s"
          % (w[63], w[63] // 1000,
             "← 208MHz 正常" if w[63] == 208000 else
             ("← 停在 26MHz 默认档，升频没生效！" if w[63] == 26000 else "← 需人工判读")))
    dvfs_rc = struct.unpack('<i', struct.pack('<I', w[64]))[0]
    print("  dvfs 升频返回码(64) = %d %s" % (dvfs_rc, "(OK)" if dvfs_rc == 0 else "(非 0：升频失败)"))
    print("  ---------------- 引脚表 ----------------")
    print("  已套用引脚数        = %d / 49%s"
          % (w[16], "  ← 全表生效" if w[16] == 49 else "  ← 有引脚没配上！"))
    print("  ---------------- I2C 总线 ----------------")
    print("  init 成功的总线     = mask 0x%X%s"
          % (w[17], "".join(" I2C%d" % b for b in range(3) if (w[17] >> b) & 1)))
    print("  线路自检为空闲的总线 = mask 0x%X%s"
          % (w[31], "".join(" I2C%d" % b for b in range(3) if (w[31] >> b) & 1)))
    for bus, word in ((0, 34), (2, 35)):
        if w[word] == 0xFF:
            print("  I2C%d 空闲电平        = 该总线未引出" % bus)
        else:
            print("  I2C%d 空闲电平        = SCL=%d SDA=%d （1=高；都为 1 才说明有上拉）"
                  % (bus, (w[word] >> 1) & 1, w[word] & 1))
    for lbl, wu, wd in (("I2C0", 36, 38), ("I2C2", 37, 39)):
        print("  %s 加内部上拉     = SCL=%d SDA=%d   加内部下拉 = SCL=%d SDA=%d"
              % (lbl,
                 (w[wu] >> 1) & 1 if w[wu] != 0xFF else -1, w[wu] & 1 if w[wu] != 0xFF else -1,
                 (w[wd] >> 1) & 1 if w[wd] != 0xFF else -1, w[wd] & 1 if w[wd] != 0xFF else -1))
    print("  最终选中的总线      = I2C%d" % w[15])
    for bus in range(3):
        cnt = (w[30] >> (bus * 8)) & 0xFF
        acked = []
        for idx in range(112):
            if (w[18 + bus * 4 + (idx >> 5)] >> (idx & 31)) & 1:
                acked.append(0x08 + idx)
        shown = ", ".join("0x%02X" % a for a in acked[:16])
        if len(acked) > 16:
            shown += " …（共 %d 个）" % len(acked)
        print("  I2C%d 命中 %2d 个      = %s"
              % (bus, cnt, shown if acked else "无"))
    print("  ---------------- 测量链路自检 ----------------")
    names = {40: "引脚46 输出回环", 41: "引脚45 输出回环", 42: "引脚24 输入回环"}
    for k in (40, 41, 42):
        v = w[k]
        print("  %s = %s" % (names[k], "PASS（读回与驱动一致）" if v == 1 else
                              ("FAIL（读回不跟随，GPIO 读数不可信）" if v == 0 else "未执行")))
    print("  ---------------- 模块自检 ----------------")
    bmi_addr = (w[32] >> 8) & 0xFF
    bmi_id   = w[32] & 0xFF
    print("  BMI160  初始化      = %s   (总线 I2C%d, 地址 0x%02X, 芯片ID 0x%02X%s)"
          % ("PASS" if w[5] == 1 else ("FAIL" if w[5] == 0 else "未执行"),
             w[33], bmi_addr, bmi_id,
             "" if bmi_id == 0xD1 else "  ← 0xD1 才是 BMI160"))
    print("  YAS533  初始化      = %s" % ("PASS" if w[6] == 1 else ("FAIL" if w[6] == 0 else "未执行")))
    print("  MT2511  初始化      = %s" % ("PASS" if w[7] == 1 else ("FAIL" if w[7] == 0 else "未执行")))
    print("  flash 写读校验      = %s" % ("PASS" if w[8] == 1 else "FAIL"))
    print("  自检流程完整跑完    = %s" % ("YES" if w[9] == 1 else "NO（中途卡住或复位）"))
    print("  ---------------- 显示链路 ----------------")
    pscon, roicon, rc = w[43], w[44], w[45]
    if pscon == 0 and roicon == 0 and rc == 0:
        print("  （本版固件没有采集到显示数据，可能是旧镜像）")
    else:
        wc = pscon & 0x3FFF
        sel = (pscon >> 16) & 0x3        # DSI_PS_SEL 在 bit16..17（不是 15）
        rfmt = (roicon & 0x38) >> 3
        names = {0: "RGB332", 1: "RGB444", 2: "RGB565", 3: "RGB666", 4: "RGB888"}
        print("  PSCON               = 0x%08X  → DSI_PS_WC=%d 字节/包, PS_SEL=%d"
              % (pscon, wc, sel))
        print("  WROICON(ROI)        = 0x%08X  → 格式码=%d(%s), 图层使能=%d"
              % (roicon, rfmt, names.get(rfmt, "?"), (roicon >> 31) & 1))
        print("  apply_setting 返回  = %d %s"
              % (rc, "（OK）" if rc == 0 else "（非 0：格式未被识别，PSCON 不会被写入）"))
        if wc == 0:
            print("  ★ 结论：包大小仍为 0 → 长包发不完 → DSI_BUSY 死锁 → 黑屏")
        elif wc == W_EXPECT_WC:
            print("  ★ 结论：包大小正确（%d = 320 × 3 字节），像素通路已具备送显条件"
                  % W_EXPECT_WC)
        else:
            print("  ★ 结论：包大小非预期（期望 %d）" % W_EXPECT_WC)
    print("  结束标记(word67)     = %s" % ("OK" if w[67] == END else "异常 0x%08X" % w[67]))
    print("==============================================")

    dump_pmu_diff(pmu_raw)
    return 0


def dump_pmu_diff(raw):
    """把固件写下的 PMU 快照与官方运行态快照逐字节对比。"""
    print("\n================ PMU 快照对比（MT6385 0x00-0xFF）================")
    if not raw or len(raw) < 4 + 256:
        print("  没读到 PMU 快照（固件还没跑到那一步？）")
        return
    magic = struct.unpack('<I', raw[:4])[0]
    if magic != PMU_MAGIC:
        print("  魔数不符: 0x%08X（该扇区还没写过）" % magic)
        return
    ours = list(raw[4:4 + 256])

    if not os.path.exists(PMU_REF):
        print("  缺少官方参照 %s" % PMU_REF)
        return
    ref = json.load(open(PMU_REF, encoding="utf-8"))["regs"]

    diff = []
    for a in range(256):
        o = ours[a]
        r = ref.get("%04X" % a)
        if r is None:
            continue
        if o != r:
            diff.append((a, r, o))

    print("  官方非零 %d 个；我们与官方不同的寄存器 %d 个"
          % (sum(1 for v in ref.values() if v), len(diff)))
    if not diff:
        print("  完全一致")
        return
    print("  地址   官方  我们   说明")
    for a, r, o in diff[:60]:
        note = ""
        if r != 0 and o == 0:
            note = "← 官方开了，我们是 0"
        elif r == 0 and o != 0:
            note = "← 官方是 0，我们多写了"
        else:
            note = "← 值不同"
        print("  0x%02X   0x%02X  0x%02X   %s" % (a, r, o, note))
    if len(diff) > 60:
        print("  ...（还有 %d 个）" % (len(diff) - 60))


if __name__ == '__main__':
    sys.exit(main())
