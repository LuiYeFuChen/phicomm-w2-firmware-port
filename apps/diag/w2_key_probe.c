/*
 * 电源键探测 —— PMU 硬件电源键版
 *
 * 前一版扫了 49 个 GPIO，实测按键时只有 GPIO_43（面板 TE 信号）在跳，
 * 其余全无反应。原因找到了：这颗键接的是 PMU 的 PWRKEY 输入，不经过
 * GPIO 引脚矩阵，所以扫遍所有引脚也扫不到。
 *
 * 读法来自 SDK 自己的实现（hal_keypad_powerkey_internal.c）：
 *   pmu_get_register_value(PMU_PWRKEY_VAL_ADDR, MASK, SHIFT)，**0 = 按下**。
 *
 * 版式：
 *   POWER KEY
 *   ┌──────────────┐
 *   │   RELEASED   │   绿色 = 按下，深灰 = 松开
 *   └──────────────┘
 *   count 0
 *   last -- ms
 *   raw 0x1
 *   (short press only)
 */
#include "w2_key_probe.h"
#include "w2_hal.h"
#include <stdio.h>

#define C_HIT       lv_color_hex(0x00C853)
#define C_IDLE      lv_color_hex(0x22262C)
#define C_EDGE      lv_color_hex(0x3A4048)
#define C_TXT       lv_color_hex(0xFFFFFF)
#define C_DIM       lv_color_hex(0x8FB8D8)
#define C_FAINT     lv_color_hex(0x506070)

static lv_obj_t *scr;
static lv_obj_t *box;
static lv_obj_t *state_lbl;
static lv_obj_t *cnt_lbl;
static lv_obj_t *dur_lbl;
static lv_obj_t *raw_lbl;

static bool     s_pressed;
static bool     s_seen;
static uint16_t s_count;
static uint32_t s_down_ms;
static uint32_t s_last_ms;
static uint32_t s_last_dur;

static void draw_state(void)
{
    lv_obj_set_style_bg_color(box, s_pressed ? C_HIT : C_IDLE, 0);
    lv_obj_set_style_border_color(box, s_pressed ? C_HIT : C_EDGE, 0);
    lv_obj_set_style_text_color(state_lbl, s_pressed ? lv_color_black() : C_DIM, 0);
    lv_label_set_text(state_lbl, s_pressed ? "PRESSED" : "RELEASED");
}

void w2_key_probe_init(void)
{
    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *t = lv_label_create(scr);
    lv_obj_set_style_text_font(t, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(t, C_TXT, 0);
    lv_label_set_text(t, "POWER KEY");
    lv_obj_align(t, LV_ALIGN_TOP_MID, 0, 44);

    box = lv_obj_create(scr);
    lv_obj_set_size(box, 224, 84);
    lv_obj_align(box, LV_ALIGN_TOP_MID, 0, 84);
    lv_obj_set_style_radius(box, 12, 0);
    lv_obj_set_style_border_width(box, 2, 0);
    lv_obj_set_style_bg_color(box, C_IDLE, 0);
    lv_obj_set_style_border_color(box, C_EDGE, 0);
    lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);

    state_lbl = lv_label_create(box);
    lv_obj_set_style_text_font(state_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(state_lbl, C_DIM, 0);
    lv_label_set_text(state_lbl, "RELEASED");
    lv_obj_center(state_lbl);

    cnt_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(cnt_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(cnt_lbl, C_TXT, 0);
    lv_label_set_text(cnt_lbl, "count 0");
    lv_obj_align(cnt_lbl, LV_ALIGN_TOP_MID, 0, 190);

    dur_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(dur_lbl, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(dur_lbl, C_DIM, 0);
    lv_label_set_text(dur_lbl, "last -- ms");
    lv_obj_align(dur_lbl, LV_ALIGN_TOP_MID, 0, 222);

    raw_lbl = lv_label_create(scr);
    lv_obj_set_style_text_font(raw_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(raw_lbl, C_FAINT, 0);
    lv_label_set_text(raw_lbl, "raw --");
    lv_obj_align(raw_lbl, LV_ALIGN_TOP_MID, 0, 254);

    lv_obj_t *h = lv_label_create(scr);
    lv_obj_set_style_text_font(h, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(h, C_FAINT, 0);
    lv_label_set_text(h, "short press only");
    lv_obj_align(h, LV_ALIGN_TOP_MID, 0, 276);

    lv_scr_load(scr);

    s_pressed = false;
    s_seen = false;
    s_count = 0u;
    s_down_ms = 0u;
    s_last_ms = 0u;
    s_last_dur = 0u;

    w2_key_probe_tick();
}

void w2_key_probe_tick(void)
{
    uint32_t now = w2_hal_millis();
    uint8_t raw = 0xFFu;
    bool pressed;
    int i;

    if (s_seen && (uint32_t)(now - s_last_ms) < 20u) {
        return;
    }
    s_last_ms = now;

    /* 连采 5 次取多数，PMU 寄存器偶发读到抖动时更稳 */
    {
        uint8_t hi = 0u;

        for (i = 0; i < 5; i++) {
            (void)w2_key_power_pressed(&raw);
            if (raw != 0u) {
                hi++;
            }
        }
        pressed = (hi < 3u);          /* 多数为 0 → 按下 */
    }

    lv_label_set_text_fmt(raw_lbl, "raw 0x%02x", (unsigned)raw);

    if (!s_seen) {
        s_seen = true;
        s_pressed = pressed;
        draw_state();
        return;
    }

    if (pressed != s_pressed) {
        s_pressed = pressed;
        draw_state();

        if (pressed) {
            s_down_ms = now;
            s_count++;
            lv_label_set_text_fmt(cnt_lbl, "count %u", (unsigned)s_count);
        } else {
            s_last_dur = now - s_down_ms;
            lv_label_set_text_fmt(dur_lbl, "last %u ms", (unsigned)s_last_dur);
        }
    }
}
