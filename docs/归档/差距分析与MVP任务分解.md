> ⚠️ **已归档（过时）**：早期快照，❌ 项多已修复，不可当现状。最新状态见 [docs/研究总览/00-全部已知材料总览.md](../研究总览/00-全部已知材料总览.md)。

# 差距分析与 MVP 任务分解 —— W2 固件（MT2523GA / LinkIt SDK / LVGL 8.3）

## 文档状态

| 项 | 值 |
|---|---|
| 生成日期 | 2026-11-08 |
| 适用镜像 | `text 521424 / data 2440 / bss 1126588`（2026-11-06 18:05 构建，`build/w2_firmware.bin` 523 KB） |
| 作者 | 架构师（高见远），供 team-lead 与固件工程师施工使用 |
| 分析方式 | 只读代码 + 增量 `make`（无变更）；**未修改任何源文件** |
| 结论粒度 | 每条都指到 `文件:行`；`third_party/linkit_sdk/` 里 grep 不到实据的一律标「待确认」 |

> ### ⚠️ 两条必须遵守的前提（先读这两条再读正文）
>
> **① 关于 `W2_LCD_OUTPUT_FMT`：`docs/显示问题结论.md` 里「唯一根因 = 传 `0x20` / RGB888」已过期。**
> 但**本文 2026-11-08 初版里「改回 0x20 会与 RGB565 不匹配、不要回退」的判断同样已被真机推翻**：
> 官方就是 RGB565 图层 + 24bpp 输出，565→888 由 LCD 硬件完成。
> **当前默认（`Makefile` 的 `W2_LCD_OFFICIAL_24BPP ?= 1`）已回到官方 24bpp**：
> 输出 `0x20` + 补发 `DCS 0x3A ← 0x09`，2026-11-09 真机颜色正常且整帧 1119ms→82ms。
> `=0` 才回退到旧的 16bpp `0x50` + `0x3A=0x05` + CPU 逐像素交换方案。
> 唯一真正的约束只有一条：**格式码必须落在 bit5..3**（SDK 解码 `(value & 0x38) >> 3`）。
> 详见正文 0.1 后的复核说明与 commit `4a1af3b`。
>
> **② `make sim`（PC 仿真）在本机不可用**：PATH 里只有 `arm-none-eabi-*`，没有主机 gcc/cc/clang，
> 实测报 `CreateProcess(NULL, gcc ...) failed / make (e=2)`，`build/w2_sim.exe` 不存在。
> 因此**所有验收标准必须能在真机上客观验证**，不要把仿真写进验收条件（除非先装好 MinGW-w64 并单独验证）。

---

## 0. 先纠正现状描述里的 6 处偏差（都有证据）

| # | 常见说法 | 实测 / 实据 | 影响 |
|---|---|---|---|
| 0.1 | 「`W2_LCD_OUTPUT_FMT` 必须传 `0x20`」 | **代码当时传的是 `0x50`**：`hal/drivers/w2_lcd_nt35350.c:60` → `#define W2_LCD_OUTPUT_FMT 0x50 /* LCM_16BIT_16_BPP_RGB565_1 */`，且送显前补发 `DCS 0x3A ← 0x05`（`:454`）。`docs/显示问题结论.md` 的「唯一根因=0x20/RGB888」**已过期**，别照文档回退。真正的约束只有一条：**格式码必须在 bit5..3**（`(v&0x38)>>3`）。 | 高：照文档回退会把已通的显示改坏 |

> ### ⚠️ 2026-11-09 复核：上表 0.1 里「改回 0x20 会与 LVGL 的 RGB565 缓冲不匹配」这句 **是错的**，已划掉。
>
> 官方 `apps/display_drawing_image/src/display_demo.c:100/110` 就是 **RGB565 图层输入 + 24bpp RGB888 输出**，
> 565→888 由 LCD 硬件引擎完成，CPU 不碰像素。当年「24bpp 整屏绿色 + 随机杂块」的真正原因是
> **没补发原厂 `0x093A1500`（`DCS 0x3A<-0x09`）**，面板仍停在初始化序列的 18bpp，字节自然错位。
> 补回 0x09 后真机颜色完全正常（蓝色刻度 / 白色数字 / 绿色电量），且整帧从 1119ms 降到 82ms。
> 现由 `Makefile` 的 `W2_LCD_OFFICIAL_24BPP ?= 1` 统一控制，`=0` 可一键回退到 16bpp 旧方案。
> 详见 commit `4a1af3b` 与 `docs/首次刷机验证操作手册.md`。
| 0.2 | 「`make sim` PC 仿真」 | **本机跑不通**。实测 `make sim` 报 `CreateProcess(NULL, gcc ...) failed / make (e=2)`——PATH 里只有 `arm-none-eabi-*`，**没有主机 gcc/cc/clang**（`which gcc cc clang tcc` 全空）。`build/w2_sim.exe` 不存在。 | 高：**仿真不能作为验收通道**，验收只能上真机（或先装 MinGW-w64） |
| 0.3 | 「`-DW2_NO_SLEEP_MANAGER -DW2_LCD_NO_IRQ` 说明有些东西被刻意关掉」 | 宏**是有作用的**，但作用点在 **SDK 侧**：`third_party/linkit_sdk/driver/chip/mt2523/src/hal_display_lcd.c:118`（`hal_nvic_set_priority`）、`:126`（`hal_nvic_enable_irq`）、`:131`（`hal_sleep_manager_set_sleep_handle`）。要强调的是：它们**只是让 LCD 不注册睡眠句柄**；`hal_sleep_manager_init()` 全工程从未调用（`main.c` 全文无此符号），所以本固件**根本没有睡眠/唤醒能力**，与这两个宏无关。 | 中：别误以为「已经处理了低功耗」 |
| 0.4 | 「按键短按切换表盘」 | **目前是 no-op**。默认表盘是指针表盘（`apps/watchface/w2_watchface.c:72` 加载 `W2_WATCHFACE_ANALOG`），而短按走的是 `main.c:480 w2_digital_face_next()`，其第一句 `if (scr == NULL) return;`（`watchface_digital.c:212-214`），digital 表盘从未 init → `scr==NULL` → 直接返回。真正能换表盘的 `w2_watchface_switch()`（`w2_watchface.c:40`）**零调用者**（全仓 grep 只有定义与头文件）。 | 高：MVP 的「短按切换表盘」等于没做 |
| 0.5 | 「显示已打通」 | 打通的是**诊断路径**：`w2_lcd_clear(0xFFFF)` 白底 + `w2_lcd_show_text("W2 HELLO")`（`w2_lcd_nt35350.c:1274`）。而现在 `main.c` 根本没有调 `show_text`，只推了一帧白（`main.c:669`）。**LVGL → 表盘这条完整链路从未在真机上验证过**（`docs/真机测试记录.md` 通篇是原厂固件）。 | 高：这是 MVP 的第一号未验证项 |
| 0.6 | 「电量读 PMU」 | SDK 的 `hal_pmu.h` **没有任何电量/百分比 API**（grep `battery_percentage` 全仓 0 命中）。正确路径见 §3。 | 中 |

