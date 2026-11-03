/*
 * linkit_sdk 移植桥接层
 *
 * 这是整个工程里唯一 include linkit_sdk 头文件的地方。
 * 上层通过 hal/w2_hal.h 调用，这里把 SDK 的 hal_gpio/hal_i2c/hal_pmu
 * 等接口桥接成 W2 的统一接口。
 *
 * 注意：本文件需要真实的 linkit_sdk 源码才能编译，头文件路径由
 * Makefile 的 SDK_PATH 决定。当前作为移植对照骨架提供。
 */
#include "w2_hal.h"

/* linkit_sdk 头文件（需 SDK_PATH 提供） */
#include "hal_gpio.h"
#include "hal_i2c_master.h"
#include "hal_pmu.h"
#include "hal_display_dsi.h"
/* 本 SDK 是 FreeRTOS 版，没有 mtk_os.h（那是旧版 LinkIt ONE/7687 的 OS 抽象）。
 * 系统节拍直接用 FreeRTOS 的 tick API。 */
#include "FreeRTOS.h"
#include "task.h"

#include <string.h>                   /* memcpy（I2C 组合写用） */
#include "lvgl/lvgl.h"                /* lv_color_t 等类型 */
#include "apps/audio/w2_audio.h"      /* w2_audio_sink_t / w2_audio_init */

/* 由同目录其它桥接文件提供 */
extern void w2_gnss_port_init(void);
extern const w2_audio_sink_t *w2_audio_port_sink(void);

/* ============ GPIO ============ */
static w2_gpio_isr_cb_t g_gpio_cb = NULL;

void w2_gpio_init(void)
{
    hal_pinmux_set_function(HAL_GPIO_0, 0);   /* 按键 */
    hal_gpio_init(HAL_GPIO_0);
    hal_gpio_set_direction(HAL_GPIO_0, HAL_GPIO_DIRECTION_INPUT);
}

void w2_gpio_write(w2_gpio_id_t id, bool high)
{
    (void)id;
    hal_gpio_set_output(HAL_GPIO_0, high ? HAL_GPIO_DATA_HIGH : HAL_GPIO_DATA_LOW);
}

bool w2_gpio_read(w2_gpio_id_t id)
{
    hal_gpio_data_t data = HAL_GPIO_DATA_LOW;
    (void)id;
    /* SDK 版：hal_gpio_get_input() 是 (pin, &data) 两参数、返回状态码 */
    if (hal_gpio_get_input(HAL_GPIO_0, &data) != HAL_GPIO_STATUS_OK)
        return false;
    return data == HAL_GPIO_DATA_HIGH;
}

void w2_gpio_set_callback(w2_gpio_isr_cb_t cb)
{
    g_gpio_cb = cb;
}

/* ============ I2C ============ */
/* SDK 的 hal_i2c_master_init() 收的是 hal_i2c_config_t 结构体指针，
 * 速率枚举叫 HAL_I2C_FREQUENCY_400K（不是 HAL_I2C_SPEED_400K）。 */
static hal_i2c_config_t g_i2c_cfg = {
    .frequency = HAL_I2C_FREQUENCY_400K,
};

void w2_i2c_init(void)
{
    hal_i2c_master_init(HAL_I2C_MASTER_0, &g_i2c_cfg);
}

bool w2_i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len)
{
    /* 标准 I2C"写寄存器指针 → 重复起始 → 读数据"时序。
     * SDK 没有一步到位的 receive(reg,...) 接口，需拆成 send_polling + receive_polling；
     * 若 HAL_I2C_MASTER_FEATURE_SEND_TO_RECEIVE 打开，也可换成
     * hal_i2c_master_send_to_receive_polling() 保证原子性。 */
    if (hal_i2c_master_send_polling(HAL_I2C_MASTER_0, addr, &reg, 1) != HAL_I2C_STATUS_OK)
        return false;
    return hal_i2c_master_receive_polling(HAL_I2C_MASTER_0, addr, buf, len) == HAL_I2C_STATUS_OK;
}

