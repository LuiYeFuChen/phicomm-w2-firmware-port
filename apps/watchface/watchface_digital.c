/*
 * 数字表盘（默认表盘）
 *
 * 布局不再手写，而是直接采用【官方固件】里的表盘参数：
 *   wpanel/0.txt（原厂 V2.44 的 0 号表盘，即出厂默认）
 * 由 tools/extract_oem_params.py 生成的 w2_panel_oem.h / .c 提供。
 *
 * 官方坐标是"绝对左上角像素"，所以这里用 lv_obj_set_pos() 而不是 lv_obj_align()。
 * 字段为 -1（官方未定义）时退回本文件的兜底坐标，保证任何面板都能显示。
 */
#include "w2_watchface.h"
#include "w2_panel_oem.h"
#include "widgets/w2_widgets.h"

/* 颜色哨兵（与生成器约定一致） */
#define COLOR_UNDEF   0xFFFFFFFFu
/* 坐标哨兵 */
#define POS_UNDEF     (-1)
/* 兜底坐标：万一某个面板缺字段 */
#define FALLBACK_DATE_Y   81
#define FALLBACK_WEEK_Y   101
#define FALLBACK_TIME_Y   126

static const w2_panel_oem_t *g_p = &w2_panel_oem_default;

static lv_obj_t *scr;
static lv_obj_t *lbl_time;
static lv_obj_t *lbl_sec;
static lv_obj_t *lbl_ampm;
static lv_obj_t *lbl_date;
static lv_obj_t *lbl_week;
static lv_obj_t *lbl_steps;
static lv_obj_t *lbl_hr;
static lv_obj_t *lbl_batt;
static lv_obj_t *lbl_gps;

static void refresh(void);   /* 前置声明：init() 末尾会调用一次 */

/* 有坐标就按官方位置放，没有就不动 */
static void place(lv_obj_t *o, int x, int y)
{
    if (x != POS_UNDEF && y != POS_UNDEF) lv_obj_set_pos(o, x, y);
}

static void init(void)
{
    const w2_panel_oem_t *p = g_p;

    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);

    /* ---- 日期 / 星期（官方 Date_Location / Week_Location）---- */
    lbl_date = lv_label_create(scr);
    lv_label_set_text(lbl_date, "--月--日");
    place(lbl_date, p->date_loc_x,
          p->date_loc_y != POS_UNDEF ? p->date_loc_y : FALLBACK_DATE_Y);

    lbl_week = lv_label_create(scr);
    lv_label_set_text(lbl_week, "---");
    place(lbl_week, p->week_loc_x,
          p->week_loc_y != POS_UNDEF ? p->week_loc_y : FALLBACK_WEEK_Y);

    /* ---- 主时间 HH:MM（官方 DigitalClock_TimeLocation / TimeColor）---- */
    lbl_time = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_time, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(lbl_time,
        p->time_color != COLOR_UNDEF ? lv_color_hex(p->time_color) : lv_color_white(), 0);
    lv_label_set_text(lbl_time, "--:--");
    place(lbl_time, p->time_loc_x,
          p->time_loc_y != POS_UNDEF ? p->time_loc_y : FALLBACK_TIME_Y);

    /* ---- 秒（官方 SecondLocation，仅部分面板有）---- */
    lbl_sec = lv_label_create(scr);
    lv_label_set_text(lbl_sec, "00");
    lv_obj_set_style_text_color(lbl_sec, lv_color_hex(0x888888), 0);
    place(lbl_sec, p->second_loc_x, p->second_loc_y);

    /* ---- AM/PM（官方 AMPMLocation；ampm_12h=1 时才显示）---- */
    lbl_ampm = lv_label_create(scr);
    lv_label_set_text(lbl_ampm, "");
    lv_obj_set_style_text_color(lbl_ampm, lv_color_hex(0x999999), 0);
    place(lbl_ampm, p->ampm_loc_x, p->ampm_loc_y);

    /* ---- 底部数据行：步数 / 心率 / 电量（官方 *_TextLocation）---- */
    lbl_steps = lv_label_create(scr);
    lbl_hr    = lv_label_create(scr);
    lbl_batt  = lv_label_create(scr);

    lv_label_set_text(lbl_steps, "0");
    lv_label_set_text(lbl_hr,   "--");
    lv_label_set_text(lbl_batt, "--%");

    place(lbl_steps, p->step_txt_loc_x, p->step_txt_loc_y);
    place(lbl_hr,    p->hr_txt_loc_x,   p->hr_txt_loc_y);
    place(lbl_batt,  p->batt_txt_loc_x, p->batt_txt_loc_y);

    lv_obj_set_style_text_color(lbl_steps, lv_color_hex(0x00C853), 0);
    lv_obj_set_style_text_color(lbl_hr,    lv_color_hex(0xFF1744), 0);
    lv_obj_set_style_text_color(lbl_batt,  lv_color_hex(0x40C4FF), 0);

    /* ---- 状态槽：官方用来放蓝牙连接图标，本工程借来放 GNSS 定位指示 ---- */
    lbl_gps = lv_label_create(scr);
    lv_label_set_text(lbl_gps, "GPS");
    lv_obj_set_style_text_color(lbl_gps, lv_color_hex(0xFFB300), 0);
    place(lbl_gps, p->status_rect_x, p->status_rect_y);

    /* ---- 日期/星期颜色（官方可选字段）---- */
    if (p->date_color != COLOR_UNDEF)
        lv_obj_set_style_text_color(lbl_date, lv_color_hex(p->date_color), 0);
    else
        lv_obj_set_style_text_color(lbl_date, lv_color_hex(0x999999), 0);

    if (p->week_color != COLOR_UNDEF)
        lv_obj_set_style_text_color(lbl_week, lv_color_hex(p->week_color), 0);
    else
        lv_obj_set_style_text_color(lbl_week, lv_color_hex(0x999999), 0);

    refresh();
}