---

## 1. 代码结构实测地图（只看结论，别重读）

| 层 | 文件 | 行数 | 状态 |
|---|---|---|---|
| 入口 | `port/linkit/w2_entry.c` | 22 | ✅ `main()` → `w2_app_main()` |
| 主流程 | `main.c` | 912 | 🟡 能跑，但夹带大量诊断代码（见 §2-A） |
| 显示 | `hal/drivers/w2_lcd_nt35350.c` | 1486 | 🟡 能亮，但 `flush` 里埋着 221ms 固定延时 |
| HAL 桥接 | `port/linkit/w2_port_linkit.c` | 997 | 🟡 GPIO/I2C/时间/RTC 已实现；PMU 电量、触摸是空桩 |
| 表盘 | `apps/watchface/*` | ~21k（含 18k 资源） | 🟡 3 套表盘都能编；切换未接线；指针表盘无电量 |
| 按键 | `apps/input/w2_button.c` | 113 | ✅ 边沿即认 + 长短按，逻辑正确 |
| 传感器 | `hal/drivers/w2_bmi160/yas533/mt2511` | 248 | ⬜ 无真机数据（MVP 不需要） |
| GNSS | `port/linkit/w2_gnss_port.c` | 51 | ❌ 端口号/引脚是错的（见下） |
| 音频 | `port/linkit/w2_audio_port.c` | 73 | ⬜ 骨架，`open()` 明确失败 |

**GNSS 端口额外一个坑**：`w2_gnss_port.c:20-21` 用 `HAL_UART_1` + `HAL_GPIO_7` 当电源脚。官方板级配置是 `driver/board/mt25x3_hdk/gnss/gnss_config.c:47` → `gnss_uart = HAL_UART_3`（引脚 2/3，`hal_pinmux_define.h:69/79`）；GPIO_7 在官方引脚表里是 `MC1_A_DA1`（I2S 数据）。**MVP 阶段建议直接把 `w2_port_init()` 里的 GNSS 初始化关掉**，否则每次开机都对着一条没引出的 UART 做 init。

---

## 2. MVP 差距逐条对照（这是给工程师的验收清单）

### A. 开机自动亮屏 → 显示表盘，时间每秒走字

| 能力 | 结论 | 证据 / 缺口 |
|---|---|---|
| LCD 初始化 + 背光 | ✅ **已有** | `w2_lcd_init()`（`w2_lcd_nt35350.c:591`）、`w2_display_set_brightness()` 走 PMU ISINK（`w2_port_linkit.c:863`） |
| 首帧可见 | ✅ 已有（白屏） | `main.c:669 w2_lcd_clear(0xFFFF)` |
| LVGL 初始化 + 整屏 flush | 🟡 **半成品，真机未验证** | `main.c:721-733`，`full_refresh=1`，缓冲在 `.noncached_zidata` |
| **flush 性能** | ❌ **每帧固定 221ms 延时** | `w2_lcd_nt35350.c:1139` 每帧调 `w2_diag_frame_timeline()`，其内部 `:213-216` 有 `hal_gpt_delay_ms(1)/(20)/(200)` = **221ms 阻塞**。这一条单独就把刷新率压到 ≈4fps，也是「主循环一轮比一次按键还长」的主因 |
| flush 同步（防花屏） | ❌ **不等 FRAME_DONE** | `:1141-1152` 的等待被 `#ifdef W2_LCD_POWER_CYCLE` 包住，而 Makefile **没定义**该宏 → flush 发完 `0x2C` 就返回，LVGL 单缓冲立刻重画 → 连续刷新时撕裂 |
| 时基 | ✅ 已有（GPT 32K） | `w2_port_linkit.c:909`，回绕 36h；`main.c:791` 推 `lv_tick_inc` |
| RTC 读时间 | ✅ **已有**（比通常以为的完整） | `w2_port_linkit.c:955-997` 已实现 `w2_rtc_get/set`，`main.c:880-893` 每秒读一次并首启写初值 |
| 「每秒走字」 | 🟡 **只有指针表盘满足** | `watchface_analog.c:102-117` 有秒针（`sec*60` 0.1 度）；`watchface_digital.c:179` 只输出 `H:MM`，`watchface_sport.c:74` 只输出 `HH:MM`，**都没有秒**。默认表盘恰好是指针表盘 → 能走秒，但一旦切到数字表盘就没有秒 |
| 开机到出画面耗时 | ⚠️ 未测 | 顺序是 白屏 → `w2_report_run()`（3~4 次 4K 擦写 + 256 次 PMU 读）→ GNSS/传感器 → LVGL → 表盘。中间那段白屏时长没测过 |

