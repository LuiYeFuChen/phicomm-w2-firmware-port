# 传感器 Hub 通道设计（cmh1000）——逆向结论 + 实施方案

> 撰写：架构师（Bob/高见远）
> 日期：2026-11-09
> 性质：R1-R4 研究产出。所有结论均标注证据（反汇编地址 / 文件偏移 / 文档行号）。
> 反汇编基址换算：`_re/disasm.txt` 为 `_re/code_0_2m.bin` 的线性反汇编，文件偏移 X ↔ 运行地址 0x08000000+X（disasm 首行向量表 `08000000` 可证）。

---

## 0. 一页结论

| 问题 | 结论 | 置信度 |
|------|------|--------|
| hub 接口 | **SPI3（HAL_SPI_MASTER_3），pin25/26/27/28 mode5，硬件片选（MA_SPI3_A_CS）** | 高（官方代码直证） |
| SPI 模式/时钟 | **CPOL=0 / CPHA=0（PHASE0），时钟 6291456 Hz**；数据 4 字节对齐（DMA 约束）。⚠ 2026-11-25 修正：原文写 CPHA=1 是把 `bit_order` 字节误读成 phase，代码 `w2_hub.c:24-28,45` 实证为 PHASE0【证】 | 高（代码侧）/ 真机未闭环 |
| 协议形态 | **MTK nanohub 类"寄存器+邮箱"协议**：SPI 帧 = `[命令字节][4字节大端地址][数据]`；hub 寄存器窗口 `0x1800xxxx`，RAM 窗口 dram `0x40000400` / iram `0x40080000`。⚠ "非 Bosch BHI"结论 2026-11-25 降级：传输层是 MTK 私有【证】，但下载载荷内有 `accPower/gyrPower/stepPower`、`HR Set Power: %d` 等 BHI 风格命名【证】——归属为厂商兼容层【推】，见 §1.3 | 高（帧格式）/ 中（命令语义） |
| 固件下载 | 官方每次开机下发两块镜像：dram 0xA288 字节→0x40000400，iram 0x5100D 字节→0x40080000，**256 字节块写+回读校验**，最后写 `reg 0x18001000 = 0x5100D` 触发启动 | 高 |
| 镜像来源 | 就在主控固件 `_re/code_0_2m.bin` 内：**偏移 0x19030C（dram，0xA800 区域）**、**0x19A684（iram）**。已提取至 `oem/cmh1000/`。镜像高熵（iram 整体熵 7.52）＝加密/压缩 blob，**我方无需解密，照抄下发，hub 端自解** | 高 |
| 事件回收 | 主机**轮询 hub 寄存器 0x180010C0**（邮箱状态），读回缓冲中扫 `0xFF`+`'1'`(0x31) 包头，包长字段在偏移+9 | 中 |

**最大不确定性**：① hub 的复位/进入下载模式的触发方式（有无专用 RST/BOOT GPIO）；② hub 与主控之间有无中断线（官方 pin24 GPIO24 输入下拉是嫌疑对象）；③ 邮箱包各字段语义与 CRC32 参数。均给出 T1/T2 在线验证法（§4）。

---

## 1. R1：cmh1000 镜像本身

