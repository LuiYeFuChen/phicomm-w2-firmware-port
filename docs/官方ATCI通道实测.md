# 原厂固件 ATCI 通道实测（2026-11-04）

## 结论先行

**"官方固件下能读取流程信息" —— 能，而且比预想的强得多。**

刷回原厂后（4 MB 全片 `Done 100% (4128768/4128768)`），设备枚举出两个
`0E8D:0023` 口：

| 口 | 身份 | 波特率 | 说明 |
|---|---|---|---|
| **COM5** | **ATCI 命令口** | 115200 | `AT`→`OK`、`AT+EREG=?`→`+EREG=(0,1)`；主通道 |
| COM6 | 原厂 OEM CLI | 115200 | `help` 列出 `log2usb/gmesg/smesg/syslog/spsm/chginfo/emmc/ufd/shr/sht/ga_flag`；本轮后期卡住 |

因此**不需要**先把自研点屏程序 patch 进官方固件。ATCI 直接给出"官方正常
点亮时"的寄存器/GPIO/电源/时钟基准，比二进制 patch 更快、可逆、零刷写风险。

---

## 一、实测可用命令

| 命令 | 实测响应 | 用途 |
|---|---|---|
| `AT+EREG=0,<hex>` | `+EREG:0xa2090000,0x5044 OK` | 读寄存器 |
| `AT+EREG=1,<hex>,<val>` | `OK` | 写寄存器（可改运行时硬件状态） |
| `AT+MEM?` | 区域表（见 §四） | 查可 dump 的内存区 |
| `AT+MEM=dump,<addr>,<len>` | `0x100a76ec: 00000000 082360e2 ...` | 读 32 位内存字 |
| `AT+EGPIO=GPIO_GET` | 49 行完整 GPIO 配置 | 引脚模式/方向/上下拉/电平 |
| `AT+EPMUREG=0,<addr>` | `+EPMUREG:0x0,0x11 OK` | 读 PMIC |
| `AT+CLOCK?` / `AT+CPUFGET?` | `clock_dump_info` / `+CPUFGET:208000` | 时钟、主频 208 MHz |
| **`AT+ELCM=<0..3,10..12>`** | `+ELCM:0 OK` | **推纯色，官方送显链路可用** |
| `AT+LCMTEST=1` | 已注册 | LCM 测试 |
| `AT+SYSLOG="mod",<sw>,<lvl>` | `OK` | 开关模块日志（注意：**双引号**，且 `save=1` 会写 NVDM） |
| `AT+SYSLOG?` | 全部模块当前开关 | 已存 `docs/atci_官方syslog配置.txt` |

`AT+ELCM` 的执行分支在 SDK 里受 `MTK_BUILD_SMT_LOAD` 保护
（`at_command_lcm.c:81`），实测返回 `+ELCM:0` / `+ELCM:11` 而非 `ERROR`，
**证明原厂固件编译时开了这个宏**，官方送显链路可被调用。

### 重要限制：`AT+EREG` 只读低 16 位

`at_command_reg.c:70` 定义 `uint16_t read_value`，第 89 行却做 32 位读
`read_value = *((volatile unsigned int *)input_addr);`，再 `sprintf` 打印。
**所有 `+EREG` 返回值都是寄存器的低半字**，高 16 位被截断。要拿全 32 位
只能用 `AT+MEM=dump`（但见 §四的地址白名单限制）。

### 语法坑

- `AT+SYSLOG=hal,0,0` → `command syntax error`；必须 `AT+SYSLOG="hal",0,0`。
  该命令 `syslog_at_set_filter(..., save=1)` **会写 NVDM**，本轮已按原值恢复
  （`hal,1,1` 与 `atci_reg,0,1`）。
- `AT+MEM=dump` 单次最大 8448(0x2100) 字节；发越界/非法地址会让 ATCI
  内部队列卡在 "need wait the response of previous AT cmd"，**需冷启动恢复**。
  本轮末尾即触发此状态，见 §六。

