/* ==================================================================
 * USB CDC 串口命令通道（无 RTOS，轮询式）
 *
 * 目的：PC 端发一条命令就能让设备自己操作，从而自动完成
 *       刷机 / 软复位 / 读状态，不再需要人工反复拔插 USB。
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
 *       "BROM" -> 拉低 GPIO_B2(=GPIO20) 并软件复位 -> 强制进 BootROM 下载模式
 *                 （稳定等待 coda，不会 7~15s 后跳走）。这是自主刷机入口。
 *       "RESET"-> 软件复位回应用态（同 DTR 脉冲）
 *       "REPORT"-> 回一行状态（uptime / 启动次数等）
 *     普通数据（非命令）原样回显，保持 CDC 调试通道可用。
 *
 * 关于「强制进 BROM」：MT2523 的 BootROM 是 mask ROM，上电瞬间若看到
 *   GPIO_B2 为低（strap）就进下载模式。运行中的固件先把 GPIO20 配成普通
 *   GPIO 并输出低，再触发 WDT 复位，复位后 BROM 即进入下载模式，PC 端
 *   预先挂好的刷机 watcher 自动抓。详见 docs/U盘模式与刷写通道.md。
 *   依据：GPIO_B2 = HAL_GPIO_20（datasheet Table 6.4-1 + SDK 枚举双重印证）。
 * ================================================================== */
#include "usbacm_drv.h"
#include "hal_wdt.h"
#include "hal_gpio.h"   /* 内含 hal_pinmux_define.h 与 hal_pinmux_set_function 声明 */
#include "memory_attribute.h"  /* ATTR_RWDATA_IN_NONCACHED_RAM：CDC 发送缓冲必须非缓存 */

/* USB 栈里的全局结构体（usbacm_drv.c:48，非 static） */
extern UsbAcm_Struct g_UsbACM;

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

/* ------------------------------------------------------------------
 * CDC 接收钩子：在 USB_Acm_BulkOut_Hdr() 里被调用（ISR/HISR 上下文）。
 * 返回 1 表示命令已处理（调用方不再回显），返回 0 表示普通数据（回显）。
 * 这里只置标志，不做事，避免在中断里做 GPIO / 复位等重操作。
 * ------------------------------------------------------------------ */
uint8_t w2_cdc_on_rx(const uint8_t *buf, uint32_t len)
{
    if (len < 4u) {
        return 0u;
    }
    /* 比较前缀，忽略大小写与结尾的 \r \n */
    uint8_t a = (uint8_t)((buf[0] | 0x20u));
    uint8_t b = (uint8_t)((buf[1] | 0x20u));
    uint8_t c = (uint8_t)((buf[2] | 0x20u));
    uint8_t d = (uint8_t)((buf[3] | 0x20u));

    if (a == 'b' && b == 'r' && c == 'o' && d == 'm') {
        s_cmd_brom = 1u;
        return 1u;
    }
    if (a == 'r' && b == 'e' && c == 's' && d == 't') {
        s_cmd_reset = 1u;
        return 1u;
    }
    if (a == 'r' && b == 'e' && c == 'p' && d == 'o') {
        s_cmd_report = 1u;
        return 1u;
    }
    return 0u;   /* 普通数据，调用方回显 */
}

/* ------------------------------------------------------------------
 * 强制进 BootROM 下载模式：GPIO_B2 拉低 + WDT 复位。
 * 复位后 BROM 看到 strap 为低，稳定停留在下载模式等待 coda。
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
 * 通过 CDC 批量端点发一行状态（主循环上下文）。
 * 复用 demo 的 DMA 发送机制（与回显同一路径）。
 * ------------------------------------------------------------------ */
static void w2_cdc_send(const char *s)
{
    uint32_t len = 0;
    const char *p = s;
    /* 必须与 demo 的 data[] 一样放在非缓存区，否则 USB DMA 读到的是物理 RAM 里的旧值（全零） */
    ATTR_RWDATA_IN_NONCACHED_RAM static uint8_t s_tx[128];

    while (s[len] && len < (sizeof(s_tx) - 1u)) {
        s_tx[len] = (uint8_t)s[len];
        len++;
    }
    if (len == 0u) {
        return;
    }
    hal_usb_stop_dma_channel(g_UsbACM.txpipe->byEP, HAL_USB_EP_DIRECTION_TX);
    hal_usb_start_dma_channel(g_UsbACM.txpipe->byEP, HAL_USB_EP_DIRECTION_TX,
                             HAL_USB_EP_TRANSFER_BULK, s_tx, len,
                             NULL, KAL_TRUE, HAL_USB_DMA1_TYPE);
}

void w2_usb_cmd_poll(void)
{
    /* ---- 消费 CDC 数据命令标志 ---- */
    if (s_cmd_brom) {
        s_cmd_brom = 0u;
        w2_enter_brom();
    }
    if (s_cmd_reset) {
        s_cmd_reset = 0u;
        hal_wdt_software_reset();
    }
    if (s_cmd_report) {
        s_cmd_report = 0u;
        uint32_t up = w2_hal_millis();
        char line[64];
        /* 简单格式化，避免引入 snprintf 依赖 */
        {
            uint32_t v = up, i = 0;
            char tmp[12];
            int  ti = 0;
            if (v == 0u) { tmp[ti++] = '0'; }
            while (v) { tmp[ti++] = (char)('0' + (v % 10u)); v /= 10u; }
            line[i++] = 'W'; line[i++] = '2'; line[i++] = ' ';
            line[i++] = 'U'; line[i++] = 'P'; line[i++] = '=';
            while (ti) { line[i++] = tmp[--ti]; }
            line[i++] = '\r'; line[i++] = '\n';
            line[i]   = '\0';
        }
        w2_cdc_send(line);
    }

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