### 1.1 文件与出处
- 官方升级包里的两个文件（`C:\Users\Clevo\Downloads\W2\cmh1000\`，已复制到 `oem/cmh1000/`）：
  - `os.checked.dram.0x40000400` 43 008 B（0xA800）
  - `os.checked.iram.0x40080000` 332 288 B（0x51200）
- **重要修正**：逐字节比对发现，升级包版本与本机官方固件内嵌版本**不一致**（dram 首个差异在偏移 0x2DC，iram 在 0xB6）——是不同版本的 hub 固件。**以本机固件内嵌版为准**（保证与该表身上跑的版本一致）：
  - dram 内嵌于 `_re/code_0_2m.bin` 偏移 **0x19030C**（下载长度 0xA288，即下载区不含尾部 0x578 字节）
  - iram 内嵌于偏移 **0x19A684**（下载长度 0x5100D）
  - 已提取为 `oem/cmh1000/os.dram.0x40000400.本机官方固件提取.bin`（0xA800）与 `oem/cmh1000/os.iram.0x40080000.本机官方固件提取.bin`（0x51100，前 0x5100D 为下载负载）

### 1.2 镜像格式
- iram 镜像头部（明文，0x00-0x5F）：
  ```
  00: 06 07 00 00   ← 版本/magic
  08: 00 04 08 40   ← 0x40080400（数据指针，= 加载基址 0x40080000 + 0x400）
  14: 73 00 08 40   ← 0x40080073：Thumb 入口地址（bit0=Thumb）
  60 起为代码/数据体
  ```
  （证据：`xxd oem/cmh1000/os.checked.iram.0x40080000 | head`）
- **熵分析**（`oem/cmh1000/` 实测）：iram 整体熵 **7.522**，仅首 4K 块为 4.15（低熵头）；dram 整体熵 5.49、无高熵块（明文数据/表）。⇒ iram 主体为加密或压缩 blob。**无需逆**：官方固件原样下发、hub 端解密；我们也原样下发即可。
- 字符串表：两镜像内**几乎无可读字符串**（仅少量乱码），不像 Bosch BHI/BHY 固件（BHI 有特征 meta event / FIFO 描述符 / "BHI" "BST" 字符串）。结合主控固件侧大量 `NANOHUB:` 日志（§2），判定为 **MTK 私有 nanohub 架构**（hw type 5254 = hub 型号，与 `AT+ESENSOR` 回显 `CWM SDK-VER ... hw type: 5254` 一致；CWM = 厂商/项目代号，镜像无字符串可交叉验证，标"未确认"）。
- 向量表：镜像**不是**标准 Cortex-M 镜像（无 0x4008xxxx 栈顶+复位向量布局），由 hub 的 boot ROM 按头部入口 0x40080073 拉起。**不再需要 objdump 反汇编镜像本身**（加密态反汇编无意义）。

### 1.3 ★ 2026-11-25 离线复核（三方一致性 + 归属张力点）

**A. 下发数据三方一致性【证】——真机验证前消除的最大离线风险**：
- `w2_hub_fw.h` 的 C 数组 `W2_HUB_FW_DRAM[0xA288]` == `os.dram...本机官方固件提取.bin` 前 0xA288 字节：**True**
- `W2_HUB_FW_IRAM[0x5100D]` == `os.iram...本机官方固件提取.bin` 前 0x5100D 字节：**True**
- 提取版 == `_re/code_0_2m.bin` 偏移 0x19030C/0xA800 与 0x19A684/0x51100 的切片：**True**
- ⇒ **编译进固件的下发数据与官方内嵌镜像逐字节一致，来源可追溯**。排除"镜像版本错配/生成器错误导致下载失败"。
- **纠正**：`os.checked.*` 是升级包版本，**不是** `HUBDL` 实际下发内容；实际下发的是 `os.*.本机官方固件提取.bin`（经 `w2_hub_fw.h` 编译进 rodata，`w2_hub.c:38` include）。两版差异：dram 共 31087B 不同，iram 共 322659B 不同【证】。

**B. 固件基线 manifest（真机对照用）【证】**：
| 文件 | 大小 | sha256 |
|---|---:|---|
| `os.checked.dram.0x40000400` | 43008 (0xA800) | `fa07eb01052012f93c2c03be6e0f90f4e34c258565c6cfda996ccafd480d8b04` |
| `os.checked.iram.0x40080000` | 332288 (0x51200) | `8c889b6dc640661eaf7456e47a1e54a13bc6baecbdc0d1b906597a1d04e2d088` |
| `os.dram...本机官方固件提取.bin` | 43008 (0xA800) | `4e37d616964b1aeeb1e21de8b708d1cb449f1b9283aa0464e05b91606a81e82d` |
| `os.iram...本机官方固件提取.bin` | 332032 (0x51100) | `11208f7f997951141d22f48ccf3dc66550ad517445daf318ecb8642eb5682eea` |

iram 头（两版相同）：`06 07 00 00` 版本、`00 04 08 40` 数据指针 0x40080400、`73 00 08 40` Thumb 入口 0x40080073【证】；dram 前 64B 全零。

**C. BHI 归属张力点【证·字符串，归属【推】】**：dram 载荷偏移 0x720–0x7A0 存在
`accPower/gyrPower/magPower/stepPower/flatPower/doubleTapPower/anyMotionPower/noMotionPower/stepCntPower`，
0x52BC 起有 `%s accPower: on=%d, state=%s` 日志格式串，0x5C58 起有 `SUBSTATE_CONFIG_*/SUBSTATE_TASK_*/SUBSTATE_HB_*`
状态机串，0x7250 有 `HR Set Power: %d`。而 `BHI` 字面量在两份镜像和主控固件中均 **0 命中**，`NANOHUB` 在主控固件 46 次。
⇒ 传输层 MTK 私有【证】；hub 内部传感器 API 层可能是 Bosch BHI 风格兼容层【推】，**不改变实施方案**（下载协议取自主控反汇编）。

### 1.4 ★ 2026-12-07 外部公开资料交叉验证（归属定案 + 三处独立印证）

**A. 芯片归属定案【证·三方公开源】——放弃"Bosch 类"表述**：
- CSDN《Android以及IoT设备传感器软件开发总结》（zoosenpin，2024-09-11）原文：
  `Cywee CMH1000 sensor hub (tensilica CPU, 224KB DRAM, 336KB IRAM, SRAM 1V) is designed by Realtek, software is designed by Cywee.`
  同文 2022-04-01 补注：`CMH1000 IC is designed by Realtek, software is designed by Cywee.` 并明确 CMH1000 带 PDR 算法。
- **Cadence 官网合作伙伴页**（cadence.com/tensilica-ip/partners）：`CyweeMotion's Sensor Fusion Hub™ software has been optimized for Cadence Tensilica Fusion F1 DSP`。⇒ CPU 是 **Tensilica Xtensa Fusion F1**，与 Bosch BHI160 的 **ARC EM4** 是两套不同架构。
- 联强国际代理页：CyweeMotion 为**台湾工研院（ITRI）spin-off**，客户含 HTC/Lenovo，产品定位 DSP-based motion & voice context hub。
- ⇒ **定案**：CMH1000 = Realtek 设计 ASIC + Cywee（台湾奇崴）软件 + Tensilica Fusion F1 DSP，224KB DRAM/336KB IRAM/1V SRAM。§1.3 的"BHI 风格兼容层"降级解释成立：dram 内 `accPower/stepPower` 等命名是 Cywee 兼容 Android sensor stack 的命名习惯，**不代表芯片是 BHI**，不再作为归属疑点。

