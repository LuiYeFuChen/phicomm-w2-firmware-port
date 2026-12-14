/* ==================================================================
 * USB CDC 串口命令通道（无 RTOS，轮询式）
 *
 * 目的：PC 端发一条命令就能让设备自己操作，从而自动完成
 *       刷机 / 软复位 / 读状态 / 设时间，不再需要人工反复拔插 USB。
 *
 * 两条独立的触发路径：
 *
 *  A. DTR 脉冲（控制线，不需改 SDK）
 *     官方 usb_cdc_demo 的 USB_Acm_Ep0_Command() 把 CDC 的
 *     SET_CONTROL_LINE_STATE 请求值存进 g_UsbACM.line_state
 *     （usbacm_drv.c:461-463），DTR 是 bit0。PC 端 pyserial 设置
 *     ser.dtr 会触发这个请求，固件轮询读取，完全不必改 SDK。
 *     规则：必须观测到「DTR 高 >= 600ms 然后变低」的完整脉冲才动作，
 *          避免驱动枚举 / 普通开关串口误触发。
 *     动作：软件复位回应用态（hal_wdt_software_reset）。
 *
 *  B. CDC 数据命令（在 USB_Acm_BulkOut_Hdr 里挂了一行钩子 w2_cdc_on_rx）
 *     显式字符串命令，最明确、不会误触发：
 *       "BROM"  -> 拉低 GPIO_B2(=GPIO20) 并软件复位 -> 强制进 BootROM 下载模式
 *                  （稳定等待 coda，不会 7~15s 后跳走）。这是自主刷机入口。
 *       "RESET" -> 软件复位回应用态（同 DTR 脉冲）
 *       "REPORT"-> 回一行状态（uptime / 启动次数等）
 *       "BATT?" -> 回电量（mV / 百分比 / 是否充电）
 *       "TIME?" -> 回当前 RTC（YYYY-MM-DD HH:MM:SS W<星期>）
 *       "TIME=YYYY-MM-DD HH:MM:SS" -> 设置 RTC
 *       "STAT?" -> 回运行期读数（uptime / flush ms / flushmax / LVGL 剩余堆）
 *       "HUB?"  -> hub SPI3 通道诊断（spi init / 存活探测 / 邮箱与启动寄存器）
 *       "HUBDL" -> hub 固件下载（dram+iram 块写回读校验，同步阻塞约 1~2 秒）
 *       "HUBT3" -> hub T3 邮箱链路（下发 0x1090 查询 + 收包 CRC + 原始包快照）
 *       "WIFI?" -> WiFi SDIO 物理层探测（MSDC1 初始化 + 读 MT5931 芯片ID）
 *     普通数据（非命令）原样回显，保持 CDC 调试通道可用。
 *
 * 关于「强制进 BROM」：MT2523 的 BootROM 是 mask ROM，上电瞬间若看到
 *   GPIO_B2 为低（strap）就进下载模式。运行中的固件先把 GPIO20 配成普通
 *   GPIO 并输出低，再触发 WDT 复位，复位后 BROM 即进入下载模式，PC 端
 *   预先挂好的刷机 watcher 自动抓。详见 docs/U盘模式与刷写通道.md。
 *   依据：GPIO_B2 = HAL_GPIO_20（datasheet Table 6.4-1 + SDK 枚举双重印证）。
 *
 * 关于 printf 输出：_write()（newlib 系统调用）会把 printf 内容交给
 *   w2_cdc_write()，存入非缓存累加缓冲，由 w2_usb_cmd_poll() 每轮主循环
 *   经 CDC 批量端点发出，从而 PC 端能从 USB 串口读到固件日志。
 * ================================================================== */
#include "usbacm_drv.h"
#include "hal_wdt.h"
#include "hal_gpio.h"   /* 内含 hal_pinmux_define.h 与 hal_pinmux_set_function 声明 */
#include "memory_attribute.h"  /* ATTR_RWDATA_IN_NONCACHED_RAM：CDC 发送缓冲必须非缓存 */
#include <stdio.h>      /* printf / setvbuf：LOG 命令与开机日志经 CDC 发出 */
#include "hal/w2_hal.h"  /* w2_datetime_t / w2_time_get/set / w2_pmu_get_battery* / w2_pmu_is_charging */
#include "hal/drivers/w2_hub.h"     /* w2_hub_*：SPI3 通道 / hub 探测 / 固件下载 */
#include "hal/drivers/w2_charger.h" /* w2_charger_*：充电管理诊断寄存器读回 */
#include "hal/drivers/w2_wifi_probe.h" /* w2_wifi_probe_*：MT5931 SDIO 物理层探测 */

/* USB 栈里的全局结构体（usbacm_drv.c:48，非 static） */
extern UsbAcm_Struct g_UsbACM;

/* 运行期读数由 main.c 提供（g_lv_flush_ms 等是 main.c 的静态量，这里只声明） */
extern uint32_t w2_stat_flush_ms(void);
extern uint32_t w2_stat_flush_ms_max(void);
extern uint32_t w2_stat_lv_free(void);
extern uint32_t w2_stat_sleeping(void);   /* 熄屏态（W2_SLEEP_ENABLE 未开恒 0） */
extern uint32_t w2_stat_lowbatt(void);    /* 低电静置充电模式（W2_LOWBATT_GUARD） */

