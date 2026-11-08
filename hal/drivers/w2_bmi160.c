/*
 * BMI160 六轴 IMU 驱动骨架
 *
 * 说明：完整寄存器读写/初始化序列可直接从 linkit_sdk 的
 *   driver/board/component/mems/ 目录（公开源码）取得，
 *   本文件给出接口 + 关键寄存器 + 数据换算，作为移植底座。
 */
#include "w2_sensor.h"
#include "w2_hal.h"

/* I2C 地址：BMI160 由 SA0 引脚决定，0x68(SA0=0) 或 0x69(SA0=1)。
 * 手上没有原理图，两个都试，谁能读出 0xD1 的芯片 ID 就用谁。 */
#define BMI160_ADDR_SA0_LOW   0x68u
#define BMI160_ADDR_SA0_HIGH  0x69u
#define BMI160_CHIP_ID_VALUE  0xD1u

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

/* 硬件计步器（寄存器名/位定义与 SDK bmi160.h 一致）：
 *   STEP_CNT_0/1 = 0x78/0x79  16 位步数输出（LE）
 *   STEP_CONF_1  = 0x7B       bit3 STEP_CNT_EN 置 1 使能计步
 * 前置：加速度计进 normal 模式（init 里 CMD_ACC_NORMAL + ACC_CONF 100Hz）。 */
#define BMI160_STEP_CNT_0      0x78u
#define BMI160_STEP_CONF_1     0x7Bu
#define BMI160_STEP_CNT_EN_MSK 0x08u

static bool     g_inited = false;
static uint32_t g_steps  = 0;
static uint16_t g_step_raw_last = 0;   /* 上次读到的 16 位原始计步（回绕检测） */
static float    g_acc_scale;   /* LSB -> g */
static float    g_gyr_scale;   /* LSB -> deg/s */
static uint8_t  g_addr   = 0;  /* 实际应答的 I2C 地址，0 = 没找到 */
static uint8_t  g_bus    = 0;  /* 实际所在的总线号 */
static uint8_t  g_chipid = 0;

uint8_t w2_bmi160_addr(void)   { return g_addr; }
uint8_t w2_bmi160_chipid(void) { return g_chipid; }
uint8_t w2_bmi160_bus(void)    { return g_bus; }

bool w2_bmi160_init(void)
{
    static const uint8_t cand[2] = { BMI160_ADDR_SA0_LOW, BMI160_ADDR_SA0_HIGH };
    static const uint8_t buses[2] = { 0u, 2u };   /* I2C0 / I2C2 */
    uint8_t id = 0;
    uint32_t i, b;

    g_inited = false;
    g_addr = 0;
    g_bus = 0;
    g_chipid = 0;

    /* 两条总线 × 两个地址全试一遍：没有原理图时这是唯一可靠的定位方式。
     * 记下最后读到的芯片 ID，即使不是 0xD1 也留在报告里，方便判断是
     * "地址错"还是"根本不是这颗芯片"。 */
    for (b = 0; b < 2u; b++) {
        for (i = 0; i < 2u; i++) {
            /* 先用软件时序确认这个地址真的会 ACK——HAL 的读不检查 ACK，
             * 对不存在的器件也会"成功"并读回 0x00，不能拿它当判据。 */
            if (!w2_i2c_ping_on(buses[b], cand[i])) {
                continue;
            }
            g_bus = buses[b];
            g_addr = cand[i];
            if (w2_i2c_read_reg_on(buses[b], cand[i], BMI160_CHIP_ID, &id)) {
                g_chipid = id;
                if (id == BMI160_CHIP_ID_VALUE) {
                    goto found;
                }
            }
        }
    }
    if (g_addr == 0u) {
        return false;   /* 两条总线两个地址都没有器件应答 */
    }
    /* 有人应答但 ID 不对：不是 BMI160，不要往下写配置 */
    return false;

found:
    /* 量程：加速度 ±4g, 陀螺 ±2000dps。所有配置写都走 _on 变体，
     * 明确打在器件所在总线（不依赖全局自动选路）。 */
    w2_i2c_write_reg_on(g_bus, g_addr, BMI160_ACC_RANGE, 0x05);
    g_acc_scale = 4.0f / 32768.0f;   /* ±4g / 2^15 */
    g_gyr_scale = 2000.0f / 32768.0f;/* ±2000dps / 2^15 */

    /* 配置并进入 normal 模式 */
    w2_i2c_write_reg_on(g_bus, g_addr, BMI160_ACC_CONF, 0x28);
    w2_i2c_write_reg_on(g_bus, g_addr, BMI160_GYR_CONF, 0x28);
    w2_i2c_write_reg_on(g_bus, g_addr, BMI160_CMD, BMI160_CMD_ACC_NORMAL);
    w2_hal_delay_ms(5);
    w2_i2c_write_reg_on(g_bus, g_addr, BMI160_CMD, BMI160_CMD_GYR_NORMAL);
    w2_hal_delay_ms(40);

    /* 使能硬件计步器（SDK bmi160.c：STEP_CONF_1(0x7B) 置 bit3）。
     * 步数输出在 STEP_CNT_0/1(0x78/79)，由 w2_bmi160_poll() 周期读。 */
    {
        uint8_t sc = 0;
        if (w2_i2c_read_reg_on(g_bus, g_addr, BMI160_STEP_CONF_1, &sc)) {
            w2_i2c_write_reg_on(g_bus, g_addr, BMI160_STEP_CONF_1,
                                (uint8_t)(sc | BMI160_STEP_CNT_EN_MSK));
        }
        g_step_raw_last = 0u;
        g_steps = 0u;
    }

    g_inited = true;
    return true;
}

bool w2_bmi160_read(w2_imu_data_t *out)
{
    uint8_t buf[12];

    if (!g_inited || g_addr == 0u || !out) return false;

    if (!w2_i2c_read_on(g_bus, g_addr, BMI160_DATA_BASE, buf, 12)) return false;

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

/* 每秒调用一次（主循环 1Hz）：读硬件 16 位步数计数器，处理回绕后累计。
 * 计数器是 16 位的，65536 步回绕一次；delta 用无符号减法自然处理回绕。 */
void w2_bmi160_poll(void)
{
    uint8_t buf[2];

    if (!g_inited || g_addr == 0u) return;
    if (!w2_i2c_read_on(g_bus, g_addr, BMI160_STEP_CNT_0, buf, 2)) return;

    {
        uint16_t raw  = (uint16_t)((buf[1] << 8) | buf[0]);
        uint16_t delta = (uint16_t)(raw - g_step_raw_last);
        /* 首次读数只记基线，不把开机前残留在寄存器里的步数算进来 */
        if (g_step_raw_last == 0u && g_steps == 0u) {
            delta = 0u;
        }
        g_steps        += delta;
        g_step_raw_last = raw;
    }
}

uint32_t w2_bmi160_get_steps(void)
{
    return g_steps;
}
