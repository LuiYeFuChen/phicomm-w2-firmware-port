/*
 * W2 GNSS 驱动实现（可移植层）
 *
 * 仅依赖 minmea（NMEA 解析）与标准库。硬件无关。
 * 选用 GGA（海拔/卫星数/定位质量）与 RMC（时间/经纬度/有效性）两帧。
 */
#include "w2_gnss.h"
#include "minmea.h"

#include <string.h>
#include <math.h>

static w2_gnss_uart_read_t g_read  = NULL;
static w2_gnss_power_t     g_power = NULL;
static w2_gnss_fix_t       g_fix;
static char                g_line[MINMEA_MAX_SENTENCE_LENGTH + 16];
static size_t              g_line_len = 0;

bool w2_gnss_init(w2_gnss_uart_read_t reader, w2_gnss_power_t power)
{
    g_read  = reader;
    g_power = power;
    memset(&g_fix, 0, sizeof(g_fix));
    g_fix.latitude  = NAN;
    g_fix.longitude = NAN;
    g_fix.altitude_m = NAN;
    g_line_len = 0;
    if (g_power) g_power(true);   /* 上电 GNSS 模组 */
    return reader != NULL;
}

void w2_gnss_power(bool on)
{
    if (g_power) g_power(on);
}

static void feed_line(const char *line)
{
    enum minmea_sentence_id id = minmea_sentence_id(line, false);
    switch (id) {
    case MINMEA_SENTENCE_RMC: {
        struct minmea_sentence_rmc rmc;
        if (minmea_parse_rmc(&rmc, line)) {
            g_fix.fix       = rmc.valid;
            g_fix.latitude  = minmea_tocoord(&rmc.latitude);
            g_fix.longitude = minmea_tocoord(&rmc.longitude);
        }
        break;
    }
    case MINMEA_SENTENCE_GGA: {
        struct minmea_sentence_gga gga;
        if (minmea_parse_gga(&gga, line)) {
            g_fix.fix_quality = gga.fix_quality;
            g_fix.sats        = (uint8_t)gga.satellites_tracked;
            g_fix.altitude_m  = minmea_tofloat(&gga.altitude);
            if (gga.latitude.scale  != 0) g_fix.latitude  = minmea_tocoord(&gga.latitude);
            if (gga.longitude.scale != 0) g_fix.longitude = minmea_tocoord(&gga.longitude);
            g_fix.fix = gga.fix_quality > 0;
        }
        break;
    }
    default:
        break;   /* 其它帧（GSA/GSV/VTG…）本驱动暂不需要 */
    }
}

int w2_gnss_poll(void)
{
    if (!g_read) return 0;

    uint8_t buf[32];
    int n = g_read(buf, sizeof(buf), 10);
    int got = 0;

    for (int i = 0; i < n; i++) {
        char c = (char)buf[i];
        if (c == '\n' || c == '\r') {
            if (g_line_len > 0) {
                g_line[g_line_len] = '\0';
                feed_line(g_line);
                got++;
                g_line_len = 0;
            }
        } else if (g_line_len < sizeof(g_line) - 1) {
            g_line[g_line_len++] = c;
        }
    }
    return got;
}

const w2_gnss_fix_t *w2_gnss_get_fix(void)
{
    return &g_fix;
}