### B. 按键：短按切换表盘/唤醒，长按关机或进菜单

| 能力 | 结论 | 证据 / 缺口 |
|---|---|---|
| 读电源键 | ✅ 已有 | PMU `PSSTS2` bit4，`w2_port_linkit.c:211` |
| 去抖/长短按 | ✅ 已有 | `w2_button.c:69-113`（边沿即认，注释里已记录踩坑原因） |
| 短按 → 换表盘 | ❌ **断线**（§0.4） | 需改成 `w2_watchface_switch(next_id)` |
| 长按 → 关机 | ❌ 完全没有 | 现在是「背光 20/60/100 三档循环」（`main.c:483-486`）。`hal_sleep_manager_enter_power_off_mode()` 在 `hal_sleep_manager.h:161` 有，但未 init 睡眠管理器 |
| 短按 → 唤醒 | ❌ 没有「睡」这回事 | 无熄屏、无待机、无 `hal_sleep_manager_init()` |
| 长按被 PMU 硬件吞掉的风险 | ⚠️ **待真机确认** | 官方 `prvSetupHardware()` 里有 `hal_keypad_powerkey_init(DEVICE_KEY_NONE)`（`project/mt2523_hdk/apps/battery_management_get_status/src/sys_init.c` 内），我们没调用；PMU 对 PWRKEY 长按是否有硬件 POR 行为未知 |

### C. 表盘显示电量百分比

| 能力 | 结论 | 证据 / 缺口 |
|---|---|---|
| 电量数据源 | ❌ **硬编码 100** | `w2_port_linkit.c:834 uint8_t w2_pmu_get_battery(void) { return 100; }`，注释自己写着 TODO |
| 充电状态 | ❌ 硬编码 false | `w2_port_linkit.c:839` |
| 表盘显示 | 🟡 **只有数字表盘显示** | `watchface_digital.c:191` 的 footer 有 `%u%%`；指针表盘（默认）与运动表盘**都没有电量标签**（grep `battery` 只命中 digital） |

### D. 能设置时间（串口 AT / 调试命令）

| 能力 | 结论 | 证据 / 缺口 |
|---|---|---|
| 任何串口/命令通道 | ❌ **完全没有** | 全工程无 UART0 上的 `hal_uart_init`、无命令解析；`W2_USB_LOG` 未定义 → USB 栈虽编进固件（`Makefile:226` 的 `$(USB_SRC)`）但 `usb_init()` 从不调用，**设备不会枚举出任何 COM 口**（原厂是 `0E8D:0023`，我们什么都没有） |
| 可用的物理通道候选 | ⚠️ 3 选 1，需真机确认 | ① **UART0 = pin16/17**，官方引脚表已复用成 `U0RXD/U0TXD`（`w2_pinmap.h:45-46`，`HAL_GPIO_16_U0RXD=1`）→ 最省事，`hal_uart_init` 即可用，但**引脚是否可从外部接触未知**；② USB CDC-ACM（`usb_cdc_demo` 已编入），历史上 3 次未枚举成功；③ 编译期常量（保底，永远可用） |
| PIN16/17 是否被 GNSS 占用 | ✅ 不占用 | 官方 GNSS 走 UART3（pin2/3），UART0 空闲 |

### E. 连续跑 10 分钟不卡死、不花屏

| 风险点 | 结论 | 证据 |
|---|---|---|
| 看门狗 | ✅ 有喂狗 | `w2_dbg_init()` 设 15s WDT（`w2_dbg.c:80-84`），主循环首行 `w2_dbg_feed()`（`main.c:785`）。**只要有一帧超过 15s 就会复位** |
| 单缓冲撕裂 | ⚠️ 见 A 表 | 无 FRAME_DONE 等待 |
| 整屏像素修正耗时 | 🟡 每帧 102400 次乘加 + 圆裁剪 | `lcd_pixels_fix()`（`w2_lcd_nt35350.c:991-1020`）；估计 5~10ms，可接受，但 **cache 当前是关的**（见下） |
| CPU cache | ⚠️ **cache 处于关闭状态** | `startup_mt2523.s:70` 注释「cache disable, make region init safer」，而官方的 `cache_init()`（`sys_init.c`）**没有移植**到我们的固件 → XIP 取指全走 uncached，CPU 性能大幅缩水 |
| 每次开机写 flash | 🟡 3~4 次 4K 擦 + 256 次 PMU 寄存器读 | `main.c:194-252`（`rpt_flush` / `rpt_pmu_dump`）。有磨损与耗时，MVP 应加宏门控 |
| LVGL 堆 | ⚠️ 64KB，无泄漏检测 | `lv_conf.h:27` `LV_MEM_SIZE (64*1024)`；`LV_USE_LOG 0`（`lv_conf.h:32`）→ 堆耗尽时静默崩 |
| 帧缓冲一致性 | ✅ 已规避 | `main.c:73-74` 的 `g_buf` 在 `.noncached_zidata` |

