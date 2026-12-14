/*
 * W2 硬件抽象层统一接口（InfiniTime 风格，不依赖 SDK）
 *
 * 上层 app/services 只 include 本头文件；具体实现放在 port/linkit/，
 * 把 linkit_sdk 的 hal_gpio/hal_i2c/hal_spi 等桥接过来。
 */
#ifndef W2_HAL_H
#define W2_HAL_H

#include <stdint.h>
#include <stdbool.h>

/* w2_display_flush() 用到 lv_color_t，故本接口层需引入 LVGL 颜色类型。
 * SIM 构建经 -Iport/sim 解析为 mock；ARM 构建经 -I$(LVGL_PATH) 解析为真 LVGL。 */
#include "lvgl/lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ============ GPIO ============ */
typedef enum {
    W2_GPIO_KEY_POWER = 0,   /* 实体电源键 */
    W2_GPIO_MOTOR,           /* 振动马达 */
    W2_GPIO_LED,             /* LED */
} w2_gpio_id_t;

void w2_gpio_init(void);
void w2_gpio_write(w2_gpio_id_t id, bool high);
bool w2_gpio_read(w2_gpio_id_t id);
/* 直接读任意物理引脚电平（诊断用，绕过 w2_gpio_id_t 这套抽象）。
 * pin 就是 GPIO 编号 0..48；*ok 非空时写回本次读取是否成功。
 * 用途：电源键到底接在哪个脚上，官方资料没写，只能逐个试。 */
bool w2_gpio_pin_read(uint8_t pin, bool *ok);

/* 电源键（PMU 硬件电源键）当前是否按下。
 *
 * 为什么不用 GPIO：2026-11-06 实测扫完 49 个引脚，按电源键时只有 GPIO_43
 * （面板 TE 信号）在跳，其余全无反应 —— 按键根本不在 GPIO 上。
 * 它接的是 PMU 的 PWRKEY 输入，SDK 里对应 HAL_KEYPAD_KEY_PMU_LONG_PRESS，
 * 状态在 PMU 寄存器 PSSTS2 的 bit4（0 = 按下，低有效）。
 *
 * raw 非空时写回寄存器原始值，便于在没按下却读不到 0 时排查。 */
bool w2_key_power_pressed(uint8_t *raw);
/* 电源键中断事件累计数（诊断：为 0 说明 PMU 中断通路没起来） */
uint32_t w2_pwrkey_event_count(void);
/* 注册按键回调（用于电源键短按/长按） */
typedef void (*w2_gpio_isr_cb_t)(w2_gpio_id_t id, bool pressed);
void w2_gpio_set_callback(w2_gpio_isr_cb_t cb);
/* 上次 w2_gpio_init() 成功套用了多少个引脚（0..49，用于自检报告） */
uint32_t w2_gpio_applied_count(void);
/* 回环自检：驱动引脚为高/低再读回，验证"读引脚"这条链路本身是否可信 */
uint8_t w2_gpio_loopback_test(uint8_t pin);

/* 马达探测：把指定引脚拉高 hold_ms 再放低。
 * 官方固件里马达的驱动脚没有文档，只能逐脚试点；W2_GPIO_MOTOR 这个枚举
 * 目前没有落实成具体引脚。 */
void w2_motor_pulse(uint8_t pin, uint16_t hold_ms);

/* 背光两种驱动的 A/B 对照（实机判断用）：
 *   0 = GPIO_44 作普通 GPIO 输出高（官方引脚表记录的形态）
 *   1 = GPIO_44 复用成 DISP_PWM（复用号 2），由 PWM 占空比控制亮度
 * 背光始终不亮，需要现场确认到底是哪一种接法。 */
void w2_backlight_variant(uint8_t variant);

/* ============ I2C（传感器总线） ============ */
/*
 * W2 板上挂着两条 I2C：I2C0（pin36/37）、I2C2（pin19/20）。
 * w2_i2c_init() 会把两条都打开，然后按已知传感器地址探测，
 * 选一条真有器件回 ACK 的作为后续所有读写使用的总线。
 * 这样就不必再靠猜"传感器到底接在哪条总线上"。
 */
void     w2_i2c_init(void);
/* 各总线上是否发现了任何 ACK 设备：bit0=I2C0 bit1=I2C1 bit2=I2C2 */
uint32_t w2_i2c_live_bus_mask(void);
/* 控制器 init 成功且两条线自检为空闲高电平的总线：bit0=I2C0 等 */
uint32_t w2_i2c_up_bus_mask(void);
/* 实际选中的总线号（0/1/2），没有设备时返回 0 */
uint8_t  w2_i2c_active_bus(void);
/* 硬件控制器扫描（权威）：send/receive_polling 事务失败（含 NACK）返回
 * ERROR（I2C_ENABLE_POLLING_TIMEOUT 已开启，不会卡死），所以命中即真 ACK。
 * 位 bang 才有"上升沿慢导致的假 ACK"问题。 */
