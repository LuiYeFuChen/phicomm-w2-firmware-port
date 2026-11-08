/*
 * 按键输入层实现 —— 见 w2_button.h 的设计说明
 *
 * 【一次实测教训，别改回去】
 * 最初的版本做"连续 N 次采样一致"的去抖，看起来天经地义。但实机上表现为：
 * 屏上诊断角标 K 会随按键变化、E（事件数）却永远是 0。
 *
 * 原因：主循环一轮要整屏推 205KB（disp_drv.full_refresh = 1），周期可能达到
 * 几百毫秒，**比一次短按还长**。在这种采样率下"连续两次一致"永远不成立：
 * 这一轮采到按下，下一轮早就松手了，计数器不停被清零，事件永远发不出来。
 *
 * 所以改成**边沿即认**：这次采到的电平与上次确认的不同，立刻切换并出事件。
 * PMU 电源键是硬件按键，触点抖动的时间尺度远小于一轮主循环，不会重复触发。
 * 真正需要解决的是主循环周期（见诊断角标的 Hz），而不是在软件里加重去抖。
 */
#include "w2_button.h"
#include "w2_hal.h"

static w2_btn_cb_t g_cb;

static bool     g_stable;          /* 已确认的当前状态（true=按下） */
static uint32_t g_down_ms;         /* 按下那一刻的毫秒时基 */
static bool     g_long_fired;      /* 本轮长按是否已上报 */
static bool     g_started;         /* 是否已完成首次基线采样 */

static uint8_t  g_last_raw = 1u;   /* 诊断用：最近一次 PMU 原始值（1=松开） */
static uint32_t g_poll_cnt;        /* 诊断用：poll 被调用次数 */
static uint32_t g_chg_cnt;         /* 诊断用：看到电平变化的次数 */

static void emit(w2_btn_event_t ev, uint32_t held)
{
    if (g_cb) {
        g_cb(ev, held);
    }
}

void w2_btn_init(w2_btn_cb_t cb)
{
    g_cb         = cb;
    g_stable     = false;
    g_down_ms    = 0u;
    g_long_fired = false;
    g_started    = false;
    g_last_raw   = 1u;
    g_poll_cnt   = 0u;
    g_chg_cnt    = 0u;
}

bool w2_btn_is_down(void)
{
    return g_stable;
}

uint8_t w2_btn_last_raw(void)
{
    return g_last_raw;
}

uint32_t w2_btn_poll_count(void)
{
    return g_poll_cnt;
}

uint32_t w2_btn_change_count(void)
{
    return g_chg_cnt;
}

void w2_btn_poll(void)
{
    uint32_t now = w2_hal_millis();
    bool     raw = w2_key_power_pressed(NULL);

    g_poll_cnt++;
    g_last_raw = raw ? 0u : 1u;   /* 回填成 PMU 原始形态：1=松开 0=按下 */

    /* 首次采样只立基线：开机就按着键不该算成一次按下 */
    if (!g_started) {
        g_started = true;
        g_stable  = raw;
        if (raw) {
            g_down_ms = now;
        }
        return;
    }

    if (raw == g_stable) {
        /* 状态没变：只检查"按得够久没有"，够久就报一次长按 */
        if (g_stable && !g_long_fired &&
            (uint32_t)(now - g_down_ms) >= W2_BTN_LONG_MS) {
            g_long_fired = true;
            emit(W2_BTN_LONG, (uint32_t)(now - g_down_ms));
        }
        return;
    }

    /* ---- 边沿：立刻认账 ---- */
    g_chg_cnt++;
    g_stable = raw;

    if (g_stable) {
        g_down_ms    = now;
        g_long_fired = false;
        emit(W2_BTN_PRESS, 0u);
    } else {
        uint32_t held = (uint32_t)(now - g_down_ms);

        if (!g_long_fired) {
            emit(W2_BTN_SHORT, held);
        }
        emit(W2_BTN_RELEASE, held);
    }
}
