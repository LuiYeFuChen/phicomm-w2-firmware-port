/*
 * 运动表盘
 * 布局：中央大时间 + 底部进度环（步数目标百分比）+ 心率 + 公里数占位
 * 进度环用 LVGL arc 实现，突出运动数据。
 */
#include "w2_watchface.h"
#include "widgets/w2_widgets.h"

#define STEP_GOAL  10000u   /* 步数目标 */

static lv_obj_t *scr;
static lv_obj_t *lbl_time;
static lv_obj_t *lbl_steps;
static lv_obj_t *lbl_hr;
static lv_obj_t *lbl_dist;
static lv_obj_t *arc;

static void refresh(void);   /* 前置声明：init() 末尾会调用一次 */

static void init(void)
{
    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0x001018), 0);

    /* 时间 */
    lbl_time = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_time, &lv_font_montserrat_40, 0);
    lv_obj_set_style_text_color(lbl_time, lv_color_white(), 0);
    lv_obj_align(lbl_time, LV_ALIGN_CENTER, 0, -40);

    /* 步数进度环 */
    arc = lv_arc_create(scr);
    lv_obj_set_size(arc, 180, 180);
    lv_arc_set_rotation(arc, 135);
    lv_arc_set_bg_angles(arc, 0, 270);
    lv_arc_set_value(arc, 0);
    lv_obj_align(arc, LV_ALIGN_BOTTOM_MID, 0, -50);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x00E676), LV_PART_INDICATOR);
    lv_obj_set_style_arc_color(arc, lv_color_hex(0x1A1A1A), LV_PART_MAIN);
    lv_obj_remove_style(arc, NULL, LV_PART_KNOB);

    /* 步数（环中央） */
    lbl_steps = lv_label_create(scr);
    lv_label_set_text(lbl_steps, "0");
    lv_obj_align(lbl_steps, LV_ALIGN_BOTTOM_MID, 0, -80);
    lv_obj_set_style_text_color(lbl_steps, lv_color_hex(0x00E676), 0);

    /* 心率 + 距离 */
    lbl_hr   = lv_label_create(scr);
    lbl_dist = lv_label_create(scr);
    lv_label_set_text(lbl_hr,   "-- bpm");
    lv_label_set_text(lbl_dist, "0.00 km");
    lv_obj_align(lbl_hr,   LV_ALIGN_BOTTOM_LEFT, 30, -20);
    lv_obj_align(lbl_dist, LV_ALIGN_BOTTOM_RIGHT, -30, -20);
    lv_obj_set_style_text_color(lbl_hr,   lv_color_hex(0xFF5252), 0);
    lv_obj_set_style_text_color(lbl_dist, lv_color_hex(0x40C4FF), 0);

    refresh();

    lv_scr_load(scr);      /* 同 digital：由表盘自己挂根对象，别用结构体里的 NULL */
}

static void update(void)
{
    const w2_watch_state_t *s = w2_watchface_get_state();
    lv_label_set_text_fmt(lbl_time, "%02d:%02d", s->hour, s->minute);
}

static void refresh(void)
{
    const w2_watch_state_t *s = w2_watchface_get_state();

    uint32_t goal = STEP_GOAL;
    uint32_t val = s->steps > goal ? goal : s->steps;
    lv_arc_set_value(arc, (int)((val * 270) / goal));  /* 270 度满环 */

    lv_label_set_text_fmt(lbl_steps, "%lu", (unsigned long)s->steps);
    if (s->heart_rate > 0)
        lv_label_set_text_fmt(lbl_hr, "%d bpm", s->heart_rate);

    /* 距离：按步数粗略估算（步幅 0.7m） */
    float km = (float)s->steps * 0.0007f;
    lv_label_set_text_fmt(lbl_dist, "%.2f km", km);
}

static void deinit(void)
{
    if (scr) lv_obj_del(scr);
    scr = NULL;
}

const w2_watchface_t watchface_sport = {
    .name    = "运动表盘",
    .screen  = NULL,
    .init    = init,
    .update  = update,
    .refresh = refresh,
    .deinit  = deinit,
};
