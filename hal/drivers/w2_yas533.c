/*
 * YAS533 磁力计驱动
 *
 * 【现状说明 —— 请先读】
 *   - I2C 地址与寄存器值仍是【占位】：YAS533 的 datasheet 未公开，寄存器表
 *     需要从传感器协处理器 cmh1000 的固件里反推（未完成）。所以本驱动目前
 *     只保证接口与调用链正确，真实读数需等寄存器表确认。
 *   - 校准参数来自官方固件 amg_cali/bias_data.bin（原厂 8 字校准结果），
 *     见 w2_oem_calib.h。但该文件里每个 float 的【单位与语义】尚未完全确认，
 *     因此应用校准被放在编译开关后面，默认关闭 —— 宁可不动，也不要算出一个
 *     看起来合理但实际错误的磁力值。
 */
#include "w2_sensor.h"
#include "w2_hal.h"
#include "w2_oem_calib.h"

/* I2C 地址（YAS533 常见 7bit 地址；待用 cmh1000 固件确认） */
#define YAS533_I2C_ADDR  0x2Eu

/* 关键寄存器（占位，待确认） */
#define YAS533_MEASURE_DATA  0x80u
#define YAS533_CAL_DATA      0x80u

/* 是否套用官方校准。
 * 置 1 前请先确认：① 原始计数 -> µT 的比例因子；② bias_data.bin 的单位。
 * 两者都未知时套用校准只会把误差"洗"得更难查。 */
#ifndef W2_MAG_USE_OEM_CALIB
#define W2_MAG_USE_OEM_CALIB 0
#endif

static bool g_inited = false;

bool w2_yas533_init(void)
{
    uint8_t v = 0;

    /* 先确认真 ACK：HAL 的读对不存在的器件也返回成功（它不检查 ACK） */
    if (!w2_i2c_ping(YAS533_I2C_ADDR)) return false;
    if (!w2_i2c_read_reg(YAS533_I2C_ADDR, YAS533_CAL_DATA, &v)) return false;
    g_inited = true;
    return true;
}

bool w2_yas533_read(w2_mag_data_t *out)
{
    if (!g_inited || !out) return false;

    uint8_t buf[6];
    if (!w2_i2c_read(YAS533_I2C_ADDR, YAS533_MEASURE_DATA, buf, 6)) return false;

    /* TODO(真机)：YAS533 输出为 16bit，字节序与满量程（LSB/uT）待确认。
     * 这里按小端 int16 解释，并暂以 1 LSB = 1 单位输出（尚未换算成 µT）。 */
    int16_t rx = (int16_t)((uint16_t)buf[0] | ((uint16_t)buf[1] << 8));
    int16_t ry = (int16_t)((uint16_t)buf[2] | ((uint16_t)buf[3] << 8));
    int16_t rz = (int16_t)((uint16_t)buf[4] | ((uint16_t)buf[5] << 8));

    float mx = (float)rx;
    float my = (float)ry;
    float mz = (float)rz;

#if W2_MAG_USE_OEM_CALIB
    /* 扣掉原厂标定的硬铁偏移（前提：mx/my/mz 已经是 µT，见上面的 TODO） */
    mx -= W2_MAG_BIAS_A_X;
    my -= W2_MAG_BIAS_A_Y;
    mz -= W2_MAG_BIAS_A_Z;
#endif

    out->mx = mx;
    out->my = my;
    out->mz = mz;
    return true;
}

/* 官方标定参考场强（µT）。可用于判断当前读数是否离谱，或做归一化/航向解算。
 * 来源：amg_cali/bias_data.bin 偏移 0xEC。 */
float w2_yas533_oem_field_ut(void)
{
    return W2_MAG_FIELD_UT;
}
