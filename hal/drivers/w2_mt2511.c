/*
 * MT2511 心率 PPG 驱动骨架（联发科自家生物传感器）
 *
 * 完整寄存器定义见 SDK: driver/board/component/biosensor/mt2511/
 */
#include "w2_sensor.h"
#include "w2_hal.h"

#define MT2511_I2C_ADDR  0x36u   /* 示意地址，以 SDK 为准 */

static bool    g_measuring = false;
static uint8_t g_hr = 0;

bool w2_mt2511_init(void)
{
    uint8_t id = 0;

    /* 先确认真 ACK：HAL 的读对不存在的器件也返回成功（它不检查 ACK） */
    if (!w2_i2c_ping(MT2511_I2C_ADDR)) return false;
    if (!w2_i2c_read_reg(MT2511_I2C_ADDR, 0x00, &id)) return false;
    /* 初始化 LED 电流、采样率等（见 SDK） */
    return true;
}

bool w2_mt2511_start(void)
{
    /* 使能 PPG 采样 */
    g_measuring = true;
    return true;
}

bool w2_mt2511_stop(void)
{
    g_measuring = false;
    return true;
}

uint8_t w2_mt2511_get_hr(void)
{
    return g_hr;
}
