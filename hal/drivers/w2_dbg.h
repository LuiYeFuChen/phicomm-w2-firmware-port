/*
 * W2 启动进度日志（黑屏调试用，RAM 多地址镜像版）
 *
 * 背景：W2 的屏幕是唯一的输出通道，固件一旦在 LCD 初始化里卡死，外部看不到
 * 任何信息（没有串口、没有 USB、没有背光）。这里用两个硬件能力拼出一条旁路：
 *
 *   1. 看门狗（WDT，8 秒，不喂）—— 卡死必然触发复位，不会永久挂住；
 *   2. RAM 进度槽 —— 每到一个阶段，把 magic/stage/seq 写到 8 个候选地址。
 *
 * 复位后芯片重新跑 BROM，BROM 停留约 15 秒等握手。这段时间里用
 * `tools/brom_ramlog.py` 把这些地址读出来，就能看到卡在哪一步。
 *
 * 为什么是 8 个地址而不是 1 个：
 *   链接脚本声明了 RAM(0x00000000, 4MB) 和 VRAM(0x10000000, 4MB)，而
 *   .data/.bss 落在 VRAM 侧。两者究竟是不是同一片 SRAM 的两个别名，
 *   没有文档背书，只能实测。所以统一写到 8 个偏移相同的地址，读回哪个
 *   有魔数就同时确定了两件事：应用写的 RAM 能不能被 BROM 读到，
 *   以及 VRAM 与 RAM 的对应关系。
 *
 * 为什么不再用 flash：
 *   应用擦写自己正在执行的 NOR，CPU 会在 SFI 控制器上 stall，随后被看门狗
 *   复位——实测表现为"应用一跑、9 秒后 BROM 回来"，而 flash 一个字节没变。
 *   XIP 下这条路不通，除非把擦写代码搬到 RAM 执行，代价不值得。
 *
 * 槽结构（每个候选地址 16 字节）：
 *   +0  magic W2_DBG_MAGIC
 *   +4  stage（阶段号，0xD0DE0001 表示初始化全部完成）
 *   +8  seq（写了几次，用来判断是不是本轮写入的）
 */


#ifndef W2_DBG_H
#define W2_DBG_H

#include <stdint.h>

#define W2_DBG_MAGIC        0x57424447u   /* "WBDG" */
#define W2_DBG_DONE_MAGIC   0xD0DE0001u

/* 阶段号约定（读日志时按这张表解释） */
#define W2_ST_DBG_INIT      1
#define W2_ST_TIME_INIT     2
#define W2_ST_GPIO          3
#define W2_ST_I2C           4
#define W2_ST_PMU           5
#define W2_ST_DISPLAY       6
#define W2_ST_PORT          7
#define W2_ST_BMI160        8
#define W2_ST_YAS533        9
#define W2_ST_MT2511        10
#define W2_ST_LVGL_INIT     11
#define W2_ST_DISP_DRV      12
#define W2_ST_WATCHFACE     13
#define W2_ST_MAIN_LOOP     14

/* 充电管理阶段（15-18，c31aedb 满电启动复位循环的定位标记）：
 * 15/16 = w2_charger_init 前后（boot 路径，只做状态探测）；
 * 17/18 = apply_config 前后（1Hz service，全部充电寄存器写在这里）。
 * 若下一轮真机日志停在 15→17 之间，即坐实充电寄存器序列触发
 * PMIC 级异常；停在其他区间则嫌疑转向别处。 */
#define W2_ST_CHARGER_INIT  15
#define W2_ST_CHARGER_READY 16
#define W2_ST_CHG_CFG_PRE   17
#define W2_ST_CHG_CFG_DONE  18

/* 屏幕初始化内部细分：20 起 */
#define W2_ST_LCD_ENTER     20
#define W2_ST_LCD_PWREN     73   /* GPIO_44 拉高：面板模拟电源使能（新增） */
#define W2_ST_LCD_MTCMOS    21
#define W2_ST_LCD_DSI_REST  22
#define W2_ST_LCD_INIT      23
#define W2_ST_LCD_DSI_INIT  24
#define W2_ST_LCD_DPHY      25
#define W2_ST_LCD_RESET     26
#define W2_ST_LCD_DSI_PWR   27   /* 打开 HAL_CLOCK_CG_DSI0 */
#define W2_ST_LCD_SEQ       30   /* 30 + n = 第 n 条初始化命令（n 从 1 起） */
#define W2_ST_LCD_TE        40
#define W2_ST_LCD_BACKLIGHT 41
#define W2_ST_LCD_DONE      42
#define W2_ST_LCD_PWROFF    45   /* 初始化收尾 power_off（官方 bsp_lcd_init 模型） */

/* DSI 初始化前的三道探针（用来把 display_dsi_init 内部可能的死等分开定位）
 * 50 → 51 之间是微秒级延时测试；51 → 52 之间是清 ULPS 标志；
 * 52 → 24 之间是 hal_display_dsi_init()。 */
#define W2_ST_DSI_PRECHECK  50
#define W2_ST_DSI_US_OK     51
#define W2_ST_DSI_ULPS_CLR  52

/* hal_display_lcd_init() 内部的六道插桩（SDK 里用弱符号钩子调用）
 *   60 进入 → 61 display_lcd_init 返回 → 62 init_para 返回
 *   → 63 color_init 返回 → 64 注册 ISR → 65 设优先级 → 66 使能 IRQ */
#define W2_ST_LCDINIT_ENTER 60
#define W2_ST_LCDINIT_DISP  61
#define W2_ST_LCDINIT_PARA  62
#define W2_ST_LCDINIT_COLOR 63
#define W2_ST_LCDINIT_REG   64
#define W2_ST_LCDINIT_PRIO  65
#define W2_ST_LCDINIT_IRQ   66

/* w2_pmu_init() 内部细分（67-69）：里面三个 SDK 调用任何一个都可能崩，
 * 停在 4(I2C) 与 5(PMU) 之间时靠这三个号区分。
 *   67 = hal_sleep_manager_init 返回
 *   68 = hal_keypad_powerkey_init + 回调注册 完成
 *   69 = hal_charger_meter_init 返回（AUXADC 电量计）
 * 之后才轮到 main.c 里的 W2_ST_PMU(5)。 */
#define W2_ST_PMU_SLEEPMGR  67
#define W2_ST_PMU_PWRKEY    68
#define W2_ST_PMU_METER     69

void     w2_dbg_init(void);
void     w2_dbg_mark(uint32_t stage);
void     w2_dbg_done(void);
uint32_t w2_dbg_last(void);

/* 只喂狗、不推进阶段、不延时。
 * 长驻循环（主循环、屏幕自检）里必须周期性调用它，否则 15 秒后必复位。 */
void     w2_dbg_feed(void);

#endif /* W2_DBG_H */
