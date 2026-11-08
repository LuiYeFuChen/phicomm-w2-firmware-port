/*
 * 仿真用硬件抽象（mock HAL）
 *
 * 把 w2_hal.h 声明的接口实现为“控制台/空操作”版本，使应用层可在 PC 上编译运行。
 * 用一个软件计数器模拟系统节拍（毫秒）。
 */
#include "w2_hal.h"
#include "lvgl/lvgl.h"   /* 取 lv_color_t 定义 */

#include <stdio.h>

static uint32_t g_ticks_ms = 0;

void w2_gpio_init(void) {}
uint32_t w2_gpio_applied_count(void) { return 0; }
uint8_t w2_gpio_loopback_test(uint8_t pin) { (void)pin; return 0; }
void w2_motor_pulse(uint8_t pin, uint16_t hold_ms) { (void)pin; (void)hold_ms; }
void w2_backlight_variant(uint8_t variant) { (void)variant; }
void w2_gpio_write(w2_gpio_id_t id, bool high) { (void)id; (void)high; }
bool w2_gpio_read(w2_gpio_id_t id) { (void)id; return false; }
void w2_gpio_set_callback(w2_gpio_isr_cb_t cb) { (void)cb; }

/* 电源键（PMU 硬件电源键）。
 *
 * 【必须存在】apps/input/w2_button.c 的 w2_btn_poll() 无条件调用它，而
 * SIM_SRCS 里包含 w2_button.c。缺这个定义 → `make sim` 链接期报
 * undefined reference to `w2_key_power_pressed`。
 * 签名与 hal/w2_hal.h 逐字一致：bool w2_key_power_pressed(uint8_t *raw);
 * 仿真里永远"没按下"（false），raw 回填 1（PMU 原始形态：1=松开）。 */
bool w2_key_power_pressed(uint8_t *raw)
{
    if (raw != NULL) {
        *raw = 1u;
    }
    return false;
}

void w2_i2c_init(void) {}
uint32_t w2_i2c_live_bus_mask(void) { return 0; }
uint32_t w2_i2c_up_bus_mask(void) { return 0; }
uint8_t w2_i2c_active_bus(void) { return 0; }
uint32_t w2_i2c_scan_bus(uint8_t bus, uint32_t *bitmap, uint8_t bm_words)
{ (void)bus; (void)bitmap; (void)bm_words; return 0; }
uint32_t w2_i2c_bb_scan(uint8_t bus, uint32_t *bitmap, uint8_t bm_words)
{ (void)bus; (void)bitmap; (void)bm_words; return 0; }
bool w2_i2c_ping(uint8_t addr7) { (void)addr7; return false; }
bool w2_i2c_ping_on(uint8_t bus, uint8_t addr7) { (void)bus; (void)addr7; return false; }
uint8_t w2_i2c_idle_levels(uint8_t bus) { (void)bus; return 0xFF; }
uint8_t w2_i2c_line_test(uint8_t bus, uint8_t pupd, uint8_t r0, uint8_t r1)
{ (void)bus; (void)pupd; (void)r0; (void)r1; return 0xFF; }
bool w2_i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len)
{ (void)addr; (void)reg; (void)buf; (void)len; return false; }
bool w2_i2c_write(uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len)
{ (void)addr; (void)reg; (void)buf; (void)len; return false; }
bool w2_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val)
{ (void)addr; (void)reg; (void)val; return false; }
bool w2_i2c_read_reg_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *val)
{ (void)bus; (void)addr; (void)reg; (void)val; return false; }
bool w2_i2c_read_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len)
{ (void)bus; (void)addr; (void)reg; (void)buf; (void)len; return false; }
bool w2_i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val)
{ (void)addr; (void)reg; (void)val; return false; }

void w2_display_init(void) {}
void w2_display_flush(lv_color_t *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{ (void)buf; (void)x; (void)y; (void)w; (void)h; }
void w2_display_set_brightness(uint8_t pct) { (void)pct; }

void w2_pmu_init(void) {}
uint8_t w2_pmu_get_battery(void) { return 80; }
bool w2_pmu_battery_valid(void) { return true; }
int32_t w2_pmu_get_battery_mv(void) { return 3950; }
bool w2_pmu_is_charging(void) { return false; }
void w2_power_off(void) { /* 仿真：不真的关机 */ }

/* 仿真没有 RTC，给一个固定时间（这样表盘/日期标签至少是确定的） */
bool w2_time_get(w2_datetime_t *out)
{
    if (out == NULL) {
        return false;
    }
    out->year    = 2026;
    out->month   = 11;
    out->day     = 6;
    out->hour    = 10;
    out->minute  = 10;
    out->second  = (uint8_t)((g_ticks_ms / 1000u) % 60u);
    out->weekday = 5;   /* 2026-11-06 = 周五（0=周日） */
    return true;
}

bool w2_time_set(const w2_datetime_t *in)
{
    (void)in;
    return true;   /* 仿真：不保存 */
}

void w2_touch_init(void) {}
bool w2_touch_read(w2_touch_point_t *pt) { (void)pt; return false; }

void w2_hal_time_init(void) { /* 仿真无硬件计时器，空实现 */ }

uint32_t w2_hal_millis(void) { return g_ticks_ms; }

void w2_hal_delay_ms(uint32_t ms)
{
    /* 仿真：直接推进软件节拍，不做真实睡眠 */
    g_ticks_ms += ms;
}
