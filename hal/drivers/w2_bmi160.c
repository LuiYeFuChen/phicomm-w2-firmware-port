/*
 * BMI160 六轴 IMU 驱动骨架
 *
 * 说明：完整寄存器读写/初始化序列可直接从 linkit_sdk 的
 *   driver/board/component/mems/ 目录（公开源码）取得，
 *   本文件给出接口 + 关键寄存器 + 数据换算，作为移植底座。
 */
#include "w2_sensor.h"
#include "w2_hal.h"

/* I2C 地址（BMI160 默认，SA0 拉高） */
#define BMI160_I2C_ADDR  0x69u

/* 关键寄存器 */
#define BMI160_CHIP_ID         0x00u   /* 应读出 0xD1 */
#define BMI160_CMD             0x7Eu   /* 命令寄存器 */
#define BMI160_ACC_CONF        0x40u
#define BMI160_GYR_CONF        0x42u
#define BMI160_ACC_RANGE       0x41u
#define BMI160_PMU_STATUS      0x03u
#define BMI160_DATA_BASE       0x12u   /* 数据起: 陀螺XYZ+加速XYZ, 12字节 LE */

#define BMI160_CMD_ACC_NORMAL  0x11u
#define BMI160_CMD_GYR_NORMAL  0x15u

static bool     g_inited = false;
static uint32_t g_steps  = 0;
static float    g_acc_scale;   /* LSB -> g */
static float    g_gyr_scale;   /* LSB -> deg/s */

bool w2_bmi160_init(void)
{
    uint8_t id = 0;
    if (!w2_i2c_read_reg(BMI160_I2C_ADDR, BMI160_CHIP_ID, &id)) return false;
    if (id != 0xD1) return false;   /* 芯片 ID 不符 */

    /* 量程：加速度 ±4g, 陀螺 ±2000dps */
    w2_i2c_write_reg(BMI160_I2C_ADDR, BMI160_ACC_RANGE, 0x05);
    g_acc_scale = 4.0f / 32768.0f;   /* ±4g / 2^15 */
    g_gyr_scale = 2000.0f / 32768.0f;/* ±2000dps / 2^15 */

    /* 配置并进入 normal 模式 */
    w2_i2c_write_reg(BMI160_I2C_ADDR, BMI160_ACC_CONF, 0x28);
    w2_i2c_write_reg(BMI160_I2C_ADDR, BMI160_GYR_CONF, 0x28);
    w2_i2c_write_reg(BMI160_I2C_ADDR, BMI160_CMD, BMI160_CMD_ACC_NORMAL);
    w2_hal_delay_ms(5);
    w2_i2c_write_reg(BMI160_I2C_ADDR, BMI160_CMD, BMI160_CMD_GYR_NORMAL);
    w2_hal_delay_ms(40);

    g_inited = true;
    return true;
}

bool w2_bmi160_read(w2_imu_data_t *out)
{
    if (!g_inited || !out) return false;

    uint8_t buf[12];
    if (!w2_i2c_read(BMI160_I2C_ADDR, BMI160_DATA_BASE, buf, 12)) return false;

    /* 顺序: GYR_X GYR_Y GYR_Z ACC_X ACC_Y ACC_Z, 各 2 字节 LE 有符号 */
    int16_t gx = (int16_t)((buf[1] << 8) | buf[0]);
    int16_t gy = (int16_t)((buf[3] << 8) | buf[2]);
    int16_t gz = (int16_t)((buf[5] << 8) | buf[4]);
    int16_t ax = (int16_t)((buf[7] << 8) | buf[6]);
    int16_t ay = (int16_t)((buf[9] << 8) | buf[8]);
    int16_t az = (int16_t)((buf[11] << 8) | buf[10]);

    out->gx = gx * g_gyr_scale;
    out->gy = gy * g_gyr_scale;
    out->gz = gz * g_gyr_scale;
    out->ax = ax * g_acc_scale;
    out->ay = ay * g_acc_scale;
    out->az = az * g_acc_scale;

    /* 简易计步：以加速度矢量和变化量累计（真实实现用 SDK 内置 pedometer） */
    /* 此处仅演示数据通路，步数由上层服务聚合。 */
    return true;
}

uint32_t w2_bmi160_get_steps(void)
{
    return g_steps;
}
