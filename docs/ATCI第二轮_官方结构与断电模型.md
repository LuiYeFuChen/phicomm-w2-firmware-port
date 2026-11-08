# ATCI 第二轮：官方运行时结构、点屏函数反汇编、断电模型

> 2026-11-04 17:33 冷启动后实测。承接 `官方ATCI通道实测.md`。
> 用户配合冷启动一次，ATCI 恢复；COM6 CLI 仍被 `log2usb` 挂住（不影响 flash）。

---

## 一、结论摘要

1. **自研固件的点屏命令序列与官方逐字节一致，可以彻底排除"命令写错了"这个方向。**
   8 条初始化命令、5 处延时、3 条送显前置命令、TE/BTA 命令 `0x2C3909`
   全部从原厂 4 MB 镜像的字面量池精确解出并逐条比对通过。

2. **官方"显示子系统全下电"不是异常，而是 SDK 的标准模型。**
   `bsp_lcd_init()` 末尾就调 `bsp_lcd_power_off()`，之后每次送显都是
   `power_on → 送一帧 → power_off`。我们此前读到的
   `CM_PDN_COND0=0x3FF`、DSI/LCD 寄存器全 0 正是这个状态，不是故障。

3. **找到一个此前完全没排查过的真实差异**：官方运行时
   `0xA0480010（MMSYS 数据通路选择）= 0`，而我们的固件经
   `hal_display_dsi_init() → display_dsi_init()` 会把它置 1。

4. **找到一条此前完全没读过的通道**：COM6 的 `smesg` 能吐出带时间戳的
   系统日志，`syslog <0|1>` 可开关；可用于抓开机/显示流程。
   但 `log2usb` 命令会挂死 CLI，需冷启动恢复，别再用。

---

## 二、补读的关键寄存器（冷启动后复现一致）

| 地址 | 名称 | 值 | 备注 |
|---|---|---|---|
| `0xA0480010` | MMSYS 数据通路 | **0x0000** | SDK 注释：`1=DSI`、`0=DBI` |
| `0xA20A0000` | `CM_PDN_COND0` | `0x03FF` | 显示组 10 路时钟全关 |
| `0xA20A0010/20` | `SETD0`/`CLRD0` | 0 / 0 | 写口，读回 0 正常 |
| `0xA04A0000..+0x200` | DSI 控制器 | 全 0 | 下电态 |
| `0xA0450000` / `0xF80` | LCD 控制器 / 命令窗口 | 全 0 | 下电态 |
| `0xA2090000` | `MIPITX_CON0` | `0x5044` | 与上轮一致，读数可信 |

**验证过不是断电假读**：写 `CM_PDN_CLRD0=0x3FF` 后 `COND0` 变 `0x0000`
（时钟确实打开），此时 `0xA0480010` 仍为 0、DSI 仍全 0；
随后写 `SETD0=0x3FF` 恢复 `0x03FF`。设备已还原。

### `0xA0480010` 的语义与冲突

```
hal_display_dsi_internal.c:60   *0xA0480010 |=  1;    // data path -> DSI
hal_display_lcd_internal.c:96   *0xA0480010 &= ~1;    // data path -> DBI
```

`hal_display_dsi_init()`（`hal_display_dsi.c:65`）会调 `display_dsi_init()`，
于是我们的固件最终把这个位**置成 1**；官方运行时却是 **0**。

要注意：官方读数是"下电之后"的稳态，`display_lcd_init()` 恰好会在末尾
把它清 0，而 `bsp_lcd_init()` 的顺序是
`display_lcd_init → display_dsi_init → Init → ... → power_off`。
所以 0 可能只是断电前最后一个写它的函数留下的值，**不能单凭这一点
断定官方走 DBI**。但它是两侧唯一确证不同的配置位，值得作为下一次
刷机的对照实验项（见 §六）。

---

## 三、官方 RAM 里的显示结构（AT+MEM=dump，小分块）

新增 `tools/atci_memscan.py`：每条命令都等 `OK/ERROR` 才发下一条，
避免上一轮 8192 字节大 dump 把 ATCI 队列撑死。扫了
`0x100A76EC..0x100B76EC` 共 64 KB、16384 个字，数据存
`docs/atci_官方RAM扫描_64K.json`。

