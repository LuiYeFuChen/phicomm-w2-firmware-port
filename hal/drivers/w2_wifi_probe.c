/* w2_wifi_probe.c — MT5931 WiFi SDIO 物理层探测（纯自研 C，不依赖官方驱动）
 *
 * 目标：用最少代码验证 MT2523(MSDC1) ↔ MT5931A 的 SDIO 硬件链路是否通。
 *       通了以后才有必要把 MT5931 的 nic/common/mgmt 驱动搬进来。
 *
 * 判定链（全部用 hal_sdio 现成 API，SDK 已证支持）：
 *   1) pinmux pin4-9 → mode2 (MC1_A_*)，即 MSDC1
 *   2) hal_sdio_init(PORT_1) —— 内部跑 CMD5→OCR→RCA→CCCR，成功即说明有卡应答
 *   3) hal_sdio_set_block_size(FUNC_1, 512)
 *   4) CMD52 读 function0 的 SDIO 卡识别区：
 *      - CCCR/SDIO 版本 @0x00 (期望 0x10~0x30)
 *      - SDIO Vendor ID 低/高 @0x100/0x101 (MTK = 0x70 0x02 → 0x0270)
 *      - SDIO Product Low/High @0x102/0x103
 *   5) CMD52 读 function1 的 MCR_WCIR @0x00 (MT5931 芯片 ID 低字节期望 0x31，
 *      完整 32 位读应为 0x00005931；这里逐字节读 4 字节组合)
 *
 * 电源：MT5931 电源/复位脚无定论，本模块默认不碰任何 GPIO（GPIO22 是传感器
 *       LDO，绝不可当 WiFi 电源）。若真机确认电源脚，用 -DW2_WIFI_PWR_GPIO=N。
 *
 * 触发：CDC 命令 "WIFI?" → send_wifi_probe() 打印结果。
 */
#include "hal_sdio.h"
#include "hal_gpio.h"   /* 内含 hal_pinmux_set_function 声明 + pinmux 枚举 */
#include "hal/drivers/w2_wifi_probe.h"

/* ---- WiFi 电源脚：默认 -1 不动；可用 -DW2_WIFI_PWR_GPIO=N 指定 ---- */
#ifndef W2_WIFI_PWR_GPIO
#define W2_WIFI_PWR_GPIO   (-1)
#endif

#define W2_WIFI_SDIO_PORT   HAL_SDIO_PORT_1
#define W2_WIFI_SDIO_FUNC   HAL_SDIO_FUNCTION_1

/* MSDC1 引脚：pin4=CK, pin5=CM0, pin6=DA0, pin7=DA1, pin8=DA2, pin9=DA3 */
static const hal_gpio_pin_t wifi_sdio_pins[6] = {
    HAL_GPIO_4, HAL_GPIO_5, HAL_GPIO_6,
    HAL_GPIO_7, HAL_GPIO_8, HAL_GPIO_9
};
#define W2_WIFI_PINMUX_MODE   2u   /* MC1_A_* = mode2（官方引脚表实证） */

/* 最近一次探测结果（供 CDC 打印） */
static w2_wifi_probe_t s_probe;

/* CMD52 读单字节：返回 true 成功，data 出参 */
static bool probe_cmd52_read(hal_sdio_function_id_t func, uint32_t addr, uint8_t *out)
{
    hal_sdio_command52_config_t c;
    c.direction        = HAL_SDIO_DIRECTION_READ;
    c.function         = func;
    c.read_after_write = false;
    c.stop             = false;
    c.address          = addr;
    c.data             = 0;
    if (hal_sdio_execute_command52(W2_WIFI_SDIO_PORT, &c) != HAL_SDIO_STATUS_OK) {
        return false;
    }
    *out = c.data;
    return true;
}

/* 逐字节读 32 位小端寄存器（MT5931 MCR 是 32 位、小端） */
static bool probe_mcr_read32(uint32_t addr, uint32_t *out)
{
    uint8_t b[4];
    int i;
    for (i = 0; i < 4; i++) {
        if (!probe_cmd52_read(W2_WIFI_SDIO_FUNC, addr + (uint32_t)i, &b[i])) {
            return false;
        }
    }
    *out = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
           ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return true;
}

