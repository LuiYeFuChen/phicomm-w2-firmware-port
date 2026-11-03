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
/* 注册按键回调（用于电源键短按/长按） */
typedef void (*w2_gpio_isr_cb_t)(w2_gpio_id_t id, bool pressed);
void w2_gpio_set_callback(w2_gpio_isr_cb_t cb);

/* ============ I2C（传感器总线） ============ */
void     w2_i2c_init(void);
bool     w2_i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len);
bool     w2_i2c_write(uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len);
bool     w2_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val);
bool     w2_i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val);

/* ============ 显示 ============ */
void w2_display_init(void);
void w2_display_flush(lv_color_t *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h);
void w2_display_set_brightness(uint8_t pct);   /* 0-100 */

/* ============ 电源/PMU ============ */
void    w2_pmu_init(void);
uint8_t w2_pmu_get_battery(void);   /* 0-100 */
bool    w2_pmu_is_charging(void);

/* ============ 触摸 ============ */
typedef struct {
    bool     pressed;
    uint16_t x;
    uint16_t y;
} w2_touch_point_t;

void w2_touch_init(void);
bool w2_touch_read(w2_touch_point_t *pt);

/* ============ 定时/系统 ============ */
/*
 * 时间基准初始化。真机用硬件 GPT（不依赖 FreeRTOS 调度器），仿真为空实现。
 * 必须在任何 w2_hal_millis() / w2_hal_delay_ms() 之前调用一次。
 */
void     w2_hal_time_init(void);
uint32_t w2_hal_millis(void);
void     w2_hal_delay_ms(uint32_t ms);

#ifdef __cplusplus
}
#endif

#endif /* W2_HAL_H */
