/*
 * W2 GNSS 驱动 — PC 仿真桥接层
 *
 * 回放一段 canned NMEA，使 PC 仿真器能演示“实时定位 + 表盘 GPS 指示”。
 * 不依赖任何硬件。
 */
#include "w2_gnss.h"

#include <string.h>

/* 注意：每条语句的 *XX 校验和必须正确，minmea 会校验（minmea_sentence_id
 * 第二参数为 false 时仍校验 checksum），校验不过就整句丢弃、永远拿不到定位。
 * 这里的值是对 "$" 与 "*" 之间的字符做逐字节 XOR 得出的。 */
static const char *k_nmea[] = {
    "$GPGGA,123519,3114.5600,N,12128.1200,E,1,08,0.9,545.4,M,46.9,M,,*4A",
    "$GPRMC,081836,A,3114.5600,N,12128.1200,E,000.0,360.0,130998,011.3,E*71",
    "$GPGGA,123520,3114.5700,N,12128.1300,E,1,09,0.8,546.1,M,46.9,M,,*46",
    "$GPRMC,081837,A,3114.5700,N,12128.1300,E,000.0,360.0,130998,011.3,E*70",
    NULL
};
static int    k_idx = 0;   /* 当前正在发送的语句下标 */
static size_t k_off = 0;   /* 该语句已经发出去的字节数 */

/*
 * 模拟 UART 字节流。
 *
 * 关键点：调用方的缓冲区只有 32 字节，而一条 NMEA 语句约 65 字节，所以要
 * 跨多次调用续传同一条语句的剩余部分；每发完一条就补一个 '\n' 结束该行。
 * 早期实现每次调用都从语句头重新拷贝并直接跳到下一条，会把语句切碎且丢尾，
 * 导致 w2_gnss.c 的行装配永远拼不出合法语句（表现为一直无定位）。
 */
static int sim_uart_read(uint8_t *buf, size_t len, uint32_t timeout_ms)
{
    (void)timeout_ms;
    if (k_nmea[k_idx] == NULL) { k_idx = 0; k_off = 0; }   /* 循环回放 */

    const char *s = k_nmea[k_idx];
    size_t n = strlen(s);
    size_t out = 0;

    while (out < len) {
        if (k_off < n) {
            buf[out++] = (uint8_t)s[k_off++];      /* 续传正文字节 */
        } else {
            buf[out++] = '\n';                     /* 语句结束，补换行 */
            k_idx++;
            k_off = 0;
            if (k_nmea[k_idx] == NULL) k_idx = 0;
            break;                                 /* 一次只交付一条语句 */
        }
    }
    return (int)out;
}

static void sim_power(bool on) { (void)on; }

void w2_gnss_sim_init(void)
{
    w2_gnss_init(sim_uart_read, sim_power);
}
