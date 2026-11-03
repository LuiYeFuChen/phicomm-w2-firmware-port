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
void w2_gpio_write(w2_gpio_id_t id, bool high) { (void)id; (void)high; }
bool w2_gpio_read(w2_gpio_id_t id) { (void)id; return false; }
void w2_gpio_set_callback(w2_gpio_isr_cb_t cb) { (void)cb; }

void w2_i2c_init(void) {}
bool w2_i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len)
{ (void)addr; (void)reg; (void)buf; (void)len; return false; }
bool w2_i2c_write(uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len)
{ (void)addr; (void)reg; (void)buf; (void)len; return false; }
bool w2_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val)
{ (void)addr; (void)reg; (void)val; return false; }
bool w2_i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val)
{ (void)addr; (void)reg; (void)val; return false; }

void w2_display_init(void) {}
void w2_display_flush(lv_color_t *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{ (void)buf; (void)x; (void)y; (void)w; (void)h; }
void w2_display_set_brightness(uint8_t pct) { (void)pct; }

void w2_pmu_init(void) {}
uint8_t w2_pmu_get_battery(void) { return 80; }
bool w2_pmu_is_charging(void) { return false; }

void w2_touch_init(void) {}
bool w2_touch_read(w2_touch_point_t *pt) { (void)pt; return false; }

void w2_hal_time_init(void) { /* 仿真无硬件计时器，空实现 */ }

uint32_t w2_hal_millis(void) { return g_ticks_ms; }

void w2_hal_delay_ms(uint32_t ms)
{
    /* 仿真：直接推进软件节拍，不做真实睡眠 */
    g_ticks_ms += ms;
}