**B. SPI 模式独立印证【证·第二信源】**：同作者 CSDN《SPI总线知识总结》给出 `mems_init.c` 代码：
```c
spi_config.polarity = HAL_SPI_MASTER_CLOCK_POLARITY0;
spi_config.phase    = HAL_SPI_MASTER_CLOCK_PHASE0;
```
⇒ 外部独立资料确认 **CPOL=0/CPHA=0（mode 0）**，与 §0 的 2026-11-25 修正（原文把 bit_order 误读为 phase）一致。**排除我方按 mode1 实现的可能**。

**C. ★ DataRAM 保留区与下载地址完美吻合【证·决定性交叉验证】**：
同文原文：`CMH1000 sensorhub侧DataRAM开始地址保留1024字节，给SPI传输用，分成TX和RX，各512 bytes；sensorhub侧封包最大是269 bytes（包括header和payload）。`
- 外部资料明确说的是 **DataRAM**（不是 IRAM）：DataRAM 基址 `0x40000000` 的前 1024B 留给 SPI 邮箱 ⇒ 有效数据从 **+0x400** 起。我方实测 **dram 下载目的恰为 `0x40000400` = 基址 +0x400**，逐字节吻合【证·决定性】。
- IRAM 侧外部资料未提及；我方 iram 下载目的为基址 `0x40080000`（无偏移），但 iram 镜像头内的数据指针 `00 04 08 40` = **0x40080400 = 基址 +0x400**，与"镜像按 +0x400 布局"的惯例一致【证·旁证，非同一信源直接陈述】。
- 外部说的"每侧 512B TX/RX 邮箱"✅ 解释了 §2.2 我方的"寄存器+邮箱"协议推断；"封包最大 269B"✅ 与 §2.2 实测包长 `pkt[+9]+14`、收事件 ≤268B、下发帧总长 275B 在同一量级（269~275）。
- ⇒ **独立信源从协议设计层面证实了 §2.2 的邮箱模型**，T1/T2 的实现方向无需改。

**D. Cywee 上层 host API 命名体系【证·GitHub `cwm2018/cmh1000-mt2523-doc`】**：
该仓库（已克隆，`docs/content/virsens/virsens_sleeping.md`）是 CMH1000 睡眠虚拟传感器的 host 集成说明，暴露真实 API 形态：
```c
struct sensor_hub_sensor_params_t params;
params.cmd = SH_CMD_HOST_SET_PARAM_POWER_STATUS;   /* 或 SH_CMD_HOST_SET_PARAM_DATE_TIME */
params.data_addr = &pwr_state;
sensor_manager_setSensorParameters(SENSOR_TYPE_SLEEPING, &params, len);
```
枚举：`pwr_state_id_t { SYS_PWR_AWAKE/SUSPEND/CHARGING/DISCHARGING/OPERATION/LEAVE_SLEEP }`；`struct system_time_t { day, time }`（day=1109 表示 11/09，time=1630 表示 16:30）。
⇒ 印证 §2.3 的 `SH_CMD_*` 命令号体系与 T3 阶段"配置传感器/喂系统状态"语义；T3 若要接入睡眠/久坐虚拟传感器，需按此 API 语义送 `SYS_PWR_*` 与日期时间。

**E. 公开资料边界**：三个渠道均无 CMH1000 底层 SPI 帧格式（命令字节/地址编码/CRC 参数）——网上只有 API 层与芯片参数。**结论：下载协议只能继续取自主控反汇编（我方路线是唯一可行路径）**，外部资料仅用于校验，不需改动 T1/T2 代码。

---

## 2. R2：官方主控固件的 hub 主机侧代码（已定位）

nanohub 主机栈整体位于 **0x0801E000–0x08022700** 区间。关键函数与字面量：