bool w2_i2c_write(uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len)
{
    /* 组合写：寄存器地址 + 数据，拼成一帧发出（传感器寄存器写都是这个格式） */
    uint8_t tmp[33];
    if (len > (uint16_t)(sizeof(tmp) - 1)) return false;
    tmp[0] = reg;
    memcpy(&tmp[1], buf, len);
    return hal_i2c_master_send_polling(HAL_I2C_MASTER_0, addr, tmp, (uint32_t)len + 1)
           == HAL_I2C_STATUS_OK;
}

bool w2_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val)
{
    return w2_i2c_read(addr, reg, val, 1);
}

bool w2_i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val)
{
    return w2_i2c_write(addr, reg, &val, 1);
}

/* ============ PMU ============ */
/* 注意：本 SDK 的 hal_pmu.h 只提供 MT6385 的底层寄存器 API
 * （pmu_init_mt6385 / pmu_set_register_value_mt6385 …），没有"电量百分比"这种
 * 语义接口。电量要走 middleware/MTK/fuelgauge（预编译库 prebuilt/.../fuelgauge）。
 * TODO(真机)：接入 fuelgauge 后把下面两个函数换成真实读数。 */
void w2_pmu_init(void)
{
    /* 不在这里调 pmu_init_mt6385()：该函数由 SDK 的 BSP 启动流程负责，
     * 应用层重复调用会与 bootloader 的 PMU 配置冲突。 */
}

uint8_t w2_pmu_get_battery(void)
{
    return 100;   /* TODO(真机)：替换为 fuelgauge 读数 */
}

bool w2_pmu_is_charging(void)
{
    return false; /* TODO(真机)：读 MT6385 充电状态位 */
}

/* ============ 显示 ============ */
void w2_display_init(void)
{
    /* SSC（扩频）关掉，先求点亮；屏参/LCM 初始化序列需按 W2 实际屏型号再补 */
    hal_display_dsi_init(false);
    hal_display_dsi_power_on();
}

void w2_display_flush(lv_color_t *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    /* 本 SDK 没有 hal_display_dsi_flush()：写屏要走
     *   hal_display_lcd_config_roi() + hal_display_lcd_config_layer()
     *   + LCM 驱动的 blockwrite()。
     * TODO(真机)：接上 W2 的 LCM 驱动后在此提交 ROI/layer。
     * 现在留空实现，保证 LVGL 的 flush 回调链路能编译且不崩。 */
    (void)buf; (void)x; (void)y; (void)w; (void)h;
}

void w2_display_set_brightness(uint8_t pct)
{
    /* TODO(真机)：W2 背光走 PMU/GPIO PWM，需确认原理图上的背光使能脚 */
    (void)pct;
}

/* ============ 触摸 ============ */
void w2_touch_init(void)
{
    /* W2 触摸为 I2C 电容屏，完整驱动见 SDK hal_touch */
}

bool w2_touch_read(w2_touch_point_t *pt)
{
    (void)pt;
    return false;   /* 占位，待接 SDK 触摸驱动 */
}

/* ============ 系统 ============ */
uint32_t w2_hal_millis(void)
{
    /* portTICK_PERIOD_MS 通常为 1（configTICK_RATE_HZ = 1000），
     * 非 1 时也能正确换算成毫秒。 */
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

void w2_hal_delay_ms(uint32_t ms)
{
    vTaskDelay(pdMS_TO_TICKS(ms));
}

/* 板级外设初始化：由 main.c 通过弱符号 w2_port_init() 调用（仅真机构建存在本函数）。
 * 负责把 GNSS（NMEA/UART）与音频（A2DP sink）接入系统。 */
void w2_port_init(void)
{
    w2_gnss_port_init();
    w2_audio_init(w2_audio_port_sink());
}