/* 传感器状态（w2_bmi160.c 提供，SENS? 命令用） */
extern uint8_t  w2_bmi160_addr(void);
extern uint8_t  w2_bmi160_chipid(void);
extern uint8_t  w2_bmi160_bus(void);
extern uint32_t w2_bmi160_get_steps(void);
/* 开机 I2C 普查结果（w2_port_linkit.c 提供） */
extern const char *w2_i2c_scan_str(uint8_t bus);

#define W2_CMD_DTR_BIT       0x01u
#define W2_CMD_DTR_HOLD_MS   600u    /* DTR 高电平最短持续时间 */

/* GPIO_B2 = HAL_GPIO_20，拉低即触发 BootROM 下载模式 */
#define W2_BROM_GPIO         HAL_GPIO_20
#define W2_BROM_GPIO_FUNC    HAL_GPIO_20_GPIO20

extern uint32_t w2_hal_millis(void);

/* ---- DTR 脉冲检测状态 ---- */
static uint8_t  s_prev;
static uint32_t s_rise_ms;
static uint8_t  s_high_enough;

/* ---- CDC 数据命令标志（ISR 置位，主循环消费）---- */
static volatile uint8_t s_cmd_brom;
static volatile uint8_t s_cmd_reset;
static volatile uint8_t s_cmd_report;
static volatile uint8_t s_cmd_batt;
static volatile uint8_t s_cmd_time_q;
static volatile uint8_t s_cmd_time_set;
static volatile uint8_t s_cmd_stat;
static volatile uint8_t s_cmd_sens;
static volatile uint8_t s_cmd_scan;
static volatile uint8_t s_cmd_log;
static volatile uint8_t s_cmd_hub;      /* HUB?  —— SPI3 通道 + hub 存活探测 */
static volatile uint8_t s_cmd_hubdl;    /* HUBDL —— hub 固件下载（同步阻塞） */
static volatile uint8_t s_cmd_hubt3;    /* HUBT3 —— hub T3 邮箱链路（下发查询+收包快照） */
static volatile uint8_t s_cmd_wifi;     /* WIFI? —— MT5931 SDIO 物理层探测 */
static char            s_time_arg[32];   /* "TIME=" 之后的参数字串 */

/* ---- printf / 命令输出累加缓冲（非缓存，USB DMA 直接读）----
 * 所有发送（命令响应、printf 日志）都先追加到 s_tx；主循环每轮只调一次
 * w2_cdc_flush() 做唯一一次 DMA。这样一次 poll 内无论产生多少条输出（如
 * LOG 的 printf + OK），都合并成一次 TX DMA，不会在同端点连起两次 DMA 互相冲掉
 * （那正是 LOG 命令返回乱码的根因）。沿用官方 demo 的 stop+start DMA 机制。 */
/* TX 累加缓冲：开机 I2C 普查在主循环起来前连续打印约 350 字节，256 会截断；
 * 640 连 SENS? 的多段响应也能整批放下。 */
#define W2_CDC_TX_SZ 640u
ATTR_RWDATA_IN_NONCACHED_RAM static uint8_t s_tx[W2_CDC_TX_SZ];
static volatile uint16_t s_tx_len;   /* 已累加长度 */

/* 必须是外部链接（非 static）：w2_syscalls.c 的 _write() 也调它，需要跨文件可见。 */
void w2_cdc_write(const char *s, int len);

/* ------------------------------------------------------------------
 * 数字 / 字符串拼接到行缓冲（避免引入 snprintf）
 * ------------------------------------------------------------------ */
static void put_u32(char *b, uint32_t *i, uint32_t v)
{
    if (v == 0u) { b[(*i)++] = '0'; return; }
    char t[12]; int n = 0;
    while (v) { t[n++] = (char)('0' + (v % 10u)); v /= 10u; }
    while (n)  { b[(*i)++] = t[--n]; }
}
static void put_u2(char *b, uint32_t *i, uint32_t v)
{
    b[(*i)++] = (char)('0' + (v / 10u));
    b[(*i)++] = (char)('0' + (v % 10u));
}
static void put_str(char *b, uint32_t *i, const char *s)
{
    while (*s) { b[(*i)++] = *s++; }
}
/* 两位十六进制（0x00~0xFF），SENS? 打印地址/芯片 ID 用 */
static void put_u32_hex(char *b, uint32_t *i, uint32_t v)
{
    static const char hexdig[16] = "0123456789ABCDEF";
    b[(*i)++] = hexdig[(v >> 4) & 0x0Fu];
    b[(*i)++] = hexdig[v & 0x0Fu];
}
/* 8 位十六进制，HUB? 打印 hub 寄存器原值用 */
static void put_u32_hex8(char *b, uint32_t *i, uint32_t v)
{
    put_u32_hex(b, i, v >> 24);
    put_u32_hex(b, i, v >> 16);
    put_u32_hex(b, i, v >> 8);
    put_u32_hex(b, i, v);
}
/* 带符号 32 位十进制（HUBDL/HUB? 打印 hal 返回码，负数常见） */
static void put_i32(char *b, uint32_t *i, int32_t v)
{
    uint32_t mag;

    if (v < 0) {
        b[(*i)++] = '-';
        mag = (uint32_t)(-(int64_t)v);
    } else {
        mag = (uint32_t)v;
    }
    put_u32(b, i, mag);
}