### 2.1 SPI 通道证据链（hub = SPI3 的直接证据）
1. `0x080226F4`（hub 总线初始化入口，由 `0x08022720` 的 boot 链调用）：
   ```
   r0=0, r1=3, r2=&cfg{0x00600000, 00, 01, 00, 00}
   bl 0x801E88C          ; spi 总线建立：port=3, freq=0x600000=6291456Hz, phase=1, polarity=0
   ```
   字面量池 0x08022706-0x8022712（`movw r3,#0x600000` / `movs r1,#3` / `strb r3,[sp,#5]`）。⇒ **SPI 端口=3（HAL_SPI_MASTER_3），CPHA=1/CPOL=0，6.291456 MHz**。
2. `0x0801E88C`：把端口字节存入全局 `0x10317BB8`，调 `0x08036EF4(port, cfg)`（=SDK `hal_spi_master_init`，参数即 `hal_spi_master_config_t{frequency, slave_port=0, phase, polarity}`），再调 `0x0803701C`/`0x0803723C`（高级配置/时钟）。
3. `0x0801E968`（总线写）与 `0x0801E9FC`（总线写+读）分别调用 `0x08037074` 与 `0x08037118`——这两个函数特征 = SDK `hal_spi_master_send_dma / send_and_receive_dma`：入口 `cmp r0,#3; bhi → 错`（4 端口检查）、发送缓冲 4 字节对齐检查（`lsls r3,r1,#30; bne → 错`）、全局方向数组 `g_spi_direction[]`（0x10362F08）、per-port sleep lock（对应 `hal_spi_master.c` 的 `"SPIM0..3"` sleep handler）。（SDK 对照：`third_party/linkit_sdk/driver/chip/mt2523/src/hal_spi_master.c`、`inc/hal_spi_master_internal.h`）
4. 排除 I2C：I2C0/1/2 寄存器基址 0xA0210000/0xA0220000/0xA01B0000 在全固件中只出现在驱动自身的寄存器表（0x081F3D3C 起）与启动初始化表（0x0800D364），**nanohub 区间无任何 I2C 基址引用**；SPI 基址 0xA0110000-0xA0140000 也只在 `spi_master_register[]` 表（0x081F3A90）。两者都走 SDK HAL，但端口/相位/频率证据（第 1 条）钉死 SPI3。

### 2.2 SPI 帧格式（hub 寄存器/邮箱协议）
传输层操作表在 `0x0802648`（存入 ctx `0x10318240` 的 +8..+36）：

| ctx 偏移 | 函数 | 功能 | SPI 帧头 |
|---|---|---|---|
| +8 / +12 | 0x0802570 / 0x0802564 | lock / unlock（信号量 0x10318238） | — |
| +16 | 0x080236D | 下发命令/事件到 hub 邮箱 | `[0]=0x0B`, `[1..4]=0x00000040`（大端地址 0x40）, `[5..]`=包体, 总长 275 |
| +20 | 0x080258D | 收事件（先轮询 reg 0x180010C0） | 见下 |
| +24 | 0x0802325 | 写 hub 寄存器 | （13 字节事务） |
| +28 | 0x08024E8 | 读 hub 寄存器 | `[0]=0x02`, `[1..4]=addr`(大端), 收 13 字节, 结果在回包 [525..528]（即 rx+9..12） |
| +32 | 0x08023B4 | **块写**（下载用） | `[0]=0x05`, `[1..4]=addr`(大端), `[5..]`=data（内部有 8 字节交错重排） |
| +36 | 0x0802478 | **块读**（校验用） | `[0]=0x0A`, `[1..4]=addr`(大端), 回读 data |

- 收事件流程（0x080258D）：读寄存器 `0x180010C0` → 拿到计数 → 块读/收 0x204 偏移缓冲（ctx+44）→ 在 ≤268 字节内扫 `0xFF` 后跟 `'1'`(0x31) 的包头，包长 = `pkt[+9]+14` → 上层分发（0x08021030）。⇒ **无需中断 GPIO，纯轮询模型**（官方是否还挂 INT 线未确认，见 §5）。
- 包校验：CRC 用 **CRC-32（多项式 0x04C11DB7，4-bit nibble 表）**，表在 `0x081902CC`（表头字节 `00 00 00 00 B7 1D C1 04 …`，即 0x04C11DB7 的小端 nibble 表），计算函数 `0x0801ED4C`，包内校验于 `0x0801EDB0`（对比包尾 4 字节）。init/xorout 参数未完全确认（§5）。

### 2.3 开机下载序列（T2 的蓝本）
主流程 `0x0801F164`（`NANOHUB: CMH1000 initial pattern start` 的所有者），由 init 任务 `0x0801F794` 调用、**失败重试 3 次**：