---

## 3. 时间基准（答案）

**结论：RTC 已经可用，不需要新写驱动，只差「校验 + 映射修正 + 一个设置入口」。**

1. **API 层面**：`w2_rtc_get/set` 已实现（`port/linkit/w2_port_linkit.c:955-997`），底层是 `hal_rtc_get_time()/hal_rtc_set_time()`（`driver/chip/mt2523/src/hal_rtc.c:1069/1120`）。
2. **`hal_rtc_init()` 不会清时间**：`hal_rtc.c:1008-1033` 只做 `f32k_osc32_Init` / `rtc_check_alarm_power_on` / `rtc_enable_2sec_reboot` / `rtc_init_eint`，**没有任何写时间寄存器**的动作 → 断电后只要 RTC 电源域还在，时间就保留。这是「断电保持」的机制基础。
3. **字段是二进制、不是 BCD**：`hal_rtc.c:1077-1100` 直接 `value |= (time->rtc_hour << OFFSET)`，无 BCD 转换；年份是 `BASE_YEAR=2000` 的偏移（`w2_port_linkit.c:941`）。
4. **开机恢复流程**（现在 `main.c:876-893` 每**秒**都做一次，建议改成开机做一次 + 每秒只读）：

   ```
   hal_rtc_init() → hal_rtc_get_time()
     ├─ 读到 year<=2000 且 00:00:00  → 视为"从未设置"，写 W2_BOOT_TIME_* 初值
     └─ 否则                        → 直接采用，绝不覆盖
   ```

5. **星期有一处 off-by-one（真 bug，顺手修）**：
   - `hal_rtc_set_time` 写 DOW 时 `rtc_week+1`（`hal_rtc.c:1089`），`hal_rtc_get_time` 读时 `DOW-1`（`hal_rtc.c:1125`）→ 0..6 自洽；
   - 但我们的 `w2_rtc_set(..., week=5)` 又被 `main.c:891` 用 `(wk % 7) + 1` 再 +1 → 2026-11-06（周五）会显示成 `WEEK_NAME[6]="SAT"`。**差一天**。要么统一成「0=周日」并在表盘层 +1，要么直接用 1..7。
6. **风险（必须真机确认）**：`hal_rtc_init()` 里 `rtc_init_eint()` 会注册 EINT；`rtc_dump_register()` 会走 `log_hal_info`（syslog 未初始化）。二者是否会在无调度器环境下卡住，静态看不出来。

---

## 4. 电量（答案）

**SDK 里有两条路，MVP 必须走第 1 条。**

| 路线 | API | 依赖 | 结论 |
|---|---|---|---|
| **① 直接读电池电压（推荐）** | `hal_charger_meter_init()` + `hal_charger_meter_get_battery_voltage_sense(int32_t *mV)`（`driver/chip/mt2523/inc/hal_charger.h:285/379`，实现 `driver/chip/mt2523/src/hal_charger.c:683/710`，内部就一句 `pmu_auxadc_get_channel_value(PMU_AUX_BATSNS, ...)`）；充电检测用 `hal_charger_get_charger_detect_status(bool*)`（`hal_charger.h:362`） | 无。这些 .c 已被 `Makefile:219` 的 `SDK_HAL_SRC = driver/chip/mt2523/src/*.c` 通配进去，**零构建改动** | ✅ **P0 采用**。自己做 mV→% 的分段表（3400mV≈0%，3700≈50%，4200≈100%，按实测标定） |
| ② 官方电量计 | `battery_management_init()` + `battery_management_get_battery_property(BATTERY_PROPERTY_CAPACITY)`（`middleware/MTK/battery_management/inc/battery_management.h:128/145`） | **需要 FreeRTOS 调度器**：`battery_management_core.c:881/925` 有 `xTimerCreate` / `xTaskCreate`；还需 `task_def.h` + `cust_battery_meter_table.h`（每个 app 一份，可从 `project/mt2523_hdk/apps/audio_mp3_play/inc/` 借）+ 链接 `libfgauge.a` | ❌ 与当前「裸 for(;;) + 无调度器」架构冲突，MVP 不划算；留给将来上 RTOS 再换 |

现有桩的位置：`port/linkit/w2_port_linkit.c:828-842`（`w2_pmu_init()` 空、`w2_pmu_get_battery()` 返回 100、`w2_pmu_is_charging()` 返回 false）。调用点：`main.c:894`（每秒调一次 → 建议改成 10s 一次 + 变化 ≥1% 才刷新 UI）。

---

## 5. 刷进去能跑的最短路径（答案）

**好消息：刷写与启动链已经通了，剩下的都是「应用层把已经能跑的东西接上」。**

### 5.1 已经具备（不要再动）