/* ------------------------------------------------------------------
 * 通过 CDC 批量端点发一行（主循环上下文）
 * 统一走累加缓冲：w2_cdc_write 入队，w2_cdc_flush() 在主循环里做唯一一次 DMA。
 * 这样无论一次 poll 里要回多少条响应（如 LOG 的 printf + OK），都只产生
 * 一次 TX DMA，不会在同端点连起两次 DMA 互相冲掉。
 * ------------------------------------------------------------------ */
static void w2_cdc_send(const char *s)
{
    uint32_t len = 0;
    while (s[len]) {
        len++;
    }
    w2_cdc_write(s, (int)len);
}

/* printf -> CDC：把数据塞进累加缓冲；真正发出在主循环 w2_cdc_flush()。
 * 在 USB 还没起来（txpipe 为空）之前调用也安全：数据留在缓冲里，
 * 等 USB 就绪后下一轮 flush 自然发出（所以能看到开机早期日志）。 */
void w2_cdc_write(const char *s, int len)
{
    for (int i = 0; i < len; i++) {
        if (s_tx_len >= W2_CDC_TX_SZ) {
            break;   /* 满了，丢弃（调试日志允许丢） */
        }
        s_tx[s_tx_len++] = (uint8_t)s[i];
    }
}

/* 主循环每轮调用：把累加缓冲做一次 DMA 发出（沿用官方 demo 的 stop+start 机制）。
 * 一个 poll 只起一次 TX DMA，即使上轮 DMA 尚未完成，stop 会先中止它再以新数据
 * 重启，避免同端点两次 DMA 叠加产生乱码。USB 未就绪时数据留在 s_tx，下轮再发。 */
static void w2_cdc_flush(void)
{
    if (s_tx_len == 0u) {
        return;
    }
    if (g_UsbACM.txpipe == NULL) {
        return;   /* USB 未就绪：数据留在 s_tx，等就绪后下一轮发出 */
    }
    hal_usb_stop_dma_channel(g_UsbACM.txpipe->byEP, HAL_USB_EP_DIRECTION_TX);
    hal_usb_start_dma_channel(g_UsbACM.txpipe->byEP, HAL_USB_EP_DIRECTION_TX,
                             HAL_USB_EP_TRANSFER_BULK, s_tx, s_tx_len,
                             NULL, KAL_TRUE, HAL_USB_DMA1_TYPE);
    s_tx_len = 0u;
}

/* ------------------------------------------------------------------
 * 强制进 BootROM 下载模式：GPIO_B2 拉低 + WDT 复位
 * ------------------------------------------------------------------ */
static void w2_enter_brom(void)
{
    hal_gpio_init(W2_BROM_GPIO);
    hal_pinmux_set_function(W2_BROM_GPIO, W2_BROM_GPIO_FUNC);  /* 功能 0 = 普通 GPIO */
    hal_gpio_set_output(W2_BROM_GPIO, HAL_GPIO_DATA_LOW);
    hal_wdt_software_reset();
    /* 不会返回 */
}

/* ------------------------------------------------------------------
 * 解析 "YYYY-MM-DD HH:MM:SS" 为 w2_datetime_t（同时算出星期）。
 * 返回 1 成功，0 格式不对。
 * ------------------------------------------------------------------ */