static void update(void)
{
    const w2_watch_state_t *s = w2_watchface_get_state();

    if (g_p->ampm_12h) {
        /* 官方 AMPMType=1：12 小时制，需要 AM/PM 标记 */
        uint8_t h12 = (uint8_t)(s->hour % 12);
        if (h12 == 0) h12 = 12;
        lv_label_set_text_fmt(lbl_time, "%d:%02d", h12, s->minute);
        lv_label_set_text(lbl_ampm, s->hour < 12 ? "AM" : "PM");
    } else {
        lv_label_set_text_fmt(lbl_time, "%02d:%02d", s->hour, s->minute);
        lv_label_set_text(lbl_ampm, "");
    }

    lv_label_set_text_fmt(lbl_sec, "%02d", s->second);
}

static void refresh(void)
{
    const w2_watch_state_t *s = w2_watchface_get_state();

    lv_label_set_text_fmt(lbl_date, "%02d月%02d日", s->month, s->day);
    const char *week[] = {"", "周一", "周二", "周三", "周四", "周五", "周六", "周日"};
    lv_label_set_text(lbl_week, week[s->weekday & 7]);

    lv_label_set_text_fmt(lbl_steps, "%lu", (unsigned long)s->steps);
    if (s->heart_rate > 0)
        lv_label_set_text_fmt(lbl_hr, "%d", s->heart_rate);
    else
        lv_label_set_text(lbl_hr, "--");

    lv_label_set_text_fmt(lbl_batt, "%d%%", s->battery);

    if (s->gnss_fix)
        lv_label_set_text_fmt(lbl_gps, "GPS%d", (unsigned)s->sats);
    else
        lv_label_set_text(lbl_gps, "GPS");
}

static void deinit(void)
{
    if (scr) lv_obj_del(scr);
    scr = NULL;
}

const w2_watchface_t watchface_digital = {
    .name    = "数字表盘",
    .screen  = NULL,
    .init    = init,
    .update  = update,
    .refresh = refresh,
    .deinit  = deinit,
};
