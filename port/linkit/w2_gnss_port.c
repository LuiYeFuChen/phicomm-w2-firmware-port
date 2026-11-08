/*
 * W2 GNSS 驱动 — 真机桥接层（linkit_sdk）
 *
 * 这里是唯一接触 SDK 串口/GPIO 的地方。W2 的 GNSS 由 MT2523 内置，
 * 经一路专用 UART 输出 NMEA，供电由一颗 GPIO 控制（具体引脚见 W2 HDK 原理图）。
 *
 * 注意：以下 SDK 符号来自 driver/chip/mt2523/inc/hal_uart.h 与 hal_gpio.h，
 * 编译时需 SDK_PATH 指向已拉取的 linkit_sdk。若你的 SDK 版本函数名略有差异，
 * 只改本文件即可，不影响上层 w2_gnss.c。
 */
#include "w2_gnss.h"

#include "hal_gpio.h"
#include "hal_uart.h"

/* ---- 板级定义（按 W2 HDK 原理图调整） ---- */
#define W2_GNSS_UART        HAL_UART_1
#define W2_GNSS_PWR_GPIO    HAL_GPIO_7     /* 示例：GNSS 模组电源使能脚 */

static int sdk_uart_read(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    (void)timeout_ms;
    /* 先用 get_available_receive_bytes() 查有多少字节可读，再只读这么多：
     * hal_uart_receive_polling() 是【阻塞】接口（要够 size 个字节才返回），
     * 直接无条件调用会把主循环卡死；先查后读就变成非阻塞。 */
    uint32_t avail = hal_uart_get_available_receive_bytes(W2_GNSS_UART);
    if (avail == 0) return 0;
    if (avail > (uint32_t)len) avail = (uint32_t)len;

    uint32_t n = hal_uart_receive_polling(W2_GNSS_UART, buf, avail);
    return (int)n;
}

static void sdk_power(bool on)
{
    hal_gpio_set_output(W2_GNSS_PWR_GPIO,
                        on ? HAL_GPIO_DATA_HIGH : HAL_GPIO_DATA_LOW);
}

void w2_gnss_port_init(void)
{
    /* MVP 默认关闭：当前板级配置用的是 HAL_UART_1 + GPIO_7，而官方 HDK 的
     * GNSS 实际在 HAL_UART_3（pin2/3）。开着会在开机对着一条没引出的 UART
     * 做 init，浪费时间且可能报错。需要 GNSS 时定义 W2_GNSS_ENABLE 再调。 */
#ifndef W2_GNSS_ENABLE
    return;
#endif

    hal_uart_config_t cfg = {
        .baudrate    = HAL_UART_BAUDRATE_9600,   /* 枚举值，不是裸数字 9600 */
        .word_length = HAL_UART_WORD_LENGTH_8,
        .stop_bit    = HAL_UART_STOP_BIT_1,
        .parity      = HAL_UART_PARITY_NONE,
    };
    hal_uart_init(W2_GNSS_UART, &cfg);
    hal_gpio_set_direction(W2_GNSS_PWR_GPIO, HAL_GPIO_DIRECTION_OUTPUT);
    w2_gnss_init(sdk_uart_read, sdk_power);
}
