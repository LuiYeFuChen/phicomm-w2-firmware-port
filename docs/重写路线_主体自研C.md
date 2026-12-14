# W2 固件重写路线：主体自研 C + 关键二进制/数据沿用

> 日期：2026-12-14
> 决策：用户确认采用「主体自研 C + 关键二进制/数据沿用」路线，替代全盘复刻官方固件。

---

## 一、为什么"语言"不是障碍

官方固件的编译链铁证：`FreeRTOS/Source/portable/GCC/ARM_CM4F/port.c`
→ 官方 = **GCC + FreeRTOS + Cortex-M4F + MT2523 HAL**，与自研固件同源同工具链。
所以"重写"不是翻译语言，而是用同一套工具链重新实现功能逻辑。

**真正的边界只有两个：**
1. **私有协议语义是否破解完整**（41B 数据、@17/@20 心率、蓝牙 GATT、私有同步）→ 时间问题，不是可能性问题。
2. **闭源二进制能否被代码替代**：
   - WiFi 固件 bin（跑在 MT5931 片内 MCU，看不到内部代码）→ **无法用语言重写**，只能加载。
   - 蓝牙协议栈 → 可换 NimBLE 等开源栈，但代价远高于收益。
   - 字库 / NVDM / LCD 屏参 → **是数据不是代码**，正确做法是提取复用，不必重写。

结论：目标从"复刻官方每个字节"改为"功能等价的自研固件"。第④层只是几个二进制资源，第③层补样本即可，主体全是我们自己的 C。

---

## 二、分阶段路线与状态

| 阶段 | 内容 | 依赖设备 | 状态 |
|---|---|---|---|
| ① SDIO 物理层探测 + 芯片 ID | 纯自研 C，确认 MSDC1↔MT5931 链路通 | 是（真机验证） | ✅ 真机已验证：应用跑通、`WIFI?` 返回 init=-1/card=0（MT5931 未上电，缺供电脚定论）；探测代码本身工作正常 |
| ⓪ 门控崩溃修复（前置） | `w2_lowbatt_gate` 移到 `pmu_init()` 后 | 是 | ✅ 12-11 修复曾丢失，本次真机复现并重新修复、验证通过 |
| ② WiFi 固件下载 + link up | 固件 bin 经 CMD53 下载到 MT5931 | 是 | 待阶段①确认链路后 |
| ③ 完整 802.11 栈编译 | nic/common/mgmt 63 文件 + lwIP netif | 否（可先编译） | 未开始 |
| ④ 心率/步数语义对齐 | 41B / @17@20 真机样本对齐 | 是（真机抓包） | 静态到头，等样本 |
| ⑤ 二进制资源提取工具 | 字库/NVDM/屏参从官方分区提取 | 否 | 部分已有 extract_oem_params.py |

---

## 三、阶段①实现细节（本次落地）

**现状摸清**（比预想更"生"）：
- `w2_wifi_kal.c` 是框架：SDIO 适配函数写了，但没进 Makefile、没被调用、`w2_wifi_sdio_init()` 从未实现。
- CMD53 字段写错：代码用 `is_block`，真实 SDK（`hal_sdio.h:411`）是 `block` + `operation`。
- WiFi 电源脚无定论；原代码填 GPIO22，但 GPIO22 已实证 = 传感器 LDO 使能，绝不能复用。

**修正与新增：**
- `w2_wifi_kal.c`：修正 `cmd53.block` + `cmd53.operation = HAL_SDIO_INCREMENTING_ADDRESS`；`W2_WIFI_PWR_GPIO` 默认 -1（不动任何 GPIO），可用 `-DW2_WIFI_PWR_GPIO=N` 指定。
- 新建 `hal/drivers/w2_wifi_probe.c/.h`（纯自研 C，不依赖任何 MT5931 驱动）：
  - pinmux pin4-9 → mode2（MC1_A_*，官方引脚表实证）
  - `hal_sdio_init(PORT_1)` —— SDK 内部跑 CMD5→OCR→RCA→CCCR，成功即有卡应答
  - CMD52 读 function0：CCCR 前4字节、SDIO Vendor@0x100（MTK=0x0270）、Product@0x102
  - CMD52 读 function1：MCR_WCIR@0x00，期望 `0x00005931`（MT5931 芯片 ID）