---

## 二、官方正常点亮时的寄存器快照

完整数据：`docs/atci_官方点亮状态快照.json`、`docs/atci_官方电源与MIPITX.json`、
`docs/atci_官方GPIO配置.txt`、`docs/atci_官方syslog配置.txt`。

### 关键值

| 地址 | 名称 | 原厂值 | 解读 |
|---|---|---|---|
| `0xA20A0000` | `CM_PDN_COND0` | **`0x03FF`** | bit0..9 全 1 = `HAL_CLOCK_CG_LCD`(bit0) … `HAL_CLOCK_CG_LCD_APB`(bit9) 整组显示时钟**全部关断** |
| `0xA04A0000..+0x200` | DSI 控制器 | **全 0** | 128 个寄存器无一非零 |
| `0xA0450000..+0x10` / `0xF80/F90` | LCD 控制器与命令窗口 | **全 0** | — |
| `0xA2010300/04/08` | `PDN_COND0/1/2` | `0x1D01 / 0x51C3 / 0xCC99` | 常规外设时钟门控 |
| `0xA2090000` 块 | `MIPI_TX_CFG`（**MT2523**，不是 RGU） | 10 个非零，见下 | DSI 模拟 PHY 已配置 |
| `0xA0480010` | 显示数据通路 | 未取到（ATCI 卡住前） | SDK：`1=DSI`、`0=DBI` |

MIPITX 非零寄存器：
```
0xA2090000 = 0x5044    0xA2090004 = 0x600E    0xA2090008 = 0x0F00
0xA209000C = 0x4008    0xA2090010 = 0x0001    0xA2090044 = 0x2200
0xA2090050 = 0x1666    0xA2090054 = 0x8000    0xA2090060 = 0x0100
0xA2090064 = 0x0666
```

PMIC：`0x00=0x11`、`0x0C=0x11`、`0x10=0x01`、`0x14=0x03`、
`0x30=0xFF`、`0x34=0x51`，其余所测为 0。

### 修正一个旧结论

旧记录把 `0xA2090000` 当成 MT7686 的 `RGU_BASE`。**MT2523 里它是
`MIPI_TX_CFG_BASE`**（`mt2523.h:229`；`hal_display_dsi_internal.c:52` 的
`mipi_tx_config_register_ptr` 正指向它）。`atci_probe.py` 的地址表已按此修正，
并补上了此前整块漏掉的 `DSI_BASE=0xA04A0000`、`CM_PDN_COND0`、
`0xA0480010` 数据通路选择位。

---

## 三、最重要的现象：显示时钟全关 + 控制器全 0

**屏幕亮着，但 LCD/DSI 整块寄存器读回全 0，且送显前后完全不变。**

验证过程（都是可逆的运行时操作）：

1. 静息连续采样 `CM_PDN_COND0` 5 次 → 恒 `0x03FF`。
2. 发 `AT+ELCM=0`（推红屏）后 60 ms 粒度连采 20 次 → **始终 `0x03FF`**，
   DSI/LCD 寄存器也仍是 0。
3. 写 `CM_PDN_CLRD0(0xA20A0020)=0x3FF` 打开整组显示时钟 → `COND0` 变
   `0x0000`（确证写入生效），但 **DSI 寄存器仍全部为 0**。
4. 写 `CM_PDN_SETD0(0xA20A0010)=0x3FF` → `COND0` 恢复 `0x03FF`，设备回到原状。

所以"读回全 0"不只是时钟门控造成的读不到——打开时钟后依然是 0，说明官方
在送完帧后把显示控制器的配置也复位/清空了，靠面板侧保持画面。这与
**1.34 寸 JDI 半透半反（transflective）屏的静态自刷新特性**一致：主机只需在
内容变化时短暂唤醒 DSI 送一帧，之后关时钟、控制器下电，屏靠自身保持显示。