uint32_t w2_i2c_scan_bus(uint8_t bus, uint32_t *bitmap, uint8_t bm_words);
/* 同上，但用 GPIO 模拟 I2C 时序、真读 ACK 位。GPIO 模式下板上电平爬升慢，
 * 会出现开头一串假 ACK——只作对照，不作结论。 */
uint32_t w2_i2c_bb_scan(uint8_t bus, uint32_t *bitmap, uint8_t bm_words);
/* 扫一条总线并把命中地址 printf 出来（开机 I2C 普查，日志经 CDC 出） */
uint32_t w2_i2c_bb_scan_print(uint8_t bus);
/* 开机普查结果的字符串（" n=X a=69 2E ..." 形式），SENS? 直接引用 */
const char *w2_i2c_scan_str(uint8_t bus);
/* 用硬件控制器扫一条总线、printf 并存字符串；返回命中个数 */
uint32_t w2_i2c_hw_scan_print(uint8_t bus);
/* 硬件控制器普查结果字符串（权威），SENS? 直接引用 */
const char *w2_i2c_hwscan_str(uint8_t bus);
/* 焊盘驱动测试：SCL/SDA 推挽推高能否读回高。推不高=被钳死（器件没供电） */
void     w2_i2c_pad_drive_test(uint8_t bus);
/* 焊盘驱动测试结果字符串 */
const char *w2_i2c_pad_str(uint8_t bus);
/* 内部上拉实验空闲电平记录字符串 */
const char *w2_i2c_pull_str(uint8_t bus);
/* 传感器供电探针结果（候选 GPIO 拉高后总线命中数），REPORT 里可查 */
void     w2_i2c_sensor_power_probe(void);
const char *w2_i2c_pwr_str(void);
/* 传感器电源开关：GPIO22 拉高 = LDO 使能（真机实验实证） */
void     w2_sensor_power(uint8_t on);
/* 软件时序问一个器件是否真的 ACK（HAL 的读成功不代表存在） */
bool     w2_i2c_ping(uint8_t addr7);
bool     w2_i2c_ping_on(uint8_t bus, uint8_t addr7);
/* 空闲电平：bit1=SCL bit0=SDA（1=高），0xFF=该总线未引出 */
uint8_t  w2_i2c_idle_levels(uint8_t bus);
/* 按指定上下拉配置测一次电平（诊断外部上拉/短路用） */
uint8_t  w2_i2c_line_test(uint8_t bus, uint8_t pupd, uint8_t r0, uint8_t r1);
bool     w2_i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len);
bool     w2_i2c_write(uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len);
bool     w2_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val);
bool     w2_i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val);
/* 在指定总线上读一个寄存器（绕开自动选路）。用于"这个器件到底挂在哪条总线上" */
bool     w2_i2c_read_reg_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *val);
/* 在指定总线上连续读多个寄存器 */
bool     w2_i2c_read_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len);
/* 在指定总线上写：与 read_on 对称，不依赖自动选路 */
bool     w2_i2c_write_on(uint8_t bus, uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len);
bool     w2_i2c_write_reg_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t val);

/* ============ 显示 ============ */
void w2_display_init(void);
void w2_display_flush(lv_color_t *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h);
void w2_display_set_brightness(uint8_t pct);   /* 0-100 */

/* ============ 电源/PMU ============ */
/*
 * 初始化顺序（w2_pmu_init() 内部按这个顺序做）：
 *   1) hal_sleep_manager_init()     —— 长按关机（enter_power_off_mode）的前置条件；
 *   2) hal_charger_meter_init()     —— AUXADC 电量计，w2_pmu_get_battery() 的数据源。
 * 不在这里调 pmu_init_mt6385()：那一层由 bootloader / 官方 BSP 负责，
 * 应用层重复调用会和 bootloader 的 PMU 配置冲突。
 */
void    w2_pmu_init(void);
/* 电量百分比 0-100。内部是 AUXADC 电压 → 分段线性插值，带 3 点中值滤波
 * 和 2% 死区（变化不足 2% 不更新，防抖）。读失败时返回上一次的可用值。 */
uint8_t w2_pmu_get_battery(void);
/* 电量是否**真的采到过有效值**。
 *
 * 为什么必须有这个：w2_pmu_get_battery() 返回的是 uint8_t，0 既可能表示
 * "没电"也可能表示"不知道"。上层如果只看数字，就会在电量计初始化失败时
 * 把 0% 当成事实显示出来（表盘上"0%"会让人以为设备快关机了）。
 * 约定：
 *   true  → w2_pmu_get_battery() 是实测值，可以显示；
 *   false → 目前还是未知，界面应显示 "--%"，不要显示 0%。
 * 一旦成功采到过一次就保持 true（后续读失败沿用上一次的值）。 */
