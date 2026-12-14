/*
 * W2 触摸驱动（ITE IT7258）——裸机 polling 版
 * ---------------------------------------------------------------------------
 * 为什么不用 SDK 的 ctp_ite_it7xxx + bsp_ctp：
 *   1) 那套驱动依赖 FreeRTOS 任务/队列（ctp.c:1292 ctp_task_init() /
 *      ctp.c:1235 任务里调 callback），而本工程不启动调度器；
 *   2) 它上报链路 EINT → HISR → ILM → 任务 → callback，在裸机下整条不通；
 *   3) 它还需要 BSP_CTP_RST_PIN / BSP_CTP_EINT_PIN_M_GPIO 等 W2 未定值。
 *
 * 但器件侧的取数逻辑是可直接复用的同步 I2C：
 *   - IT7258 寄存器：QUERY=0x80、POINT=0xE0（ctp_ite_it7xxx.h:55/58）
 *   - HISR 本体就是「读 query 判 busy → 读 point 14B」（ctp_ite_it7xxx.c:302-321）
 *   - get_data() 的 12-bit X/Y 解析（同文件 :530-541）
 * 所以这里在主循环里 polling query buffer，自己解析坐标，绕开整个任务层。
 *
 * 地址：SDK 宏 IT_CTP_SLAVE_ADDR=0x8c 是 8-bit 形式，7-bit 地址为 0x46
 *       （ctp_i2c.c:445/502/534 在 HAL 调用前统一 >>1）。
 * 总线：IT7258 挂 I2C0(36/37) 还是 I2C2(19/20) 尚未真机确认；开机在两条
 *       总线上探 0x46，谁应答就用谁，探测结果写进诊断计数。
 *       ⚠ 项目现有 w2_i2c_init() 的探测表(g_i2c_probe_addr)里没有 0x46，
 *         所以"此前扫总线没找到触摸"不代表器件不存在。
 *
 * 接线前提【推，真机待验证】：
 *   - IT7258 需要供电（若和传感器共用 GPIO22 LDO 轨，须先 w2_sensor_power(1)）；
 *   - 中断脚 GPIO11 可不用：polling 模式下只看寄存器状态位。
 */
#include "w2_hal.h"
#include "w2_touch_it7258.h"
#include <string.h>

/* I2C0 / I2C2，与 w2_port_linkit.c 的 g_i2c_pins 一致 */
#define W2_TP_I2C_ADDR   0x46u
#define W2_TP_QUERY_REG  0x80u
#define W2_TP_POINT_REG  0xE0u
#define W2_TP_POINT_LEN  14u

static uint8_t  s_tp_bus = 0xFFu;      /* 探测到的总线；0xFF=未找到 */
static uint32_t s_tp_probe_ok = 0u;    /* 探测到的 0x46 器件数（诊断用） */
static uint32_t s_tp_read_ok  = 0u;    /* 成功读到触点次数 */
static uint32_t s_tp_read_fail = 0u;   /* I2C 读失败次数 */
static w2_touch_point_t s_last;        /* 最近一帧坐标（供 LVGL read_cb 取） */

bool w2_touch_it7258_init(void)
{
    uint8_t bus;
    uint8_t v = 0u;

    memset(&s_last, 0, sizeof(s_last));
    s_tp_bus = 0xFFu;
    s_tp_probe_ok = 0u;
    s_tp_read_ok = 0u;
    s_tp_read_fail = 0u;

    /* I2C0 和 I2C2 都试；w2_i2c_read_on 内部已检查总线 init 状态，
     * 对没 init 成功的总线会直接返回 false，不会卡在 HAL 死循环。 */
    for (bus = 0u; bus < 3u; bus++) {
        if (w2_i2c_read_reg_on(bus, W2_TP_I2C_ADDR, W2_TP_QUERY_REG, &v)) {
            if (s_tp_bus == 0xFFu) {
                s_tp_bus = bus;
            }
            s_tp_probe_ok++;
        }
    }

    return (s_tp_bus != 0xFFu);
}

uint8_t w2_touch_it7258_bus(void)       { return s_tp_bus; }
uint32_t w2_touch_it7258_probe_count(void) { return s_tp_probe_ok; }
uint32_t w2_touch_it7258_read_count(void)  { return s_tp_read_ok; }
uint32_t w2_touch_it7258_fail_count(void)  { return s_tp_read_fail; }

/* polling 一次触摸状态：复用 SDK HISR 的 query→point 逻辑，但去掉任务层。
 * 返回 true=本帧有触点（s_last 已更新），false=无触点/I2C 失败。 */
bool w2_touch_it7258_poll(w2_touch_point_t *pt)
{
    uint8_t query = 0u;
    uint8_t p[W2_TP_POINT_LEN];
    uint32_t tries;
    uint32_t x = 0u, y = 0u;
    uint32_t model = 0u;
    bool down = false;

    if (s_tp_bus == 0xFFu || pt == NULL) {
        return false;
    }

    /* 器件忙时 query.bit0=1，SDK HISR 最多等 0x0F 次；这里一致。 */
    for (tries = 0u; tries < 0x10u; tries++) {
        if (!w2_i2c_read_reg_on(s_tp_bus, W2_TP_I2C_ADDR, W2_TP_QUERY_REG, &query)) {
            s_tp_read_fail++;
            return false;
        }
        if ((query & 0x01u) == 0u) {
            break;
        }
    }

    if (!w2_i2c_read_on(s_tp_bus, W2_TP_I2C_ADDR, W2_TP_POINT_REG, p, W2_TP_POINT_LEN)) {
        s_tp_read_fail++;
        return false;
    }

    s_tp_read_ok++;

    /* query.bit7/bit3 任一置位 + point[0] 有效位 → 按下（SDK :318） */
    if ((query & 0x88u) && (p[0] & 0x07u)) {
        down = true;
    }

    /* 12-bit X/Y 解析（SDK it7xxx.c:530-541） */
    if (p[0] & 0x01u) {
        x = (uint32_t)p[2] + (((uint32_t)p[3] & 0x0Fu) << 8);
        y = (uint32_t)p[4] + (((uint32_t)p[3] & 0xF0u) << 4);
        model |= 1u;
    }
    /* 第二触点只取来判"有 touching"，坐标仍用 P1（LVGL pointer 只需单点） */
    if (p[0] & 0x02u) {
        model |= 2u;
    }
    if (model == 0u) {
        down = false;
    }

    s_last.pressed = down;
    if (down) {
        s_last.x = (uint16_t)x;
        s_last.y = (uint16_t)y;
    }
    *pt = s_last;
    return down;
}

/* 供 w2_touch_read() 桩调用：直接返回缓存点，不重复读 I2C。
 * 主循环负责调 w2_touch_it7258_poll() 刷新缓存。 */
bool w2_touch_it7258_cached(w2_touch_point_t *pt)
{
    if (pt == NULL) return false;
    *pt = s_last;
    return s_last.pressed;
}