1. **寄存器初始化**（写 hub 寄存器，op+24，共 15 条，字面量池 0x0801F2C8-0x801F31C）：
   ```
   0x18001018 = 0x00188534      0x1800AE3C = 0x00041040
   0x1800A068 = 0x00300003      0x1800A060 = 0x00000005
   0x1800A064 = 0x00030000      0x1800AE60 = 0x06A03F02
   0x1800AE44 = 0x0003A05B      0x1800A074 = 0x00DDD178
   0x18001100 = 0xFFFFFFFF      0x18001104 = 0xFFFFFFFF
   0x18001164 = 0x00000007      0x18001094 = 0x00000007
   0x18009430 = 0x00000001      0x1800AEF0 = 0x001C0000
   0x1800A100 = 0x44002000
   ```
2. **可选 RAM 自检**（`0x08020968`，日志 `[oem_sensors] cmh1000 ramtest = (0x%08x)`）：向 hub RAM 写 0x55/0xAA 图案——0x40000400 长 0x37C00、0x40080000 长 0x54000（r3 参数），回读比对并记录哪个 32-bit 字错。
3. **下载**（`0x0801EFF4`，256 字节块循环 + `0x0801E9FC` 回读 + `memcmp 0x0817FB98` 校验，错则置错误状态 0x080207A0）：
   - 源 `0x0819030C` → 目的 `0x40000400`，长 **0xA288**（调用点 0x0801F24C，字面量 0x0801F324/328/32C 区）
   - 源 `0x0819A684` → 目的 `0x40080000`，长 **0x5100D**（调用点 0x0801F25A）
4. **启动**：写 `reg 0x18001000 = 0x0005100D`（= iram 下载长度，推断为"镜像长度/启动触发"寄存器，推断标"未完全确认"）。
5. 日志 `NANOHUB: PASS: firmware download has finished`（0x0819A655）/ `ERR: ret(%d)`（0x0819A63E），随后通知事件（0x0801BECC）并查询传感器列表（0x08020DE0，命令 0x1090）。
6. 命令号语义：0x1091 = "下发传感器配置"（sensor=%d enable rate latency，见 `0x08020E60` 与字符串 `NANOHUB: sensor=%d, enable=%d, rate=%d, latency=%d` 0x081EB7F6）；0x1090 = 查询。

---

## 3. R3：SPI3 硬件通道确认（SDK 侧）

- **引脚复用**：`hal_pinmux_define.h` L229/239/249/259：`HAL_GPIO_25_MA_SPI3_A_CS / 26_…_SCK / 27_…_MOSI / 28_…_MISO` 均为 mode 5 —— 与官方运行态引脚表（`docs/官方引脚表.md` L34-37）完全一致。
- **端口**：`SPI_MASTER3_BASE = 0xA0140000`（`mt2523.h` L154）；SDK 官方示例 `project/mt2523_hdk/hal_examples/spi_master_polling/src/main.c` L46-57 就是 **HAL_SPI_MASTER_3 + 这 4 个脚**（示例频率 1 MHz；官方固件实跑 6.29 MHz）。
- **片选**：CS 走 **pinmux 硬件片选**（示例即把 pin25 设为 `MA_SPI3_A_CS` 功能，不手动拉 GPIO）。官方运行态 pin25 = mode5 输入、电平 1（空闲高）。MISO(pin28) 官方配了下拉（档01），移植时对齐。
- **API 形态**（`driver/chip/inc/hal_spi_master.h`）：
  ```c
  hal_spi_master_config_t cfg = {
      .slave_port      = HAL_SPI_MASTER_SLAVE_0,
      .clock_frequency = 6291456,          /* 官方值；调试期可先 1e6 */
      .phase           = HAL_SPI_MASTER_CLOCK_PHASE1,
      .polarity        = HAL_SPI_MASTER_CLOCK_POLARITY0,
  };
  hal_spi_master_init(HAL_SPI_MASTER_3, &cfg);
  hal_spi_master_send_and_receive_polling/dma(HAL_SPI_MASTER_3, &send_and_receive_cfg);
  ```
  注意：**DMA 路径要求发送/接收缓冲 4 字节对齐**（0x08037074 入口检查），环形/静态缓冲即可。
- 可复用源码：无现成 nanohub 主机代码（SDK `middleware/MTK/sensor_subsys` 只是算法适配层，无 hub 总线）；直接按 §2.2 自建薄驱动。

---

## 4. 分阶段任务列表（给工程师寇豆码）

### T1 —— SPI3 通道打通 + hub 存活探测（CDC 命令 `HUB?`）
**改动文件**：
- 新增 `hal/drivers/w2_hub.h` / `hal/drivers/w2_hub.c`：
  - `w2_hub_init()`：GPIO22 传感器 LDO 已开 → pinmux 25-28 mode5（对齐官方：MISO 下拉、CS/SCK/MOSI 无上下拉）→ `hal_spi_master_init(HAL_SPI_MASTER_3, {6291456 或先 1e6, PHASE1, POLARITY0})`
  - `w2_hub_reg_write(addr, val)` / `w2_hub_reg_read(addr, &val)`：帧 §2.2（0x02 命令）
  - `w2_hub_blk_write(addr, buf, len)` / `w2_hub_blk_read(addr, buf, len)`：0x05 / 0x0A
  - `w2_hub_probe()`：仿官方 ramtest 的最小版——块写 256B 0x55→0x40000400，块读回比对；再 0xAA 一轮；返回错误字
