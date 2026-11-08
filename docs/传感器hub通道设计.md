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
| SPI 模式/时钟 | **CPOL=0 / CPHA=1（mode 1），时钟 6291456 Hz**；数据 4 字节对齐（DMA 约束） | 高 |
| 协议形态 | **MTK nanohub 类"寄存器+邮箱"协议**，非 Bosch BHI：SPI 帧 = `[命令字节][4字节大端地址][数据]`；hub 寄存器窗口 `0x1800xxxx`，RAM 窗口 dram `0x40000400` / iram `0x40080000` | 高（帧格式）/ 中（命令语义） |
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
