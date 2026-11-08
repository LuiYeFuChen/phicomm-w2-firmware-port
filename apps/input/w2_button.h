/*
 * 按键输入层（电源键）
 *
 * 背景：W2 侧边只有一颗电源键，接的是 PMU 硬件电源键，不经过 GPIO
 * （详见 hal/w2_hal.h 里 w2_key_power_pressed 的注释）。
 *
 * 这一层负责三件事，让上层只关心"按下/短按/长按"：
 *   1. 采样 —— 每 10ms 读一次 PMU 寄存器（非阻塞，主循环里调）
 *   2. 去抖 —— 连续 3 次(约 30ms)一致才认账，避免手上微抖误触发
 *   3. 事件 —— 按下 / 短按(松开时判定) / 长按(按住到阈值即刻触发一次)
 *
 * 为什么长按要"即刻触发"而不是等松手：长按通常对应关机、录音这类
 * 需要即时反馈的动作，等松手再触发体验很怪，而且用户可能一直按住。
 */
#ifndef W2_BUTTON_H
#define W2_BUTTON_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    W2_BTN_PRESS   = 0,   /* 按下瞬间 */
    W2_BTN_SHORT   = 1,   /* 松开，且按住时长 < 长按阈值 */
    W2_BTN_LONG    = 2,   /* 按住达到阈值，只报一次 */
    W2_BTN_RELEASE = 3    /* 松开，任何情况都报；held_ms 是总时长 */
} w2_btn_event_t;

typedef void (*w2_btn_cb_t)(w2_btn_event_t ev, uint32_t held_ms);

/* 长按阈值，默认 1200ms */
#ifndef W2_BTN_LONG_MS
#define W2_BTN_LONG_MS   1200u
#endif

void w2_btn_init(w2_btn_cb_t cb);
void w2_btn_poll(void);          /* 主循环里每次都调 */
bool w2_btn_is_down(void);

/* 上一次采到的 PMU 原始值（bit4 原样，1=松开 0=按下）。
 * 只为诊断用：屏上把它显示出来，就能区分"读不到键"和"事件没产生"。 */
uint8_t w2_btn_last_raw(void);

/* 诊断计数：poll 被调用了几次 / 看到过几次电平变化。
 * 这两个数是**纯计数**，不依赖毫秒时基 —— 时基停摆时仍然可信。 */
uint32_t w2_btn_poll_count(void);
uint32_t w2_btn_change_count(void);

#ifdef __cplusplus
}
#endif

#endif /* W2_BUTTON_H */