bool    w2_pmu_battery_valid(void);
/* 最近一次量到的电池电压（mV）。从未成功采样过时返回 -1。
 * 用途：百分比来自分段表（可能标错），mV 是 ADC 原始量，可独立核对。 */
int32_t w2_pmu_get_battery_mv(void);
bool    w2_pmu_is_charging(void);

/* 进入关机（PMU power-off）。内部走 hal_sleep_manager_enter_power_off_mode()，
 * 要求 w2_pmu_init() 已经调用过（hal_sleep_manager_init()）。
 *
 * 注意：PMU 对电源键长按本身还有一套硬件行为，可能直接切电、也可能把事件
 * 吞掉。软件这一层只能做到"收到长按事件就主动关机"，实际能否生效必须真机确认。 */
void    w2_power_off(void);

/* ============ 触摸 ============ */
typedef struct {
    bool     pressed;
    uint16_t x;
    uint16_t y;
} w2_touch_point_t;

void w2_touch_init(void);
bool w2_touch_read(w2_touch_point_t *pt);
/* 触摸诊断（IT7258 裸机驱动）：探测到的 I2C 总线号（0/2，0xFF=未找到）、
 * 探测到的器件数、读成功/失败次数。供 STAT? 输出，真机确认器件是否在位。 */
uint8_t  w2_touch_bus(void);
uint32_t w2_touch_probe_count(void);
uint32_t w2_touch_read_count(void);
uint32_t w2_touch_fail_count(void);

/* ============ 定时/系统 ============ */
/*
 * 时间基准初始化。真机用硬件 GPT（不依赖 FreeRTOS 调度器），仿真为空实现。
 * 必须在任何 w2_hal_millis() / w2_hal_delay_ms() 之前调用一次。
 */
void     w2_hal_time_init(void);
uint32_t w2_hal_millis(void);
void     w2_hal_delay_ms(uint32_t ms);

/* ============ RTC（掉电走时） ============
 * MT2523 的 RTC 在 PMU 的独立电源域里，只要纽扣/主电池还有电就一直在走，
 * 是"这块表断电换电池也不丢时间"的基础。
 *
 * 语义：rtc_year 在芯片里是相对 BASE_YEAR(2000) 的偏移，这里已经换算成
 * 完整的公历年（2000..2127）返回，调用者不用关心偏移。
 *
 * 返回 false 表示 RTC 不可用（初始化失败 / 读失败 / 尚未设置过），
 * 此时调用者应当保留原有时间，不要把结构体清成 0。
 */
bool w2_rtc_get(uint8_t *hour, uint8_t *minute, uint8_t *second,
                uint8_t *day, uint8_t *month, uint8_t *week, uint16_t *year);

/* 写 RTC。用于首次上电（读到 2000-01-01 00:00:00）时给一个初值。 */
bool w2_rtc_set(uint16_t year, uint8_t month, uint8_t day,
                uint8_t hour, uint8_t minute, uint8_t second, uint8_t week);

/* ============ 时间（结构化封装） ============
 * 上层应用（main / 表盘）不应该关心 8 个分散的 out 参数，更不应该自己算
 * BASE_YEAR 偏移。这里给一个结构化的薄封装，内部就是 w2_rtc_get/set。
 *
 * 星期约定 —— **全工程统一成 0=周日, 1=周一, 2=周二 … 6=周六**：
 *   hal_rtc_set_time() 内部把 week+1 写进寄存器、hal_rtc_get_time() 再减 1
 *   读回，SDK 这一层已经自洽（0..6）。所以**调用方不要在这里再做任何 ±1**，
 *   多一次映射就会得到 off-by-one（例如把周五 5 变成周六 6）。
 *   校验例子：设置 2026-11-06（周五）时 weekday 必须传 5，读回也必须是 5。
 */
typedef struct {
    uint16_t year;      /* 2000..2127（已换算成公历年，不含 BASE_YEAR 偏移） */
    uint8_t  month;     /* 1..12 */
    uint8_t  day;       /* 1..31 */
    uint8_t  hour;      /* 0..23 */
    uint8_t  minute;    /* 0..59 */
    uint8_t  second;    /* 0..59 */
    uint8_t  weekday;   /* 0=周日, 1=周一 … 6=周六 */
} w2_datetime_t;

/* 读当前时间。返回 false 表示 RTC 不可用（未初始化 / 读失败），
 * 此时 out 内容未定义，调用方应保留原有时间。out 为 NULL 时返回 false。 */
bool w2_time_get(w2_datetime_t *out);

/* 写时间（同时校验取值范围，越界直接返回 false，不写硬件）。 */
bool w2_time_set(const w2_datetime_t *in);

#ifdef __cplusplus
}
#endif

#endif /* W2_HAL_H */