| 启动项 | 状态 | 证据 |
|---|---|---|
| bootloader → app 跳转 | ✅ | bootloader 常量 `0x08010000`（`docs/官方开机流程逆向.md:42`），我们的 bin 首指令也是 `Reset_Handler`（`docs/刷机前验证清单.md:14`） |
| 向量表 / VTOR / remap | ✅ | `startup_mt2523.s` + `system_mt2523.c`，`flash.ld:75` |
| 时钟 | ✅ | `main.c:567 hal_clock_init()` + `SystemCoreClockUpdate()`；`main.c:610 hal_dvfs_init()` + `:611` 208MHz |
| PMU | ✅ | `main.c:605 pmu_init()` |
| flash / NVIC / 全局中断 | ✅ | `main.c:612 hal_flash_init()`、`:613 hal_nvic_init()`、`:624 cpsie i` |
| DCXO 26M | ✅ | `main.c:619 hal_dcxo_init()`（DSI PLL 参考时钟） |
| RTC | ✅ | `main.c:618 hal_rtc_init()` + `w2_port_linkit.c:943` |
| 时间基准（GPT） | ✅ | `w2_hal_time_init()`（`main.c:652`） |
| 看门狗 | ✅ | `w2_dbg_init()` + 主循环喂狗 |
| 刷写通道 | ✅ | IoT Flash Tool + 官方 DA，`_dumps/flash_4m.bin` 可回滚 |
| 镜像体积 | ✅ | `text 521424 / data 2440 / bss 1126588`，bin 523KB → 落在 `0x08010000..0x08090000`，离 FOTA 暂存区 `0x08260000` 还有 2MB 余量 |

### 5.2 **未做**的启动项（逐条给结论，不要照抄官方全塞进来）

| 缺失项 | 是否需要（MVP） | 理由 |
|---|---|---|
| `cache_init()` / `mpu_init()` | ⚠️ **可选，但性能收益最大** | `startup_mt2523.s:70` 明确 disable cache，之后无人开启 → 当前 **cache 关闭**。开 cache 能显著加快 flush/绘制；但 VRAM(0x10000000) 上的帧缓冲与 LCD DMA 有 coherency 问题（这正是 `main.c:64-72` 把 `g_buf` 放进 `.noncached_zidata` 的原因），须先做一帧验证再全量开。→ 归入 **P2，独立任务 T08** |
| `vTaskStartScheduler()` | ❌ **不要** | 一旦起调度器，`main()` 里的裸 `for(;;)` 就不成立了，整机要重构成任务模型。MVP 明确不做（这也是电池路线 ② 被排除的原因） |
| `hal_sleep_manager_init()` | 🟡 需要（为熄屏/唤醒） | 只要「短按唤醒」就要有「睡」。但先做「背光关 + 面板待机」的伪睡眠更稳；真 `enter_sleep_mode` 留到 T06 第二步 |
| `nvdm_init()` | ❌ 不需要 | 我们不用 NVM 存配置；时间在 RTC、参数在 flash 常量 |
| `hal_keypad_powerkey_init()` | 🟡 建议试 | 让 PMU PWRKEY 走 SDK 的事件通路，避免和软件轮询打架（待真机验证哪个更稳） |
| `bsp_ept_gpio_setting_init()` | ✅ 已用 `w2_pinmap.h` 等价替代 | `w2_gpio_init()` 逐脚套用 49 个脚（`w2_port_linkit.c:141`） |
| USB CDC 栈初始化 | 🟡 仅当要做 USB 命令通道 | 栈已编入（`Makefile:226`）但 `usb_init()` 从未调用；历史上 3 次未枚举成功 |

### 5.3 关键编译开关的现状与风险

| 开关 | Makefile 位置 | 真实作用 | 风险 / 建议 |
|---|---|---|---|
| `-DW2_LCD_NO_IRQ` | `Makefile:80` | 关掉 `hal_display_lcd.c:118/126` 的 `hal_nvic_set_priority/enable_irq` | **保留**。板上实测开 LCD IRQ 回不到调用者。副作用：拿不到 FRAME_DONE 中断 → 只能轮询（现在 flush 连轮询都没做，见 §2-A）。**必须补有界轮询**，否则花屏 |
| `-DW2_NO_SLEEP_MANAGER` | `Makefile:80` | 关掉 `hal_display_lcd.c:131` 的 `hal_sleep_manager_set_sleep_handle` | **保留**。副作用：以后真要做睡眠时，LCD 不会自动 lock sleep → 熄屏期间 DSI 可能被断电。届时需一并打开并做验证 |
| （未定义）`W2_LCD_POWER_CYCLE` | `Makefile:87-94` 仅注释 | 官方「每帧 power_on/power_off」模型 | **暂不打开**。它能在 flush 结尾等到 FRAME_DONE（`w2_lcd_nt35350.c:1141`），但也引入 `display_dsi_deinit()` 里两处**无超时死等**（`w2_lcd_nt35350.c:342-344` 调用点）。正确做法不是开它，而是在 `flush` 里**单独加一个有界 FRAME_DONE 等待** |
| `-DW2_DBG_STEP_MS=0` | `Makefile:107` | 关掉每阶段 1s 探针延时 | 保持 |
| `-DW2_CLOCK_INIT / -DW2_OFFICIAL_BOOT` | `Makefile:107` | 打开 §5.1 那一整层板级初始化 | **必须保留**。关掉任意一个，时钟/PMU/DCXO 就回到「未初始化」状态 |

### 5.4 最短可跑路径（一句话）

> 现在的 `build/w2_firmware.bin` 大概率**能在真机上跑到 LVGL 表盘**（显示链路已验、启动链已补全），但会**很卡**（每帧 221ms 固定延时）、**短按无反应**、**电量恒 100**。把这三处修掉就等于 MVP 骨架成立。

---

## 6. 必须先在真机确认的清单（按性价比排序）