**屏参结构体 `0x100ABA9C`（`lcm_config_para_t` 运行时副本）**：

```
0x100ABA9C : 0x100ABAB8   -> 函数表指针
0x100ABAA0 : 0x00000001   type       = 1 (DSI)
0x100ABAA4 : 0xA0450F80   main_command_address
0x100ABAA8 : 0xA0450F90   main_data_address
0x100ABAAC : 0x00000020   main_lcd_output = 0x20 (24bpp)
0x100ABAB0 : 0x00000018   width = 24
0x100ABAB4 : 0x00000001   te_enable = 1
```

与之前从 flash `0x083D17D0` 挖出的值**完全一致**；官方运行时用的就是这套参数，
我们自研固件用的也是这套 → 屏参无需再改。

**函数表 `0x100ABAB8`（11 个 Thumb 指针）**：

```
0x080C476D  Init                    0x080C4BB9  -> 0x080C4AEC
0x080C4735  (跳转壳)                0x080C4ACD  -> 0x080C4A24
0x080C484D  BlockWrite              0x080C471B/1D/21/1F  空函数 bx lr
0x080C49DD  IOCTRL                  0x080C4945  (见反汇编全文)
```

`0x100A7E4C/50/54` 还存着 `0xA2180000 / 0xA04A0000 / 0xA2090000`
三个显示基址，与 SDK 的 `lcd_dsi_register_ptr` / `mipi_tx_config_register_ptr` 对得上。

数据：`docs/atci_官方显示结构体.json`。

---

## 四、官方点屏函数反汇编（决定性比对）

工具：`tools/disasm_lcm_funcs.py`（capstone，Thumb+MCLASS，skipdata）。
全文：`docs/官方点屏函数_反汇编.txt`（653 条指令，覆盖 `0x080C4700..0x080C4D00`）。

### 4.1 `LCD_Init_NT35350 @ 0x080C476C` 的 8 条命令 + 5 处延时

字面量池 `0x080C482C`：

```
#1 0x00010500  Soft Reset      -> delay 20 ms
#2 0x02B31500
#3 0x10BB1500                  -> delay 20 ms
#4 0x063A1500  0x3A<-0x06
#5 0x00110500  Sleep Out       -> delay 20 ms
#6 0x002C3902                  -> delay 150 ms
#7 0x00290500  Display On      -> delay 20 ms
#8 0x10FF1500
```

函数开头还有 `movs r0,#0xa / movs r1,#0x78` → `hal_display_lcd_toggle_reset(10,120)`，
然后是 `movs r0,#0x14`→延时 20、`#0x96`→延时 150。

**与 `hal/drivers/w2_lcd_nt35350.c:274 nt35350_init_sequence()` 逐条一致**：
同样的 8 个常量、同样的 20/20/20/150/20 ms、同样的 `toggle_reset(10,120)`。
连"第 6 条 `0x002C3902` 是 size=1 的孤字、必须原样发"这个反直觉细节都对。

### 4.2 `BlockWrite @ 0x080C484C` 的送显前置三条

条件标志在 `0x103DAFBB`（RAM），为真时先发：

```
0x10FF1500
0x10BB1500
0x093A1500      <- 把 0x3A 从初始化的 0x06 改成 0x09 (24bpp)
```

随后 `0x00053902`，再依据 `0x080C493C = 0x100ABAA0`（正是屏参结构体首址）
读 `te_enable`，走 TE 分支发 `0x002C3909`。

**与 `nt35350_send_mem_write()` 里 `first` 那三条逐字节一致**；
`0x002C3909` 也与我们对上了。

### 4.3 我们完全没发的另一组命令

`0x080C4AEC` 函数（由函数表 `f03` 跳入）依次发 10 条：

```
0x10FF1500  0x17B31500  0x10BB1500  0x00F31500  0x063A1500
0x00BB1500  0x35B31500  0x20FF2300  0x000B2300  0x746D2300
```