const w2_wifi_probe_t *w2_wifi_probe_run(void)
{
    hal_sdio_config_t cfg;
    hal_sdio_status_t st;
    uint8_t v;
    uint32_t chipid;
    int i;

    /* 清零结果 */
    for (i = 0; i < (int)sizeof(s_probe.cccr_raw); i++) {
        s_probe.cccr_raw[i] = 0;
    }
    s_probe.vendor = 0;
    s_probe.product = 0;
    s_probe.chipid = 0;
    s_probe.card_detected = 0;
    s_probe.init_status = 0;
    s_probe.mcr_ok = 0;
    s_probe.chipid_ok = 0;

    /* 1) 电源脉冲（默认关闭） */
#if W2_WIFI_PWR_GPIO >= 0
    hal_gpio_set_output((hal_gpio_pin_t)W2_WIFI_PWR_GPIO, HAL_GPIO_DATA_LOW);
    hal_gpio_set_direction((hal_gpio_pin_t)W2_WIFI_PWR_GPIO, HAL_GPIO_DIRECTION_OUTPUT);
    for (volatile int d = 0; d < 20000; d++) { }
    hal_gpio_set_output((hal_gpio_pin_t)W2_WIFI_PWR_GPIO, HAL_GPIO_DATA_HIGH);
    for (volatile int d = 0; d < 20000; d++) { }
#endif

    /* 2) pinmux pin4-9 → mode2 */
    for (i = 0; i < 6; i++) {
        (void)hal_pinmux_set_function(wifi_sdio_pins[i], W2_WIFI_PINMUX_MODE);
    }

    /* 3) SDIO 总线初始化（内部完整跑 CMD5/OCR/RCA/CCCR） */
    cfg.bus_width = HAL_SDIO_BUS_WIDTH_4;
    cfg.clock     = 25000000u;
    st = hal_sdio_init(W2_WIFI_SDIO_PORT, &cfg);
    s_probe.init_status = (int)st;
    if (st != HAL_SDIO_STATUS_OK) {
        /* 初始化失败 = 没有卡应答或链路问题 */
        return &s_probe;
    }
    s_probe.card_detected = 1;

    /* 4) block size */
    (void)hal_sdio_set_block_size(W2_WIFI_SDIO_PORT, W2_WIFI_SDIO_FUNC, 512u);

    /* 5) 读 CCCR 前 4 字节（function0） */
    for (i = 0; i < 4; i++) {
        if (!probe_cmd52_read(HAL_SDIO_FUNCTION_0, (uint32_t)i, &v)) {
            s_probe.cccr_raw[i] = 0xFF;   /* 读失败标记 */
        } else {
            s_probe.cccr_raw[i] = v;
        }
    }
    /* 6) 读 SDIO Vendor ID @0x100/0x101, Product @0x102/0x103（function0） */
    if (probe_cmd52_read(HAL_SDIO_FUNCTION_0, 0x100u, &v)) {
        s_probe.vendor = v;
    }
    if (probe_cmd52_read(HAL_SDIO_FUNCTION_0, 0x101u, &v)) {
        s_probe.vendor |= ((uint16_t)v << 8);
    }
    if (probe_cmd52_read(HAL_SDIO_FUNCTION_0, 0x102u, &v)) {
        s_probe.product = v;
    }
    if (probe_cmd52_read(HAL_SDIO_FUNCTION_0, 0x103u, &v)) {
        s_probe.product |= ((uint16_t)v << 8);
    }

    /* 7) 读 MT5931 MCR_WCIR @0x00（function1），期望 0x00005931 */
    if (probe_mcr_read32(0x00u, &chipid)) {
        s_probe.mcr_ok = 1;
        s_probe.chipid = chipid;
        /* 芯片 ID 低 16 位 = 0x5931 即 MT5931 */
        if ((chipid & 0xFFFFu) == 0x5931u) {
            s_probe.chipid_ok = 1;
        }
    }

    return &s_probe;
}

const w2_wifi_probe_t *w2_wifi_probe_get(void)
{
    return &s_probe;
}