- CDC 新增 `WIFI?` 命令 → `send_wifi_probe()` 打印 init 返回码 / card / vendor / prod / CCCR / MCR_WCIR / MT5931 标志。
- `w2_wifi_probe.c` 加入 Makefile ARM_PORT；`w2_wifi_kal.c` 刻意不加入（依赖 GLUE 类型，等阶段③）。

**SDK API 核对（避免猜字段）：**
- `hal_sdio_command52_config_t` = {direction, function, read_after_write, stop, data, address}
- `hal_sdio_command53_config_t` = {direction, function, block, operation, count, address, buffer}
- `HAL_SDIO_PORT_1 = 1`；CMD52 读回值写入 `command52_config->data`（hal_sdio_internal.c:651）

**编译结果：**
- 通过（EXIT 0），无 error，唯一 warning 是 SDK 既有的 `HAL_KEYPAD_FEATURE_POWERKEY` 重定义。
- 符号落位：`send_wifi_probe`@0x0801cbe4、`w2_wifi_probe_run`@0x0801dce8；`probe.c` 单独编译 0 warning。
- 产物 `build/w2_firmware.bin` md5 = `0645a657f25e0a7d4d1d1cd6ee770bf1`。**未刷机**，等用户决定。

---

## 四、真机验收结果（2026-12-14）

刷机前发现并修复了一个前置致命 Bug：`w2_lowbatt_gate()` 被放回 `pmu_init()` **之前**（main.c 门控@1168 vs pmu_init@1200），它在 PMU LDO 就绪前调 `hal_charger_meter_init()` 触发 HardFault——这正是 12-11 已修复但**从未 git commit、后来丢失**的问题。按 12-11 验证位置重新修复后（门控移到 pmu_init@1199 之后、dvfs 之前），正式版 md5 `bd4d04adeaa2b9c7bef138d565d255a8` 真机全部通过：

- `W2 UP=` / `STAT?` flush=38 lvfree=61292 **lowbatt=0**（门控正确放行，低电保护保留）
- `BATT?` mV=4301 pct=99 chg=1；`TIME?` 2018-01-01 01:29:01 W0
- **T3 poll 在 1Hz 正常运行且未导致崩溃**（T3 实现真机无害得到验证）

> 验收注意：必须用持久串口会话（保持 DTR）。关闭/重开串口时 DTR 变化会触发 MT2523 复位回 BROM，表现为 `REPORT` 回 `SFQPSU`（逐字节 +1），是假象不是应用崩溃。

### 阶段① `WIFI?` 实测

```
WIFI init=-1 card=0 vendor=0x0000 prod=0x0000
CCCR 全 0
MCR_WCIR=0x00000000 mcr_ok=0 MT5931=0
```

`hal_sdio_init` 返回 -1，MSDC1 无卡应答。这是**预期内**结果：探测代码 `W2_WIFI_PWR_GPIO=-1` 默认不动任何 GPIO，而 GPIO22 已确认是传感器 LDO 而非 WiFi 电源，MT5931 很可能未上电 → SDIO 扫不到卡。**探测代码本身工作正常**（命令按预期打印全部字段）。

### 进入阶段②的前置条件

1. **先确定 MT5931 供电脚/复位脚**（真机硬件确认，不要猜）——这是当前唯一硬阻塞。
2. 若找到电源脚，用 `-DW2_WIFI_PWR_GPIO=N` 重编，先验证 `WIFI?` 变 `init=0 card=1`。
3. 再看 `MT5931=1`（MCR_WCIR 低16位=0x5931）确认芯片 ID，方可进入固件下载。
4. 若 `init=0 但芯片ID不对`：查 function1 是否就绪，加延时或查 SDIO 中断脚（EINT13/pin15 候选）。

---

## 五、下一阶段预告

阶段②：把 `oem/mt5931/wifi_fw_0x203000.bin`（136KB，从原厂 flash 0x203000 提取）经 CMD53 下载到 MT5931，按官方 `wlanImageSectionDownload` 序列：设 FWCFG → 使能 FWDL → 设 FWDLDSAR → 循环下载 → 等 DL_OK。仍用纯自研 C，不引入 Linux 驱动。
