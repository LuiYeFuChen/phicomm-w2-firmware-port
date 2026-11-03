/*
 * 极简 LVGL 替身（仅覆盖本工程用到的 API 子集），用于 PC 仿真构建。
 * 不实现任何渲染，只把 lv_label_set_text* 的内容打印到控制台，
 * 从而可以“肉眼”看到表盘文字随每秒刷新变化。
 *
 * 真机构建不会包含本文件（真机用 $(LVGL_PATH) 里的真 LVGL）。
 */
#ifndef MOCK_LVGL_H
#define MOCK_LVGL_H

#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- 基础类型（前向声明，避免回调里前向引用未定义 typedef） ---- */
typedef struct lv_obj_t lv_obj_t;                 /* 不透明对象 */
typedef struct lv_disp_drv_t lv_disp_drv_t;
typedef struct lv_area_t lv_area_t;
typedef struct { int dummy; } lv_disp_draw_buf_t;
typedef struct { uint16_t full; } lv_color_t;
typedef struct { int dummy; } lv_font_t;

struct lv_area_t { int x1, y1, x2, y2; };

typedef void (*lv_disp_flush_cb_t)(lv_disp_drv_t *drv,
                                   const lv_area_t *area,
                                   lv_color_t *color_p);

struct lv_disp_drv_t {
    uint32_t hor_res;
    uint32_t ver_res;
    lv_disp_flush_cb_t flush_cb;
    lv_disp_draw_buf_t *draw_buf;
};

/* 字体符号（仅取地址用，仿真不渲染） */
static const lv_font_t lv_font_montserrat_48 = {0};
static const lv_font_t lv_font_montserrat_40 = {0};

/* 对齐 / 部件 / 透明 等枚举常量（数值与 LVGL 8.x 的 lv_align_t 保持一致，
 * 但仿真不做真实布局，仅保证跨表盘/部件源码可编译） */
#define LV_ALIGN_DEFAULT       0
#define LV_ALIGN_TOP_LEFT      0
#define LV_ALIGN_TOP_MID       1
#define LV_ALIGN_TOP_RIGHT     2
#define LV_ALIGN_BOTTOM_LEFT   3
#define LV_ALIGN_BOTTOM_MID    4
#define LV_ALIGN_BOTTOM_RIGHT  5
#define LV_ALIGN_LEFT_MID      6
#define LV_ALIGN_RIGHT_MID     7
#define LV_ALIGN_CENTER        8
#define LV_PART_MAIN           0
#define LV_PART_INDICATOR      1
#define LV_PART_KNOB           2
#define LV_OPA_TRANSP          0
#define LV_FLEX_FLOW_ROW       0
#define LV_FLEX_ALIGN_CENTER   0

/* ---- 实现 ---- */
static int  g_mock_obj;
static lv_obj_t *mock_obj(void) { return (lv_obj_t *)&g_mock_obj; }

static inline void lv_init(void) {}
static inline void lv_timer_handler(void) {}
/* 真机上 LV_TICK_CUSTOM=0，由主循环调 lv_tick_inc() 推进 LVGL 心跳；
 * 仿真里没有 LVGL 内核，留空即可。 */
static inline void lv_tick_inc(uint32_t tick_period) { (void)tick_period; }

static inline void lv_disp_draw_buf_init(lv_disp_draw_buf_t *db,
                                         lv_color_t *buf1,
                                         lv_color_t *buf2,
                                         uint32_t size)
{ (void)db; (void)buf1; (void)buf2; (void)size; }

static inline void lv_disp_drv_init(lv_disp_drv_t *d) { (void)d; }
static inline void lv_disp_drv_register(lv_disp_drv_t *d) { (void)d; }
static inline void lv_disp_flush_ready(lv_disp_drv_t *d) { (void)d; }

static inline lv_obj_t *lv_obj_create(lv_obj_t *parent) { (void)parent; return mock_obj(); }
static inline void lv_obj_del(lv_obj_t *o) { (void)o; }
static inline void lv_scr_load(lv_obj_t *scr) { (void)scr; }

static inline lv_obj_t *lv_label_create(lv_obj_t *parent) { (void)parent; return mock_obj(); }
static inline lv_obj_t *lv_arc_create(lv_obj_t *parent)   { (void)parent; return mock_obj(); }

static inline void lv_obj_align(lv_obj_t *o, int align, int x, int y)
{ (void)o; (void)align; (void)x; (void)y; }

/* 官方表盘参数给的是"绝对左上角坐标"，所以真实表盘用 set_pos 定位 */
static inline void lv_obj_set_pos(lv_obj_t *o, int x, int y)
{ (void)o; (void)x; (void)y; }

static inline void lv_obj_set_size(lv_obj_t *o, int w, int h)
{ (void)o; (void)w; (void)h; }

static inline lv_color_t lv_color_black(void) { lv_color_t c = {0x0000}; return c; }
static inline lv_color_t lv_color_white(void) { lv_color_t c = {0xFFFF}; return c; }
static inline lv_color_t lv_color_hex(uint32_t c) { lv_color_t t; t.full = (uint16_t)(c & 0xFFFF); return t; }

static inline void lv_obj_set_style_bg_color(lv_obj_t *o, lv_color_t c, int p)
{ (void)o; (void)c; (void)p; }
static inline void lv_obj_set_style_text_color(lv_obj_t *o, lv_color_t c, int p)
{ (void)o; (void)c; (void)p; }
static inline void lv_obj_set_style_text_font(lv_obj_t *o, const lv_font_t *f, int p)
{ (void)o; (void)f; (void)p; }
static inline void lv_obj_set_style_arc_color(lv_obj_t *o, lv_color_t c, int p)
{ (void)o; (void)c; (void)p; }
static inline void lv_obj_set_style_bg_opa(lv_obj_t *o, int opa, int p)
{ (void)o; (void)opa; (void)p; }
static inline void lv_obj_set_style_border_width(lv_obj_t *o, int w, int p)
{ (void)o; (void)w; (void)p; }

static inline void lv_arc_set_rotation(lv_obj_t *o, int deg) { (void)o; (void)deg; }
static inline void lv_arc_set_bg_angles(lv_obj_t *o, int s, int e) { (void)o; (void)s; (void)e; }
static inline void lv_arc_set_value(lv_obj_t *o, int v) { (void)o; (void)v; }
static inline void lv_obj_remove_style(lv_obj_t *o, void *p, int part)
{ (void)o; (void)p; (void)part; }

static inline void lv_obj_set_flex_flow(lv_obj_t *o, int f) { (void)o; (void)f; }
static inline void lv_obj_set_flex_align(lv_obj_t *o, int a, int b, int c)
{ (void)o; (void)a; (void)b; (void)c; }

/* 真正“可见”的两个：把文字打印出来 */
static inline void lv_label_set_text(lv_obj_t *o, const char *txt)
{
    (void)o;
    if (txt) printf("[lv] %s\n", txt);
}

static inline void lv_label_set_text_fmt(lv_obj_t *o, const char *fmt, ...)
{
    (void)o;
    va_list ap;
    va_start(ap, fmt);
    printf("[lv] ");
    vprintf(fmt, ap);
    printf("\n");
    va_end(ap);
}

#ifdef __cplusplus
}
#endif

#endif /* MOCK_LVGL_H */