`0x080C4BD8` 的 power-off 函数在标志为真时发 `0x00BB1500 / 0x35B31500`。
这属于**睡眠/唤醒或自刷新模式切换**路径（`bsp_lcd_display_on/off()` 调
`ExitSleepMode/EnterSleepMode`），不是开机初始化路径 —— 所以"缺这几条"
**不足以解释开机黑屏**，但值得记下：如果将来要做息屏/亮屏切换必须补。

---

## 五、断电模型（解释了此前所有"读回全 0"的困惑）

`mt25x3_hdk_lcd.c:501`：

```c
bsp_lcd_power_on()  = hal_display_lcd_turn_on_mtcmos()
                    + hal_display_dsi_restore_callback()
bsp_lcd_power_off() = hal_display_dsi_deinit()
                    + hal_display_lcd_turn_off_mtcmos()
```

`bsp_lcd_init()` 的收尾是：
`Init → init_te → register_callback → **power_off** → isInited=true → clear_screen`。
`bsp_lcd_update_screen()`/`display_on()`/`display_off()` 也一律
`power_on → 干活 → power_off`。

所以：
- 官方稳态显示组时钟全关、DSI/LCD 寄存器全 0，是 **MTCMOS 关断后的正常状态**；
- 屏幕保持画面靠 NT35350 面板侧自刷新（半透半反屏特性）；
- 我们此前把"FRAME_DONE 15/15 超时""读 ID 无应答"当成链路没通，
  现在看更可能是**在错误的时序窗口里查状态**。

对自研固件的直接含义：**初始化结束后应该照官方做一次 power_off，
之后每帧送显前 power_on、送完 power_off**。当前 `w2_lcd_init()` 结尾只有
`init_te + set_backlight`，`w2_lcd_clear()/flush()` 也没有 power_on/off 包裹。

---

## 六、下一步（按优先级，改动都很小）

| # | 动作 | 依据 |
|---|---|---|
| 1 | `w2_lcd_init()` 收尾补 `hal_display_dsi_deinit() + hal_display_lcd_turn_off_mtcmos()`；`w2_lcd_clear()/flush()` 前后补 `turn_on_mtcmos + dsi_restore_callback` / `deinit + turn_off_mtcmos` | §五，官方标准模型，是我们与官方**结构上**最大的差异 |
| 2 | 送显后不再死等 `FRAME_DONE`，改为按官方 `power_off` 收尾；`FRAME_DONE` 只在 power_on 窗口内查 | §五 |
| 3 | 对照实验：把 `0xA0480010` 在 `hal_display_dsi_init()` 之后清回 0，与官方稳态对齐（可用宏开关，一版一个值） | §二，唯一确证不同的配置位 |
| 4 | 再冷启动时用 COM6 `smesg` + `syslog 1` 抓开机显示日志；**不要发 `log2usb`** | §四通道，能直接看到 display 模块日志 |
| 5 | 二进制 patch 点屏代码进官方固件 | 仍不建议，代价高于收益 |

### 设备当前状态

- 跑原厂固件，屏幕正常；所有寄存器写操作已恢复原状（`CM_PDN_COND0=0x3FF`）。
- **COM5 ATCI 正常**；**COM6 CLI 被 `log2usb` 挂死**，需冷启动恢复
  （不是刷写问题，不影响 flash）。
- COM5 的 `AT+SYSLOG="hal",0,0` 等改动已按原值恢复，NVDM 未留残留。

### 本轮新增文件

```
docs/atci_官方RAM扫描_64K.json        64 KB RAM 全量字
docs/atci_官方显示结构体.json         屏参/函数表/背光区
docs/官方点屏函数_反汇编.txt          653 条指令
docs/oem_官方开机日志_smesg.txt       smesg 抓取（CLI 挂住前为空，见注）
tools/atci_memscan.py                 稳健小分块内存扫描
tools/disasm_lcm_funcs.py             官方点屏函数反汇编
```

> 注：`smesg` 第一次实测成功返回了带时间戳的传感器日志
> （`[2026/11/4 17:34:00]<0> [oem_sensors] ...`、`post DFU: 0` 等），
> 证明该通道有效；但随后误发 `log2usb` 挂死 CLI，第二次抓取为空。
> 下次冷启动后用 `syslog 1` 再 `smesg` 即可拿到完整开机日志。