- `port/linkit/w2_usb_cmd.c`：加命令 `HUB?`，输出：spi_init 结果、probe 结果（首错地址+期望/实际）、hub 寄存器 0x180010C0 的原值。**行缓冲按 ≥256 字节留**（前车之鉴：224 溢出）。
- `main.c`：开机（`w2_sensor_power(1)` 之后）调 `w2_hub_init()` + 标记 dbg 状态。
- `Makefile`：APP_SRC 增加 `hal/drivers/w2_hub.c`（L63 区域）。

**验收标准（真机 CDC）**：
1. `HUB?` 返回 probe PASS（0x55/0xAA 回读一致）⇒ SPI3 物理通道 + hub 存活双确认；
2. 失败形态记录：MISO 全 0x00 / 全 0xFF / 首错地址——写进 `docs/真机测试记录.md`；
3. boot 期不喂狗不死机、不软复位。

**风险与回退**：
- hub 不在可访问状态（掉电/未进等待模式）→ 先确认 GPIO22 已拉高后 hub 与传感器同轨上电；降频 1 MHz、试 mode0（CPHA0）各跑一轮做矩阵；检查 pin24/29 是否是 INT/BOOT 线（用电平观测）。
- SPI 信号完整性 → 降频；CS 改 GPIO 手动控制试验。

### T2 —— hub 固件下载（CDC 命令 `HUBDL`）
**改动文件**：
- `oem/cmh1000/` 两块提取镜像 → 用 `tools/ob2c.py` 风格转成 C 数组（或 Makefile objcopy 挂到固定 flash 区），**务必用本机固件提取版**（§1.1），dram 载荷 0xA288、iram 载荷 0x5100D。
- `hal/drivers/w2_hub.c`：
  - `w2_hub_download()`：按 §2.3 顺序——15 条寄存器写 → 块写 dram(0x40000400, 0xA288) → 块写 iram(0x40080000, 0x5100D)，**每 256B 块回读校验** → 写 `0x18001000 = 0x0005100D` → 重试 3 次（对齐官方 0x0801F794）。
  - 块缓冲用静态/非缓存内存（见 §6 约束）；每块之间喂狗。
- `port/linkit/w2_usb_cmd.c`：`HUBDL` 触发下载并流式打印进度（每 64 块一行），`HUB?` 增加读 `0x18001000` 与邮箱 `0x180010C0` 状态。

**验收标准（真机 CDC）**：
1. `HUBDL` 全块校验通过，返回 PASS；
2. 下载后 `HUB?` 读 `0x180010C0` 出现非零（邮箱有包）或若干秒内收到 `0x31` 头事件包（打印前 32 字节原始 hex）；
3. 冷启动 3 次成功率 3/3。

**风险与回退**：
- 下载总耗时 ≈ (161+1274) 块 × 每块(写+回读) —— 预计百 ms~秒级，USB 诊断期间必须周期喂狗；
- 启动寄存器语义未 100% 确认 → 若写 `0x18001000=0x5100D` 后邮箱无动静，改为逐条试写 0x18001000 的其它候选（0x0005100D/0x00000001/iram 入口 0x40080073），并把观察写回本文档；
- 镜像版本错配 → 只用 `本机官方固件提取` 两文件。

### T3 —— hub 数据链路接入计步/传感器上报
**改动文件**：
- `hal/drivers/w2_hub.c`：邮箱轮询解析器（扫 `0xFF`+`0x31` 头、取 `pkt[+9]+14` 长度、CRC-32 校验（表法或位法，参数在线对齐））、命令发送（0x0B 帧，cmd 0x1091 配置传感器）。
- `main.c`：主循环 1Hz 调 `w2_hub_poll()`；步数优先取 hub（对照 `st.steps` 的 BMI160 硬件计步链路），事件进 `st` 状态。
- `port/linkit/w2_usb_cmd.c`：`SENS?` 增加 hub 传感器列表/最新值；`REPORT` 增加 hub 在线标志与包计数。

**验收标准（真机 CDC）**：
1. `SENS?` 列出 hub 上报的传感器（对照官方 19+ 个注册项，0x0801EA90 注册序列）；
2. 佩戴晃动 → steps 增长（hub 来源），与 BMI160 链路并行对照；
3. 长跑 30 分钟无死机、无 USB 断流。

