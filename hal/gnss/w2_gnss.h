/*
 * W2 GNSS 驱动（可移植层，不依赖 SDK）
 *
 * 设计：本文件只做 NMEA 解析与定位状态管理，不碰任何硬件寄存器。
 * 具体字节从哪里来，由 port 层提供：
 *   - 真机：port/linkit/w2_gnss_port.c 用 SDK 的 hal_gpio(供电) + hal_uart(读 NMEA)
 *   - PC 仿真：port/sim/w2_gnss_sim.c 回放一段 canned NMEA
 * GNSS 中间件用开源方案替代（无需联发科 NDA）：
 *   NMEA 解析 = minmea（纯 C99 单文件）；驱动 = SDK 公开 GPIO/UART；
 *   PMTK/EPO 加速 = 开源工具（见 tools/epo/）。
 */
#ifndef W2_GNSS_H
#define W2_GNSS_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <math.h>

/* UART 读回调：往 buf 填最多 len 字节，返回实际读取字节数（0=超时/无数据）。
 * 由 port 层实现（SDK HAL 或仿真）。 */
typedef int (*w2_gnss_uart_read_t)(uint8_t *buf, size_t len, uint32_t timeout_ms);

/* 供电控制回调：true=上电，false=断电。由 port 层实现。 */
typedef void (*w2_gnss_power_t)(bool on);

typedef struct {
    bool    fix;          /* true = 有效定位 */
    float   latitude;     /* 十进制纬度，北纬为正 */
    float   longitude;    /* 十进制经度，东经为正 */
    float   altitude_m;   /* 海拔（米），未知为 NAN */
    uint8_t sats;         /* 跟踪到的卫星数 */
    int     fix_quality;  /* 0=无效, 1=GPS, 2=DGPS ... */
} w2_gnss_fix_t;

/* 用 UART 读取回调与供电回调初始化 GNSS 子系统 */
bool w2_gnss_init(w2_gnss_uart_read_t reader, w2_gnss_power_t power);

/* 上电/断电 GNSS 模块 */
void w2_gnss_power(bool on);

/* 喂入串口数据：内部做行装配，遇到完整 NMEA 行即解析。
 * 应在主循环或 UART 接收中断里周期性调用。返回本次获得的定位帧数。 */
int  w2_gnss_poll(void);

/* 获取最近一次定位结果 */
const w2_gnss_fix_t *w2_gnss_get_fix(void);

#endif /* W2_GNSS_H */