> 这些静态推不出来，只能上机；建议一次性刷一版「体检固件」全部答完（把结果写进 `w2_report_run()` 的 word 46..55，BROM 读回即可）。

| # | 待确认事项 | 方法 | 判据 |
|---|---|---|---|
| Q1 | **当前镜像能否跑到 LVGL 表盘** | 刷 `build/w2_firmware.bin`，看屏 | 能看到原厂 a1_1 指针表盘 = 通过；白屏=卡在 flush；纯色=关卡色 |
| Q2 | **`g_lv_flush_ms` 实测值** | 把该值写进自检报告 word46 | 修前应 ≈250ms；修后目标 <40ms |
| Q3 | **RTC 掉电保持** | 读时间 → 断电 60s → 上电再读 | 秒数应连续（误差 <2s） |
| Q4 | **RTC 星期映射** | 设 2026-11-06（周五） | 表盘应显示 FRI，现在预计显示 SAT |
| Q5 | **PMU 长按是否硬件关机** | 按住电源键 5s 后松手 | 若直接黑屏/重启 → 软件长按事件会被吞，须改用「松开后判定」 |
| Q6 | **电量电压读数是否合理** | 打印 `hal_charger_meter_get_battery_voltage_sense()` | 3.4~4.2V 区间；插 USB 时上升 |
| Q7 | **UART0(pin16/17) 是否可接触** | 拆机找测试点 / 试通电 | 能收到 115200 回显 → 命令通道成立 |
| Q8 | **cache 当前开关状态** | 读 `SCB->CCR` bit16 / 或对比开 cache 前后 flush ms | 用于决定 T08 做不做 |
| Q9 | **面板不 power_cycle 时 10 分钟会不会掉帧** | 连续跑 10 分钟拍视频 | 无闪烁/无局部残影 |
| Q10 | **背光 ISINK 最低档是否是 0（全黑）** | `w2_display_set_brightness(0)` | 熄屏可用性前提 |
| Q11 | **`w2_report_run()` 的 flash 擦写在当前镜像里是否仍成功** | 读 `0x08380000` 首 4 字 | 应看到 `W2RP` 魔数；否则报告机制已失效，Q2 无处落地 |
| Q12 | **GNSS 是否真的在 UART3** | 官方固件下抓 pin2/3 | 若是，把 `W2_GNSS_UART` 改 `HAL_UART_3`；MVP 也可直接关 |

---

## 7. 任务分解（有序，可直接施工）

> 依赖关系：T01 → T02 → T03 → T04 → T05 → T06 → T07；T08 独立（P2，可选）。
> 每个任务都在「真机可验证」的前提下写验收标准；**仿真不可用**（见文档状态 ②），不要把它写进验收。

### T01 清掉压死刷新率的诊断代码，并给 flush 加同步【P0】

- **目标**：让一帧的耗时从 ~250ms 降到 <40ms；消除单缓冲撕裂。
- **涉及文件**：`hal/drivers/w2_lcd_nt35350.c`、`main.c`、`Makefile`
- **具体动作**：
  1. `w2_lcd_flush()` 里的 `w2_diag_frame_timeline()`（`w2_lcd_nt35350.c:1139`）改为 `#ifdef W2_LCD_DIAG_TL` 门控，默认关（这一段含 221ms 延时）。
  2. `lcd_wait_idle()` 的 20 万次上限保留，但在 `flush` **结尾**补一个有界 FRAME_DONE 轮询（≤50ms 超时），不依赖 `W2_LCD_POWER_CYCLE`。
  3. `roi.roi_background_color = 0xF800u`（`w2_lcd_nt35350.c:1103`，诊断用红底）改 `0x0000`。
  4. `w2_report_run()` / `rpt_pmu_dump()` / `w2_lcd_clear(0xFFFF)` 用 `#ifdef W2_BOOT_REPORT` 包起来（`main.c:194/669/673`）。
  5. `g_lv_flush_ms` 的最大值写入自检报告 word46（给 Q2 用）。
- **依赖**：无
- **验收（真机）**：① 冷启动到表盘 <3s；② 报告 word46（max flush ms）< 40；③ 表盘秒针连续走动，肉眼无撕裂；④ 连续 5 分钟不复位。
- **改动量**：**小**（4 处，全是加宏 + 加等待）

### T02 时间闭环：RTC 一次恢复 + 星期修正 + 统一时间 API【P0】

- **目标**：开机从 RTC 恢复，秒针准确；不覆盖已有时间。
- **涉及文件**：`port/linkit/w2_port_linkit.c`、`hal/w2_hal.h`、`main.c`、`apps/watchface/w2_watchface.c`
- **具体动作**：
  1. 新增 `bool w2_time_get(w2_datetime_t *)` / `bool w2_time_set(...)`（薄封装，内部走 RTC），供入口/命令/表盘共用。
  2. `main.c` 的 RTC 读取从「每秒一次 + 每秒判初值」改为「开机读一次 + 每秒只读 `hour/min/sec`」。
  3. 统一星期语义（建议 `0=周日,1=周一...6=周六`，与 `hal_rtc.h` 一致），修掉 `main.c:891` 的 `+1` 与 `w2_port_linkit.c:994` 的 `%7`。
  4. 首启初值改成 `#define W2_BOOT_TIME_*` 集中配置。
- **依赖**：T01
- **验收（真机）**：① 秒针每秒走一格、走 60 秒不错位；② 设成 2026-11-06 10:10:30 后，表盘日期行显示 `FRI 11/6`；③ 断电 60s 上电，时间连续（Q3）。
- **改动量**：**小**