**风险与回退**：
- 包协议字段猜测错 → 先只做"原始包 hex 打印"，离线对照官方字符串（`NANOHUB: sens state idx(%d), en(%d), type(%d), rate(%d), latency(%d)` 等）再定字段；
- 邮箱粘包/丢包 → 加序号字段跟踪 + `HUB?` 统计错误计数。

---

## 5. 未确认项 + 下一步验证法

### 5.0 ★ 2026-11-25 代码侧实现状态与命令格式核对

**实现状态【证·源码直读】**：T1 + T2 + T3 **均已完整实现且非 stub**。

> **★ 2026-12-14 T3 补全**：用 capstone 反汇编官方 0x0801ED4C（CRC）、0x0801EDD8（命令构造）、0x0802236C（邮箱下发）、0x0802258C（收事件）、0x08020DE0/E60（0x1090/0x1091）后，T3 已落地：
> - **包格式实证**：pkt[0]=0x31 / [1..4]=seq 小端 / [5..8]=cmd 小端 / [9]=data_len / [10..]=data / [10+len..14]=CRC 小端；整包长=data_len+14。
> - **★ CRC 关键纠正**：官方是「**小端 word 变体**」——`ldr` 小端读 4 字节后 `crc^=word`（不是标准 CRC-32/MPEG-2 的大端注入）；poly=0x04C11DB7、init=0xFFFFFFFF、xorout=0、非反射 nibble 表 @0x081902CC（已提取前 8 项与生成表逐项核对一致）。`"123456789"` 自检值 = **0xAFF19057**（非标准 0x0376E6E7），构造与校验同函数故自洽。
> - **实现**：`w2_hub_crc32()` / `w2_hub_mailbox_send()` / `w2_hub_t3_start()`（下发 0x1090 查询）/ `w2_hub_event_recv()`（轮询邮箱→块读 0x40000200/282B→0xFF+0x31 同步→CRC 校验）/ `w2_hub_poll()`，统计快照 `w2_hub_t3_stat()`。
> - **接入**：Makefile `W2_HUB_T3_ENABLE=1`（默认开）→ 主循环 1Hz 调 `w2_hub_poll()`；CDC 新增 `HUBT3` 命令（下发查询+收包打印统计/原始包/CRC 自检）。字段语义未确认部分只做原始字节快照与计数，**不臆造**步数/心率。
> - 编译通过：5 个 T3 函数符号落位 0x0801d748~0x0801da70，`w2_hub.c` 0 warning，产物 md5 `cf745edfbe25f0e1af1d864775b5ca5a`（含收包边界修正）。**未刷机**（等用户决定）。

**【以下为 2026-11-25 历史状态记录】**：T1 + T2 已完整实现且非 stub，T3 **当时**完全未实现（全项目 Grep 无 `w2_hub_poll` 符号）。
- T1：`w2_hub_init()`（`w2_hub.c:93`）→ `w2_hub_reg_read/write`（`:114/:156`）→ `w2_hub_blk_write/read`（`:205/:257`）→ `w2_hub_probe()`（`:332`，0x55/0xAA 两轮 256B 写读比对 + 逐阶段喂狗）。
- T2：`w2_hub_download()`（`:407`，15 条寄存器表 `:385` + `w2_hub_dl_block/once`，重试 3 次）；镜像经 `w2_hub_fw.h` 编译进 rodata。
- 修复链：`b9ae976`（T1+T2）→ `08944e8`（诊断增强，`st=1 wrc=-1` 定位 cache 问题）→ `1438d95`（DMA 缓冲移入 `.noncached`，nm 实证落位 0x00033ca0/0x00033aa0）。
- **1438d95 之后无任何真机回归记录**——用户"等电池恢复后跑 HUB?/HUBDL"与此一致【证】。

**精确命令格式【证·`port/linkit/w2_usb_cmd.c:285-292`】**：
- `HUB?` 与 `HUBDL` 均**不接受任何参数**、无 hex 输入方式；大小写不敏感（逐字符 `|0x20`），要求 `len>=3`、前 3 字符为 `hub`，第 4 字符区分 `?` / `d`。
- ⚠ **坑点**：`HUBDL` 分支只检查第 4 字符 `d`，**不校验第 5 字符**——`HUBD`/`HUBDxyz` 也会触发完整下载。真机务必精确输入 `HUBDL`。
- 发送：`ser.write(b"HUB?\r\n")` / `ser.write(b"HUBDL\r\n")`，**必须关 DTR/RTS**（`:653-660` 有 DTR 上升沿软复位检测）。
- `HUBDL` 同步阻塞 1–2s，内部逐块喂狗（`:463/482/491/510`），响应一次性发出。
- 输出：`HUB?` → `HUB spi=<rc> probe=PASS|FAIL@... st=.. wrc=.. rrc=..` + `BLKW16`/`BLKR16` + `MBOX`/`BOOT`；
  `HUBDL` → `HUBDL rc=0 att=<n> dram=<块数> iram=<块数> PASS` 或 `rc=<负> ph=<1..4> blk=<n> exp/act`。