static uint8_t dig2(const char *p)
{
    return (uint8_t)(((uint8_t)(p[0] - '0') * 10u) + (uint8_t)(p[1] - '0'));
}
static uint16_t dig4(const char *p)
{
    return (uint16_t)(dig2(p) * 100u + dig2(p + 2));
}
/* 返回 0=周日 … 6=周六（与 w2_datetime_t 约定一致） */
static uint8_t day_of_week(uint16_t y, uint8_t m, uint8_t d)
{
    static const uint8_t t[12] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    if (m < 3) { y--; }
    return (uint8_t)((y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7u);
}
static uint8_t parse_time_arg(const char *s, w2_datetime_t *t)
{
    /* 至少需要 19 个字符：YYYY-MM-DD HH:MM:SS */
    const char *p = s;
    uint8_t have = 0;
    while (*p && have < 19) { p++; have++; }
    if (have < 19) {
        return 0u;
    }
    t->year   = dig4(s + 0);
    t->month  = dig2(s + 5);
    t->day    = dig2(s + 8);
    t->hour   = dig2(s + 11);
    t->minute = dig2(s + 14);
    t->second = dig2(s + 17);
    t->weekday = day_of_week(t->year, t->month, t->day);
    return 1u;
}

/* ------------------------------------------------------------------
 * CDC 接收钩子：在 USB_Acm_BulkOut_Hdr() 里被调用（ISR/HISR 上下文）。
 * 返回 1 表示命令已处理（调用方不再回显），返回 0 表示普通数据（回显）。
 * 这里只置标志 / 拷贝参数，不做事，避免在中断里做 GPIO / 复位等重操作。
 * ------------------------------------------------------------------ */
uint8_t w2_cdc_on_rx(const uint8_t *buf, uint32_t len)
{
    if (len < 3u) {
        return 0u;
    }
    /* 比较前缀，忽略大小写。命令长度不一：BROM(4)/RESET(5)/REPORT(6)/
     * BATT?(5)/STAT?(5)/TIME?(5)/TIME=(5) 取前 4 字符即可区分；但 LOG 只有 3
     * 字母、RESET 前 4 是 RESE，必须单独处理，否则会被当普通数据回显。 */
    uint8_t a = (uint8_t)(buf[0] | 0x20u);
    uint8_t b = (uint8_t)(buf[1] | 0x20u);
    uint8_t c = (uint8_t)(buf[2] | 0x20u);
    uint8_t d = (uint8_t)((len >= 4u) ? (buf[3] | 0x20u) : 0u);
    uint8_t e = (uint8_t)((len >= 5u) ? (buf[4] | 0x20u) : 0u);

    if (a == 'b' && b == 'r' && c == 'o' && d == 'm') { s_cmd_brom  = 1u; return 1u; }
    /* RESET 是 5 字母：前缀 RESE + 第 5 字符 T */
    if (a == 'r' && b == 'e' && c == 's' && d == 'e' && e == 't') { s_cmd_reset = 1u; return 1u; }
    if (a == 'r' && b == 'e' && c == 'p' && d == 'o') { s_cmd_report = 1u; return 1u; }
    if (a == 'b' && b == 'a' && c == 't' && d == 't') { s_cmd_batt  = 1u; return 1u; }
    if (a == 's' && b == 't' && c == 'a' && d == 't') { s_cmd_stat  = 1u; return 1u; }
    /* SENS?：传感器状态（BMI160 是否应答 + 步数） */
    if (a == 's' && b == 'e' && c == 'n' && d == 's') { s_cmd_sens  = 1u; return 1u; }
    /* SCAN?：全总线位 bang 扫描，列出所有真 ACK 的器件地址 */
    if (a == 's' && b == 'c' && c == 'a' && d == 'n') { s_cmd_scan  = 1u; return 1u; }
    /* HUB?  / HUBDL：hub SPI3 通道诊断 / hub 固件下载。
     * 两个命令前 3 字母同为 "hub"，用第 4 字符区分（'?' vs 'd'）；
     * 其余 hub 开头的输入当普通数据回显。 */
    if (a == 'h' && b == 'u' && c == 'b') {
        if (d == '?') { s_cmd_hub   = 1u; return 1u; }
        if (d == 'd') { s_cmd_hubdl = 1u; return 1u; }
        if (d == 't') { s_cmd_hubt3 = 1u; return 1u; }  /* HUBT3：第5字符任意 */
        return 0u;
    }
    /* WIFI?：MT5931 SDIO 物理层探测（前4字母 wifi） */
    if (a == 'w' && b == 'i' && c == 'f' && d == 'i') { s_cmd_wifi = 1u; return 1u; }
    /* LOG 是 3 字母：其后须为 \r / \n / 结尾，否则当普通数据回显 */
    if (a == 'l' && b == 'o' && c == 'g' && (len == 3u || buf[3] == '\r' || buf[3] == '\n')) { s_cmd_log = 1u; return 1u; }

    if (a == 't' && b == 'i' && c == 'm' && d == 'e') {
        if (len >= 5u && buf[4] == '?') { s_cmd_time_q = 1u; return 1u; }
        if (len >= 5u && buf[4] == '=') {
            /* 拷贝 "TIME=" 之后的参数（去结尾 \r \n） */
            uint32_t i = 5u, n = 0u;
            while (i < len && n < (sizeof(s_time_arg) - 1u)) {
                char ch = (char)buf[i++];
                if (ch == '\r' || ch == '\n' || ch == '\0') { break; }
                s_time_arg[n++] = ch;
            }
            s_time_arg[n] = '\0';
            s_cmd_time_set = 1u;
            return 1u;
        }
        return 0u;   /* 以 "time" 开头但不是 time?/time=，当普通数据回显 */
    }
    return 0u;   /* 普通数据，调用方回显 */
}

/* ------------------------------------------------------------------
 * 命令响应发送（主循环上下文）
 * ------------------------------------------------------------------ */
static void send_report(void)
{
    uint32_t up = w2_hal_millis();
    char line[96]; uint32_t i = 0;
    put_str(line, &i, "W2 UP=");
    put_u32(line, &i, up);
    put_str(line, &i, "\r\n");
    line[i] = '\0';
    w2_cdc_send(line);
    /* 开机 I2C 普查结果跟着 REPORT 一起走：boot 期的 printf 在 USB 枚举
     * 完成前就被 DMA 冲掉，主机永远收不到；REPORT 按需生成、永远新鲜。 */
    {
        char cbuf[384]; uint32_t j = 0;
        put_str(cbuf, &j, "HW0[");
        put_str(cbuf, &j, w2_i2c_hwscan_str(0u));
        put_str(cbuf, &j, "]\r\nHW2[");
        put_str(cbuf, &j, w2_i2c_hwscan_str(2u));
        put_str(cbuf, &j, "]\r\nPAD0[");
        put_str(cbuf, &j, w2_i2c_pad_str(0u));
        put_str(cbuf, &j, "]\r\nPAD2[");
        put_str(cbuf, &j, w2_i2c_pad_str(2u));
        put_str(cbuf, &j, "]\r\nPULL0[");
        put_str(cbuf, &j, w2_i2c_pull_str(0u));
        put_str(cbuf, &j, "]\r\nPULL2[");
        put_str(cbuf, &j, w2_i2c_pull_str(2u));
        put_str(cbuf, &j, "]\r\nPWR[");
        put_str(cbuf, &j, w2_i2c_pwr_str());
        put_str(cbuf, &j, "]\r\n");
        cbuf[j] = '\0';
        w2_cdc_send(cbuf);
    }
}

static void send_batt(void)
{
    int32_t mv = w2_pmu_get_battery_mv();
    uint8_t pct = w2_pmu_get_battery();
    uint8_t chg = w2_pmu_is_charging() ? 1u : 0u;
    /* 行缓冲 256（硬约束 ≥256）：第二行是充电寄存器读回（真机对照
     * docs/官方充电配置逆向.md §1：充电时 0x8B 低 4 位=0x8 即 364mA
     * 档、0x8A 低 6 位=0x1A 即 CV≈4.35V、0x87 bit4=1 使能）。 */
    char line[256]; uint32_t i = 0;
    const w2_charger_regs_t *cr = w2_charger_regs();

    put_str(line, &i, "BATT mV=");
    put_u32(line, &i, (uint32_t)(mv < 0 ? 0u : (uint32_t)mv));
    put_str(line, &i, " pct=");
    put_u32(line, &i, (uint32_t)pct);
    put_str(line, &i, " chg=");
    put_u32(line, &i, (uint32_t)chg);
    put_str(line, &i, "\r\n");

    /* 充电寄存器原值（PMU 0x87/0x89/0x8A/0x8B 低 8 位） */
    put_str(line, &i, "CHR 87=");
    put_u32_hex(line, &i, cr->reg87);
    put_str(line, &i, " 89=");
    put_u32_hex(line, &i, cr->reg89);
    put_str(line, &i, " 8A=");
    put_u32_hex(line, &i, cr->reg8a);
    put_str(line, &i, " 8B=");
    put_u32_hex(line, &i, cr->reg8b);
    put_str(line, &i, "\r\n");

    line[i] = '\0';
    w2_cdc_send(line);
}

static void send_time(void)
{
    w2_datetime_t t;
    char line[40]; uint32_t i = 0;
    if (!w2_time_get(&t)) {
        w2_cdc_send("TIME ?\r\n");
        return;
    }
    put_str(line, &i, "TIME ");
    put_u32(line, &i, (uint32_t)t.year);
    put_str(line, &i, "-"); put_u2(line, &i, t.month);
    put_str(line, &i, "-"); put_u2(line, &i, t.day);
    put_str(line, &i, " "); put_u2(line, &i, t.hour);
    put_str(line, &i, ":"); put_u2(line, &i, t.minute);
    put_str(line, &i, ":"); put_u2(line, &i, t.second);
    put_str(line, &i, " W"); put_u32(line, &i, (uint32_t)t.weekday);
    put_str(line, &i, "\r\n");
    line[i] = '\0';
    w2_cdc_send(line);
}

static void do_time_set(void)
{
    w2_datetime_t t;
    if (parse_time_arg(s_time_arg, &t) && w2_time_set(&t)) {
        w2_cdc_send("OK\r\n");
    } else {
        w2_cdc_send("ERR\r\n");
    }
}

static void send_stat(void)
{
    /* 行缓冲 256（硬约束 ≥256）：低电静置模式靠这一行判断设备状态，
     * lowbatt 字段是主判据，别让它被缓冲截断。 */
    char line[256]; uint32_t i = 0;
    put_str(line, &i, "STAT up=");
    put_u32(line, &i, w2_hal_millis());
    put_str(line, &i, " flush=");
    put_u32(line, &i, w2_stat_flush_ms());
    put_str(line, &i, " flushmax=");
    put_u32(line, &i, w2_stat_flush_ms_max());
    put_str(line, &i, " lvfree=");
    put_u32(line, &i, w2_stat_lv_free());
    put_str(line, &i, " slp=");
    put_u32(line, &i, w2_stat_sleeping());
    put_str(line, &i, " lowbatt=");
    put_u32(line, &i, w2_stat_lowbatt());
    /* 触摸诊断：bus=0/2（0xFF=没探到 IT7258）、probe=应答器件数、
     * tprd/tpfl=polling 读成功/失败次数。真机据此判断触摸芯片是否在位。 */
    put_str(line, &i, " tpbus=");
    put_u32(line, &i, w2_touch_bus());
    put_str(line, &i, " tpprobe=");
    put_u32(line, &i, w2_touch_probe_count());
    put_str(line, &i, " tprd=");
    put_u32(line, &i, w2_touch_read_count());
    put_str(line, &i, " tpfl=");
    put_u32(line, &i, w2_touch_fail_count());
    put_str(line, &i, "\r\n");
    line[i] = '\0';
    w2_cdc_send(line);
}

static void send_sens(void)
{
    /* 行缓冲放大：IMU 状态 + SCAN0/SCAN2 + HW0/HW2 + PAD0/PAD2 全部拼在
     * 一行里发。此前 224 字节被这七段（约 300+ 字节）溢出——栈被砸、设备
     * 崩溃、CDC 失联，表现为"一发 SENS? 就没然后了"。 */
    char line[512]; uint32_t i = 0;
    uint8_t addr = w2_bmi160_addr();

    if (addr == 0u) {
        put_str(line, &i, "IMU none steps=");
        put_u32(line, &i, w2_bmi160_get_steps());
    } else {
        put_str(line, &i, "IMU bus=");
        put_u32(line, &i, w2_bmi160_bus());
        put_str(line, &i, " addr=0x");
        if (addr < 0x10u) { put_str(line, &i, "0"); }
        put_u32_hex(line, &i, addr);
        put_str(line, &i, " id=0x");
        {
            uint8_t id = w2_bmi160_chipid();
            if (id < 0x10u) { put_str(line, &i, "0"); }
            put_u32_hex(line, &i, id);
        }
        put_str(line, &i, " steps=");
        put_u32(line, &i, w2_bmi160_get_steps());
    }
    put_str(line, &i, "\r\nSCAN0[");
    put_str(line, &i, w2_i2c_scan_str(0u));
    put_str(line, &i, " ]\r\nSCAN2[");
    put_str(line, &i, w2_i2c_scan_str(2u));
    put_str(line, &i, " ]\r\nHW0[");
    put_str(line, &i, w2_i2c_hwscan_str(0u));
    put_str(line, &i, " ]\r\nHW2[");
    put_str(line, &i, w2_i2c_hwscan_str(2u));
    put_str(line, &i, " ]\r\nPAD0[");
    put_str(line, &i, w2_i2c_pad_str(0u));
    put_str(line, &i, " ]\r\nPAD2[");
    put_str(line, &i, w2_i2c_pad_str(2u));
    put_str(line, &i, " ]\r\n");
    line[i] = '\0';
    w2_cdc_send(line);
}

/* SCAN?：逐条总线跑软件位 bang 扫描（真读 ACK 位，HAL 读不算数）。
 * 位图语义见 w2_i2c_bb_scan()：bitmap[(addr-0x08)>>5] 的 (addr-0x08)&31 位。
 * 总线数与 w2_port_linkit.c 的 W2_I2C_BUS_MAX(3) 保持一致。 */
static void send_scan(void)
{
    char line[128]; uint32_t i;
    uint32_t bm[4];
    uint8_t  bus;

    for (bus = 0; bus < 3u; bus++) {
        uint32_t n = w2_i2c_bb_scan(bus, bm, 4u);
        i = 0;
        put_str(line, &i, "BUS");
        put_u32(line, &i, bus);
        put_str(line, &i, " n=");
        put_u32(line, &i, n);
        if (n > 0u) {
            put_str(line, &i, " a=");
            for (uint32_t w = 0; w < 4u; w++) {
                for (uint32_t bit = 0; bit < 32u; bit++) {
                    if (bm[w] & (1u << bit)) {
                        uint32_t addr = 0x08u + (w << 5) + bit;
                        put_u32_hex(line, &i, addr);
                        put_str(line, &i, " ");
                    }
                }
            }
        }
        put_str(line, &i, "\r\n");
        line[i] = '\0';
        w2_cdc_send(line);
    }
}

/* 16 字节按空格分隔的十六进制（原始帧观测行用） */
static void put_hex16(char *b, uint32_t *i, const uint8_t *p)
{
    uint32_t k;

    for (k = 0u; k < 16u; k++) {
        put_u32_hex(b, i, p[k]);
        b[(*i)++] = ' ';
    }
}

/* HUB?：SPI3 通道 + hub 存活探测 + hub 关键寄存器原值 + 块通道原始帧。
 * 行缓冲 640 字节（硬约束 ≥256：此前 224 字节缓冲被 SENS? 溢出砸栈）。
 * probe 在命令里现场跑（4 次 SPI 事务 + 喂狗，毫秒级），不占 boot。
 * 失败形态分三层上报：stage（1=块写错 2=块读错 3=比对错）+
 * wrc/rrc（SDK SPI 返回码）+ 块写/块读帧前 16 字节 hex —— 一轮真机
 * 就能区分"帧构造错 / SPI 层拒发 / hub 没写入"三种可能。 */
static void send_hub(void)
{
    char     line[640];
    uint32_t i = 0;
    uint32_t perr;
    uint32_t mbox = 0u;
    uint32_t boot = 0u;
    int32_t  rc;

    put_str(line, &i, "HUB spi=");
    put_i32(line, &i, w2_hub_init_rc());

    perr = w2_hub_probe();
    if (perr == W2_HUB_PROBE_PASS) {
        put_str(line, &i, " probe=PASS st=0");
    } else {
        put_str(line, &i, " probe=FAIL@0x");
        put_u32_hex8(line, &i, perr);
        put_str(line, &i, " st=");
        put_i32(line, &i, w2_hub_probe_stage());
        put_str(line, &i, " wrc=");
        put_i32(line, &i, w2_hub_probe_wrc());
        put_str(line, &i, " rrc=");
        put_i32(line, &i, w2_hub_probe_rrc());
        put_str(line, &i, " exp=0x");
        put_u32_hex(line, &i, w2_hub_probe_exp());
        put_str(line, &i, " act=0x");
        put_u32_hex(line, &i, w2_hub_probe_act());
    }
    put_str(line, &i, "\r\n");

    /* 块写帧前 16 字节：应为 05 40 00 04 00 + 0x55 图案（交错重排不影响
     * 前 8 字节里的图案字节，只是块内倒序，0x55 图案看不出差别；
     * 0xAA 轮同理）+ 块读回包前 16 字节（5 回显 + 4 状态 + 数据头）。 */
    put_str(line, &i, "BLKW16 ");
    put_hex16(line, &i, w2_hub_dbg_tx16());
    put_str(line, &i, "\r\nBLKR16 ");
    put_hex16(line, &i, w2_hub_dbg_rx16());
    put_str(line, &i, "\r\n");

    /* 邮箱状态与启动寄存器：probe 失败时读回多半是 0x00/0xFF 噪声，
     * 原样打印 rc + 原值，失败形态本身就是要记录的证据。 */
    rc = w2_hub_reg_read(W2_HUB_REG_MAILBOX, &mbox);
    put_str(line, &i, "MBOX 0x180010C0 rc=");
    put_i32(line, &i, rc);
    put_str(line, &i, " val=0x");
    put_u32_hex8(line, &i, mbox);
    put_str(line, &i, "\r\n");

    rc = w2_hub_reg_read(W2_HUB_REG_BOOT, &boot);
    put_str(line, &i, "BOOT 0x18001000 rc=");
    put_i32(line, &i, rc);
    put_str(line, &i, " val=0x");
    put_u32_hex8(line, &i, boot);
    put_str(line, &i, "\r\n");

    line[i] = '\0';
    w2_cdc_send(line);
}

/* HUBDL：hub 固件下载（同步阻塞，约 1~2 秒；下载期间主循环停转，
 * w2_hub_download() 内部逐块喂狗防 WDT 复位；不能中途调 CDC flush，
 * 响应在下载完成后一次性发出，总量压在 200 字节内）。 */
static void do_hubdl(void)
{
    char     line[256];
    uint32_t i = 0;
    int32_t  rc;
    const w2_hub_dl_stat_t *st;

    rc = w2_hub_download();
    st = w2_hub_dl_stat();

    put_str(line, &i, "HUBDL rc=");
    put_i32(line, &i, rc);
    put_str(line, &i, " att=");
    put_u32(line, &i, st->attempts);
    if (rc == 0) {
        put_str(line, &i, " dram=");
        put_u32(line, &i, st->dram_blocks);
        put_str(line, &i, " iram=");
        put_u32(line, &i, st->iram_blocks);
        put_str(line, &i, " PASS");
    } else {
        put_str(line, &i, " ph=");
        put_u32(line, &i, st->phase);
        put_str(line, &i, " blk=");
        put_u32(line, &i, st->blk_fail_idx);
        put_str(line, &i, " exp=0x");
        put_u32_hex(line, &i, st->blk_exp);
        put_str(line, &i, " act=0x");
        put_u32_hex(line, &i, st->blk_act);
    }
    put_str(line, &i, "\r\n");
    line[i] = '\0';
    w2_cdc_send(line);
}

/* HUBT3：hub T3 邮箱链路诊断。
 * ① 下发 0x1090 查询传感器列表（构造 0x31/seq/cmd/len/data/CRC 包 + 0x0B 帧）；
 * ② 带 15ms 超时收一包事件（0xFF+0x31 同步 + CRC 校验）；
 * ③ 打印 T3 统计快照 + 最近包前 16 字节原始 hex + CRC 自检（0x00 应得已知值）。
 * 字段语义未确认，只呈现原始字节与计数，供真机抓包后离线对齐。 */
static void send_hubt3(void)
{
    char     line[640];
    uint32_t i = 0;
    uint8_t  pkt[W2_HUB_T3_PKT_MAX];
    uint32_t len = (uint32_t)sizeof(pkt);
    int32_t  rc_send, rc_recv;
    const w2_hub_t3_stat_t *st;

    rc_send = w2_hub_t3_start();
    rc_recv = w2_hub_event_recv(pkt, &len, 15u);
    st = w2_hub_t3_stat();

    put_str(line, &i, "HUBT3 send=");
    put_i32(line, &i, rc_send);
    put_str(line, &i, " recv=");
    put_i32(line, &i, rc_recv);
    put_str(line, &i, " len=");
    put_u32(line, &i, (rc_recv == 0u) ? len : 0u);
    put_str(line, &i, "\r\n");

    put_str(line, &i, "T3 poll=");
    put_u32(line, &i, st->poll_calls);
    put_str(line, &i, " mbox=");
    put_u32(line, &i, st->mbox_seen);
    put_str(line, &i, " ok=");
    put_u32(line, &i, st->pkt_ok);
    put_str(line, &i, " crcX=");
    put_u32(line, &i, st->pkt_crc_fail);
    put_str(line, &i, " hdrX=");
    put_u32(line, &i, st->pkt_bad_hdr);
    put_str(line, &i, " cmdOK=");
    put_u32(line, &i, st->cmd_sent);
    put_str(line, &i, " cmdX=");
    put_u32(line, &i, st->cmd_fail);
    put_str(line, &i, "\r\n");

    put_str(line, &i, "T3 lastcmd=0x");
    put_u32_hex8(line, &i, st->last_cmd);
    put_str(line, &i, " seq=");
    put_u32(line, &i, st->last_seq);
    put_str(line, &i, " evcmd=0x");
    put_u32_hex8(line, &i, st->last_evt_cmd);
    put_str(line, &i, " evlen=");
    put_u32(line, &i, st->last_pkt_len);
    put_str(line, &i, " crcok=");
    put_u32(line, &i, st->last_crc_ok);
    put_str(line, &i, "\r\n");

    put_str(line, &i, "T3 pkt16 ");
    put_hex16(line, &i, st->last_pkt);
    put_str(line, &i, "\r\n");

    /* CRC 自检：官方算法是「小端 word 聚合 + 非反射 nibble」变体
     * （0x0801ED4C 用 ldr 小端读 word 再 crc^=word，与标准 MPEG-2 的
     * 大端注入不同）。空串 = 0xFFFFFFFF；"123456789" = 0xAFF19057
     * （离线按官方 8 项 nibble 表复算确认）。构造与校验同用此函数，
     * 自洽即可；若两值不符说明表/初值实现被改动，先修 CRC 再看 hub 包。 */
    {
        static const uint8_t check[9] = {'1','2','3','4','5','6','7','8','9'};
        put_str(line, &i, "CRC selftest empty=0x");
        put_u32_hex8(line, &i, w2_hub_crc32((const uint8_t *)"", 0u));
        put_str(line, &i, " 123456789=0x");
        put_u32_hex8(line, &i, w2_hub_crc32(check, 9u));
        put_str(line, &i, " (exp 0xAFF19057)\r\n");
    }

    line[i] = '\0';
    w2_cdc_send(line);
}

/* WIFI?：MT5931 SDIO 物理层探测结果 */
static void send_wifi_probe(void)
{
    char line[W2_CDC_TX_SZ];
    uint32_t i = 0u;
    const w2_wifi_probe_t *p = w2_wifi_probe_run();

    put_str(line, &i, "WIFI init=");
    put_i32(line, &i, p->init_status);
    put_str(line, &i, " card=");
    put_u32(line, &i, p->card_detected);
    put_str(line, &i, " vendor=0x");
    put_u32_hex(line, &i, p->vendor >> 8);
    put_u32_hex(line, &i, p->vendor);
    put_str(line, &i, " prod=0x");
    put_u32_hex(line, &i, p->product >> 8);
    put_u32_hex(line, &i, p->product);
    put_str(line, &i, "\r\nCCCR ");
    put_hex16(line, &i, p->cccr_raw);
    put_str(line, &i, "\r\nMCR_WCIR=0x");
    put_u32_hex8(line, &i, p->chipid);
    put_str(line, &i, " mcr_ok=");
    put_u32(line, &i, p->mcr_ok);
    put_str(line, &i, " MT5931=");
    put_u32(line, &i, p->chipid_ok);
    put_str(line, &i, "\r\n");

    line[i] = '\0';
    w2_cdc_send(line);
}

void w2_usb_cmd_poll(void)
{
    /* ---- 消费 CDC 数据命令标志 ---- */
    if (s_cmd_brom)     { s_cmd_brom = 0u;     w2_enter_brom(); }
    if (s_cmd_reset)    { s_cmd_reset = 0u;    hal_wdt_software_reset(); }
    if (s_cmd_report)   { s_cmd_report = 0u;   send_report(); }
    if (s_cmd_batt)     { s_cmd_batt = 0u;     send_batt(); }
    if (s_cmd_time_q)   { s_cmd_time_q = 0u;   send_time(); }
    if (s_cmd_time_set) { s_cmd_time_set = 0u; do_time_set(); }
    if (s_cmd_stat)     { s_cmd_stat = 0u;     send_stat(); }
    if (s_cmd_sens)     { s_cmd_sens = 0u;     send_sens(); }
    if (s_cmd_scan)     { s_cmd_scan = 0u;     send_scan(); }
    if (s_cmd_hub)      { s_cmd_hub = 0u;      send_hub(); }
    if (s_cmd_hubdl)    { s_cmd_hubdl = 0u;    do_hubdl(); }
    if (s_cmd_hubt3)    { s_cmd_hubt3 = 0u;    send_hubt3(); }
    if (s_cmd_wifi)     { s_cmd_wifi = 0u;     send_wifi_probe(); }
    if (s_cmd_log)      { s_cmd_log = 0u;
                         /* 触发一次 printf，验证 _write -> CDC 路径 */
                         printf("[w2] LOG cmd ok, uptime=%lu ms\r\n",
                                (unsigned long)w2_hal_millis());
                         w2_cdc_send("OK\r\n"); }

    /* 把 printf 累加缓冲里积攒的日志发出去 */
    w2_cdc_flush();

    /* ---- DTR 脉冲检测（软复位回应用态）---- */
    {
        uint32_t now = w2_hal_millis();
        uint8_t  dtr = (uint8_t)((g_UsbACM.line_state & W2_CMD_DTR_BIT) != 0u);

        if (dtr) {
            if (!s_prev) {              /* 上升沿：记起点 */
                s_rise_ms     = now;
                s_high_enough = 0u;
            } else if ((uint32_t)(now - s_rise_ms) >= W2_CMD_DTR_HOLD_MS) {
                s_high_enough = 1u;
            }
        } else if (s_prev) {           /* 下降沿 */
            if (s_high_enough) {
                hal_wdt_software_reset();   /* 完整脉冲：软复位回应用态 */
            }
            s_high_enough = 0u;
        }
        s_prev = dtr;
    }
}