### T03 真电量：电压采样 + 百分比标定【P0】

- **目标**：`w2_pmu_get_battery()` 返回真实百分比，表盘能反映充电。
- **涉及文件**：`port/linkit/w2_port_linkit.c`、`hal/w2_hal.h`、`main.c`
- **具体动作**：
  1. `w2_pmu_init()` → 调 `hal_charger_meter_init()`（一次性）。
  2. `w2_pmu_get_battery()` → `hal_charger_meter_get_battery_voltage_sense(&mv)` + 分段表（3.40/3.55/3.70/3.85/4.00/4.20V → 0/20/50/75/90/100），带 3 点滑动平均 + 百分比变化 ≥1 才更新。
  3. `w2_pmu_is_charging()` → `hal_charger_get_charger_detect_status()`。
  4. 调用点从每秒改为每 10s（`main.c:894`）。
  5. 首次上电把 `mv` 与 `%` 一并写进自检报告（Q6 用）。
- **依赖**：T01
- **验收（真机）**：① 报告里的 mV 落在 3400~4250；② 插 USB 后 `is_charging=true` 且 % 单调上升；③ 连续放电 30 分钟内 % 单调不跳变（≥3 个不同值）。
- **改动量**：**中**（标定曲线需要现场调，代码本身 <80 行）

### T04 表盘接线：短按换表盘 + 长按关机 + 指针表盘显示电量【P0】

- **目标**：按键三个行为全部有反应；默认表盘能看到电量。
- **涉及文件**：`main.c`、`apps/watchface/w2_watchface.c`、`apps/watchface/watchface_analog.c`、`apps/watchface/watchface_digital.c`、`apps/input/w2_button.c`
- **具体动作**：
  1. `main.c:480` 的 `w2_digital_face_next()` 改成 `w2_watchface_switch((g_cur+1)%W2_WATCHFACE_COUNT)`，并在 `w2_watchface.c` 里加 `w2_watchface_next()`。
  2. 长按：`W2_BTN_LONG` → `hal_sleep_manager_enter_power_off_mode()`（先 `hal_sleep_manager_init()`）或按 Q5 结论退回「PMU 硬件关机」。**先实现，再按 Q5 的实测决定保留哪条**。
  3. `watchface_analog.c` 加一个 20px 电量 label（位置参考 `w2_lcd.h:88` 的安全区 R≤150，建议 y≈270 处或 12 点下方）。
  4. `watchface_digital.c` 的时间行加秒（`%02d:%02d:%02d`）或加一个小秒点，满足「每秒走字」在数字表盘也成立。
  5. 切换时打点记录 LVGL 剩余堆（`lv_mem_monitor`），防止 64KB 堆被切表盘吃光。
- **依赖**：T01、T03（电量值）
- **验收（真机）**：① 短按在「指针→数字→运动→指针」循环，每次都能在 1s 内出画面；② 连续切 50 次后 `lv_mem_monitor().free_size` 与首次相差 <2KB；③ 长按 3s 关机（或按 Q5 结论给出实际行为）；④ 指针表盘可见电量数字且与报告一致。
- **改动量**：**中**

### T05 时间设置通道：UART0 调试命令【P0，含硬件前置风险】

- **目标**：不重新编译就能改时间。
- **前置**：Q7（UART0 pin16/17 是否可接触）。**若不可接触**，本任务降级为「编译期 `W2_BOOT_TIME_*` + 短按调分/长按调时」的最小设置界面，或改走 USB CDC（工作量翻倍）。
- **涉及文件**：新增 `port/linkit/w2_console.c` / `.h`；`main.c`；`Makefile`
- **具体动作**：
  1. `hal_uart_init(HAL_UART_0, 115200, 8N1)`（pin16/17 已被 `w2_pinmap.h` 复用成 `U0RXD/U0TXD`，无需改 pinmux）。
  2. 主循环里用「先 `hal_uart_get_available_receive_bytes()` 再 `hal_uart_receive_polling()`」的非阻塞读法（照抄 `w2_gnss_port.c:24-34` 的正确写法，**不要**直接 `receive_polling`）。
  3. 命令集（够用即可）：`TIME=YYYY-MM-DD HH:MM:SS` / `BATT?` / `STAT?`（返回 flush ms、reset 次数、LVGL free）。
  4. 命令处理里只调 `w2_time_set()`，不做任何显示逻辑。
- **依赖**：T01、T02
- **验收（真机）**：① 串口发 `TIME=2026-11-06 10:10:30` → 表盘 1s 内跳到正确时间并继续走秒；② 断电重启后时间保持；③ `STAT?` 能返回 max flush ms；④ 不发命令时主循环周期不增加（用报告里的 loop 计数对比）。
- **改动量**：**中**

### T06 熄屏与唤醒（伪睡眠优先，真睡眠可选）【P1】

- **目标**：满足「短按唤醒」，同时不炸掉整机稳定性。
- **涉及文件**：`main.c`、`port/linkit/w2_port_linkit.c`、`hal/w2_hal.h`
- **具体动作**：
  1. 第一步（稳）：10s 无操作 → `w2_display_set_brightness(0)` + 停止 LVGL 刷新（`lv_timer_enable(false)`）；按键 → 恢复。
  2. 第二步（可选）：`hal_sleep_manager_init()` + `hal_sleep_manager_set_sleep_time()` + `hal_sleep_manager_enter_sleep_mode()`；同时补上被 `-DW2_NO_SLEEP_MANAGER` 关掉的 LCD 睡眠句柄注册并验证 DSI 恢复（风险点：`hal_display_dsi_restore_callback()` 是否够用）。
  3. 唤醒后必须重新推一帧（否则面板停在旧内容）。