**文档与代码不一致（已由代码侧修正，本表同步）【证】**：
| # | 原文 | 代码实证 |
|---|---|---|
| 1 | §0 CPHA=1 / mode 1 | `w2_hub.c:22-28,45` PHASE0（原文把 bit_order 误读为 phase） |
| 2 | §2.2 写寄存器 13B 事务 | `w2_hub.c:10-12,152-171` 为 10B（tx[9]=0） |
| 3 | §2.3 `reg 0x1800AE3C=0x00041040` | `w2_hub.c:382,390` 为 `0x00410400` |
| 4 | §4 T1 ramtest 覆盖 0x37C00/0x54000 | 我方 probe 仅 256B 最小版（`w2_hub.c:332-376`） |

**块写重排离线测试向量【证·离线仿真，真机待对拍】**：新增 `tools/w2_hub_blkvec.py`，
纯 Python 复刻 `w2_hub.c:205-246` 帧构造，`--selftest` 4 项通过。真机 `HUB?` 的 `BLKW16`
快照取自 probe 最后一轮（pattern 0xAA，`w2_hub.c:334/342`，`s_dbg_tx16` 在 `:239` 采样），
期望值逐字节如下——**真机若不一致，说明块写重排或 SPI 发送路径有误，无需刷镜像即可定位传输层**：

```
addr=0x40000400 len=256 send_len=262
BLKW16 (全 AA 轮): 05 40 00 04 00 AA AA AA AA AA AA AA AA AA AA AA
BLKW16 (全 55 轮): 05 40 00 04 00 55 55 55 55 55 55 55 55 55 55 55
递增 00..FF 轮:    05 40 00 04 00 07 06 05 04 03 02 01 00 0F 0E 0D
```

用法：`python tools/w2_hub_blkvec.py`（打印全部向量）/ `--selftest`（校验）。

| # | 未确认 | 验证法 |
|---|--------|--------|
| 1 | hub 复位/BOOT 触发（是否有专用 GPIO） | T1 若 probe 失败：观察 GPIO22 上电沿后 hub 何时可访问；试 pin24/29 电平；对照官方 GPIO 表（`docs/官方引脚表.md`）pin24=输入下拉嫌疑 INT、pin29=输入下拉嫌疑 BOOT |
| 2 | 寄存器 0x18001000 的"启动"语义 | T2 直接实验（§4 T2 风险栏） |
| 3 | 邮箱包字段/seq/CRC-32 init-xorout | T3 打原始包 hex，用官方 CRC 函数语义（0x0801ED4C）离线拟合；nibble 表已提取（0x081902CC） |
| 4 | op+24（0x0802325）写寄存器帧的精确字节序 | T1 抓 HUB? 读 0x180010C0 时 MOSI 线（逻辑分析仪，可选）或先用块读 0x0A 验证大端地址假设 |
| 5 | 官方 6.29 MHz 在自制硬件上的信号质量 | T1 频率矩阵（1M/2M/6.29M） |
| 6 | CWM 字符串/hw type 5254 与镜像的对应 | 镜像加密无字符串，接受"未确认"（不影响实施） |

---

## 6. 共享知识（工程师必读硬约束——原样照做，不要猜）

1. **CDC TX 缓冲必须非缓存**（`ATTR_RWDATA_IN_NONCACHED_RAM`）；同一 TX 端点一次 poll 只起一次 DMA（`s_tx` 累加缓冲模式，见 `port/linkit/w2_usb_cmd.c`）。
2. **主循环必须喂狗**（`hal_wdt_feed(HAL_WDT_FEED_MAGIC)`）；boot 期长活（如 T2 下载、T1 probe）也要周期喂。
3. **连 CDC 串口必须关 DTR/RTS**，否则触发固件软复位。
4. **boot 期 printf 会被 USB 枚举冲掉**，真机观测一律走 CDC 命令（`REPORT` / `SENS?` / `HUB?` / `HUBDL`）。
5. **新诊断命令加进 w2_usb_cmd.c 时行缓冲要够大**（前车之鉴：224 字节溢出砸栈）——本方案要求 ≥256。
6. **`w2_hal_millis()` 是 free-running 计数**，软复位不清零——超时/重试计时用它，不要用累计 delta 假设。
7. 新增源文件要手动加进 `Makefile` 的 APP_SRC（不会自动 glob）。
8. SPI DMA 缓冲 **4 字节对齐**（SDK 硬约束，见 §3）。

---

## 附：任务依赖

```
T1 (SPI3 通道 + HUB?) ──► T2 (镜像下载) ──► T3 (数据链路)
```
T1 是全部前提；T2 仅依赖 T1；T3 仅依赖 T2。三个任务串行，无并行冲突。