> 这条对黑屏问题很关键：我们自研固件一直按 SDK 的"持续送显 + 等
> `FRAME_DONE`"思路排查（15/15 超时、面板读 ID 无应答），而官方的运行模型
> 可能是"送一帧就整体下电"。两者的时序假设并不相同。

---

## 四、`AT+MEM` 能力与地址白名单

`AT+MEM?` 返回：

```
ram_text        : 00000000 -- 00001a4c
noncached_data  : 00001a54 -- 000a76ec
cached_data     : 100a76ec -- 103ef780
tcm             : 04008000 -- 04028000
scs             : e000e000 -- e000f000
```

实测 `0x100A76EC`（能看到整片 `0x0801xxxx` 函数指针表）、`0x04008000`
（Thumb 代码）、`0xE000E000`（SCS）均可读。
`0xA04A0000` / `0xA0450F80` / `0x083D17D0` / `0x08010000` 均返回
`Invalid <start_address>` —— **外设与 flash 不在白名单**，寄存器只能靠
`AT+EREG` 逐地址读。

> 旧记录里"BROM 下读 `0x100015A0`、`.bss 0x10003900` 全 0 → RAM 日志通道排除"
> 需要修正：按官方区域表，`cached_data` 从 `0x100A76EC` 才开始，
> `0x100015A0` 根本不在有效 RAM 区内，读回 0 是地址不对，不能据此否定 RAM。

---

## 五、GPIO 官方配置（背光相关）

```
PIN  [mode] [dir] [pull] [output] [input]
20      4     0    000      1        0
43      1     0    101      1        0
44      0     1    001      1        0     ← 输出高
45      0     1    000      0        0
46      0     1    000      0        0
47      0     1    000      0        0
48      0     1    000      0        0
```

`GPIO_44` = 普通 GPIO / 输出 / 高电平；45–48 同为输出但低。
结合 NVMD `backlightType=0x01`（`BACKLIGHT_TYPE_DISPLAY_PWM`），官方走
`hal_display_pwm_init(26MHz) + duty 80`，`GPIO_44` 是它的使能脚。

---

## 六、当前设备状态与恢复方式

- 设备现在跑的是**原厂固件**，屏幕正常（此前刷回后已验证）。
- `AT+MEM=dump,0x100A96EC,8192` 等几条大 dump 未返回数据，随后 ATCI 进入
  "need wait the response of previous AT cmd" 状态，任何命令都被 drop。
  这是 ATCI 内部队列卡住，**不是刷写问题、不影响 flash**。
- 恢复方式：**冷启动一次**（关机 → 再插线），ATCI 即恢复。
- 恢复后建议先补读 `0xA0480010`（数据通路选择位），这是官方点屏配置里
  最后一块没拿到的关键拼图。

---

## 七、下一步（按优先级）

| 优先级 | 动作 | 理由 |
|---|---|---|
| 1 | 冷启动恢复 ATCI，补读 `0xA0480010`、`AT+MEM?` 允许范围内的显示相关全局变量 | 补齐官方基准 |
| 2 | 把 §二/§五 的官方值逐项写进自研固件的初始化，重点核对 `hal_display_dsi_init()` 与 `display_lcd_init()` 的**先后顺序**（前者置 `0xA0480010\|=1` 走 DSI，后者 `&=~1` 走 DBI，顺序反了会把通路切回 DBI） | SDK 里这两个函数对同一位做相反操作，是我们此前没排查过的冲突点 |
| 3 | 用 `AT+ELCM` 在官方下确认送显时序，再决定自研固件是否要改成"送一帧即下电"模型 | §三 的结论 |
| 4 | 二进制 patch 点屏代码进官方固件 | **仍不建议**：链接地址/RTOS/NVDM/空白区/每次重刷 4 MB，代价高于收益；ATCI 已能直接给出对比基准 |

工具：`tools/atci_probe.py`（探测/单命令/被动监听）、
`tools/atci_snapshot.py`（批量扫描存 JSON，本轮新建）。