- **依赖**：T01、T04
- **验收（真机）**：① 静置 10s 灭屏（肉眼确认无背光）；② 短按 300ms 内亮屏且画面正确（不是花屏/黑屏）；③ 灭屏 → 亮屏循环 20 次无异常；④ 若做第二步：灭屏期间不被 WDT 复位（报告里 reset 计数不增长）。
- **改动量**：**中~大**（第二步不可控因素多）

### T07 10 分钟稳定性回归 + 记录归档【P0】

- **目标**：把「不卡死、不花屏」变成可重复的客观结论。
- **涉及文件**：`main.c`（加 `#ifdef W2_SOAK_TEST` 自测模式）、`docs/真机测试记录.md`（新增章节）
- **具体动作**：自测模式 = 每 60s 换一次表盘 + 每 10s 写一次报告（flush ms / reset 计数 / LVGL free heap / 电池 mV）→ 跑 10 分钟后 BROM 读回报告。
- **依赖**：T01..T06
- **验收（真机）**：① 10 分钟 0 次复位；② 报告里 max flush ms 无随时间上升趋势；③ LVGL free heap 不单调下降；④ 视频回放无花屏/无闪黑；⑤ 10 分钟后与参考时钟误差 <2s。
- **改动量**：**小**

### T08（可选，P2）开 CPU cache：性能翻倍的唯一手段

- **目标**：把 flush 与绘制提速（当前 `startup_mt2523.s:70` 关 cache 后无人开）。
- **涉及文件**：`main.c`、可能新增 `port/linkit/w2_cache.c`
- **具体动作**：照官方 `sys_init.c` 的 `cache_init()` 移植（`hal_cache_init` + `hal_cache_set_size(32KB)` + 区域配置），**但必须**把帧缓冲 `g_buf` 保持在 `.noncached_zidata`，且 LVGL 通过 `lv_img` 引用的 `s_face_px/s_an_px`（在 `.bss`/VRAM）也要确认 DMA 不读它们（目前是 CPU 合成到 g_buf，安全）。
- **依赖**：T01（需要 flush ms 基线）
- **验收**：开 cache 后 max flush ms 下降 ≥30%，且 10 分钟无花屏（T07 复跑）。
- **改动量**：**中**（风险高，一花屏就要回退）

---

## 8. Shared Knowledge（给工程师的硬约束）

1. **不要照 `docs/显示问题结论.md` 把 `W2_LCD_OUTPUT_FMT` 改回 `0x20`**；现状是 `0x50`（RGB565）+ `DCS 0x3A=0x05`，两者配套。
2. `hal_flash_erase/write` 的**地址是相对 flash 基址的偏移**，不是绝对地址（`w2_lcd_nt35350.c:172-177`）。
3. SDK 的 `hal_i2c_master_*` **不检查 ACK**，NACK 也返回 OK；判器件存亡只能用 `w2_i2c_ping()`（软件时序）。
4. `hal_uart_receive_polling()` 是**阻塞**的（要够 size 字节才返回）；必须 `get_available_receive_bytes` 先查（`hal_uart.h:95`）。
5. 本工程**不起 FreeRTOS 调度器**：禁止用 `vTaskDelay/xTaskGetTickCount/xTaskCreate`，时间一律 `w2_hal_millis()`（GPT 32K）。任何官方中间件（battery_management / gnss middleware / audio_manager）都因这条规则被排除。
6. 所有新增的延时/等待都必须带 guard 计数，**不允许无超时死等**（历史上 `display_dsi_exit_ulps()` / `set_command_queue(...,true)` 都因此卡死过）。
7. 编译环境（已验证）：
   ```bash
   export PATH="/c/w2tc-arm/mingw64/bin:/c/w2tc-arm/make32/bin:$PATH"
   cd "/c/Users/Clevo/WorkBuddy/2026-11-02-14-00-13/W2-firmware-port"
   make        # → build/w2_firmware.bin（当前 text 521424 / data 2440 / bss 1126588）
   ```
   `make sim` **在本机不可用**（缺主机 gcc）。
8. 刷写：`_tools/IoT_Flash_Tool/win/` 下 `coda.exe --cfg w2_flash.cfg -a -d --reset`；回滚用 `w2_orig.cfg`（4MB）。`--reset` 是数字复位，**电源域状态会保留**，怀疑电源相关时必须冷启动（拔线 → 长按电源键 10s → 松手等 2s → 插线）。
9. 诊断报告通道：`hal_flash` 偏移 `0x00380000`（魔数 `W2RP`）/ `0x00390000`（PMU 快照 `WPMU`），刷完后用 `tools/brom_dump.py` 读回。

---

## 9. 结论（一句话总结）

MVP 不是「缺一大堆功能」，而是**三层各缺一块**：

- **渲染层**：被 221ms 诊断延时掐住（T01，改动最小、收益最大，**建议最先做**）；
- **数据层**：电量是假的（T03）、时间只差一个设置入口（T02 + T05）；
- **交互层**：按键事件是通的，但下游没接（T04）。

按 T01 → T02 → T03 → T04 做完，就已是「能戴的表」；T05 / T06 / T07 是把它变成「能长期戴的表」。
