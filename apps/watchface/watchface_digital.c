/*
 * 数字表盘 v3 —— 直接使用原厂 .ob 资源当背景
 *
 * 为什么换思路：v2 是自己在 LVGL 里画环、画字，虽然尺寸可控，但视觉上
 * 一眼就是"自制"。原厂那套表盘本来就是按这块 320x320 圆屏设计的：
 * 配色、留白、图标位置都调过，直接拿来用效果最好。
 *
 * 资源来源与转换：
 *   手表数据分区 wpanel 目录下的 .ob  →  tools/ob2c.py  →  w2_faces.c（RLE 数组）
 *   8 张表盘合计 281 KB，ROM 有 3904 KB，装得下。
 *
 * 运行方式：
 *   开机解压第 0 张（d2，正好也是原厂默认面板）到 s_face_px，
 *   作为 lv_img 铺满全屏，再用几个 label 叠时间/日期/步数。
 *   W2_FACE_AUTOCYCLE 打开时每 20 秒换一张，方便一次刷机把所有表盘
 *   都看一遍，挑好之后把 W2_FACE_DEFAULT 固定成对应的名字即可。
 */
#include "w2_watchface.h"
#include "w2_faces.h"
#include "watchface_digital.h"
#include <stdio.h>

/* ---- 可选配置 ---- */

/* 默认表盘。可选："d2" "d2_1" "a5_bg" "a4_bg" "a1_1_bg" "a1_bg" "d3" "a5_1_bg" */
#define W2_FACE_DEFAULT    "a1_1_bg"

/* 1 = 每 20 秒自动换一张（挑选阶段用）；0 = 固定 W2_FACE_DEFAULT */
#define W2_FACE_AUTOCYCLE  0

#define CYCLE_SECONDS      20

/* ---- 布局 ---------------------------------------------------------------
 * 坐标以 320x320 面板为准。可见区是半径 158 的圆、圆心 (160,158)，
 * 底部 y>296 被钢圈压住，所以内容全部收在 y=70..270 之间。
 *
 * 默认表盘 a1_1_bg 的结构：黑底 + 外圈蓝色虚线刻度 + 1~12 白色数字
 * （数字分布半径约 128），中间是一大块空白。所以文字必须收在
 * 半径 ~105 以内，否则会压到数字上：
 *
 *       12
 *    11    1        y≈100  日期 / 星期（20px）
 *   10 9:41  2      y≈148  时间（48px，视觉重心）
 *    9      3       y≈226  步数 + 电量（20px）
 *     8    4
 *   7   6   5       底部 y>296 不可见
 *
 * 底部那行从 y=258 上移到 226，是因为 y=258 处 7 和 5 两个数字
 * 正好落在文字两端（中心偏 83px），会顶在一起。
 */
#define Y_DATE   100
#define Y_TIME   148
#define Y_FOOT   226

static lv_obj_t *scr;
static lv_obj_t *img_bg;
static lv_obj_t *lbl_time;
static lv_obj_t *lbl_date;
static lv_obj_t *lbl_foot;
static lv_obj_t *lbl_idx;

/* 解压后的当前表盘，RGB565 小端，直接当 LVGL 图像源用 */
static uint16_t s_face_px[W2_SCREEN_W * W2_SCREEN_H] __attribute__((aligned(4)));

static lv_img_dsc_t s_img = {
    .header.always_zero = 0,
    .header.reserved    = 0,
    .header.cf          = LV_IMG_CF_TRUE_COLOR,
    .header.w           = W2_SCREEN_W,
    .header.h           = W2_SCREEN_H,
    .data_size          = sizeof(s_face_px),
    .data               = (const uint8_t *)s_face_px,
};

static int      s_face_cur;
#if W2_FACE_AUTOCYCLE
static uint32_t s_sec_cnt;
#endif

/* 星期名表。索引约定：**0=周日, 1=周一 … 6=周六**（全工程统一，见
 * w2_watchface.h）。原来的表是 1-based（[0] 空串、[1]=MON … [7]=SUN），
 * 配上 main.c 里那句 `(wk % 7) + 1` 恰好让周五显示成 SAT；现在两边都改成
 * 0-based，索引一律 `s->weekday % 7`。 */
static const char *WEEK_NAME[7] = {
    "SUN", "MON", "TUE", "WED", "THU", "FRI", "SAT"
};

/* 解压一张表盘进 s_face_px，并让 lv_img 重绘 */
static bool load_face(int idx)
{
    if (idx < 0 || (unsigned int)idx >= w2_face_count) {
        return false;
    }
    if (w2_face_decode(&w2_faces[idx], s_face_px,
                       W2_SCREEN_W * W2_SCREEN_H) == 0u) {
        return false;
    }
    s_face_cur = idx;
    lv_img_set_src(img_bg, &s_img);
    lv_obj_invalidate(img_bg);
    return true;
}

static void init(void)
{
    int start;

    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    /* 背景：原厂表盘位图，铺满整屏 */
    img_bg = lv_img_create(scr);
    lv_obj_set_pos(img_bg, 0, 0);

    start = w2_face_index(W2_FACE_DEFAULT);
    if (start < 0) {
        start = 0;
    }
    if (!load_face(start)) {
        /* 解压失败就退化成纯黑底，至少不会白屏 */
        s_face_cur = -1;
    }

    /* 时间：大、居中，视觉重心。初值用完整 HH:MM:SS 占位，
     * 免得首帧宽度和正式值差太多、看起来像"跳了一下"。 */
    lbl_time = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_time, &lv_font_montserrat_48, 0);
    lv_obj_set_style_text_color(lbl_time, lv_color_hex(0xFFFFFF), 0);
    lv_label_set_text(lbl_time, "00:00:00");
    lv_obj_align(lbl_time, LV_ALIGN_TOP_MID, 0, Y_TIME - 26);

    /* 日期 */
    lbl_date = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_date, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl_date, lv_color_hex(0x8FB8D8), 0);
    lv_label_set_text(lbl_date, "FRI  11/6");
    lv_obj_align(lbl_date, LV_ALIGN_TOP_MID, 0, Y_DATE - 10);

    /* 底部：步数 + 电量 */
    lbl_foot = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_foot, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl_foot, lv_color_hex(0x8FB8D8), 0);
    lv_label_set_text(lbl_foot, "0 STEPS   --%");
    lv_obj_align(lbl_foot, LV_ALIGN_TOP_MID, 0, Y_FOOT - 10);

#if W2_FACE_AUTOCYCLE
    /* 挑选阶段给个编号，方便按编号告诉我喜欢哪张 */
    lbl_idx = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_idx, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(lbl_idx, lv_color_hex(0x506070), 0);
    lv_label_set_text_fmt(lbl_idx, "%d/%d", s_face_cur + 1, (int)w2_face_count);
    lv_obj_align(lbl_idx, LV_ALIGN_TOP_MID, 78, Y_FOOT - 6);
#else
    lbl_idx = NULL;
#endif

    lv_scr_load(scr);
}

static void update(void)
{
    const w2_watch_state_t *s = w2_watchface_get_state();
    char buf[32];

#if W2_FACE_AUTOCYCLE
    if (++s_sec_cnt >= CYCLE_SECONDS) {
        int next = s_face_cur + 1;

        s_sec_cnt = 0u;
        if ((unsigned int)next >= w2_face_count) {
            next = 0;
        }
        (void)load_face(next);
        if (lbl_idx != NULL) {
            lv_label_set_text_fmt(lbl_idx, "%d/%d", s_face_cur + 1,
                                  (int)w2_face_count);
        }
    }
#endif

    /* HH:MM:SS。
     * 原来只有 H:MM（不带秒），"每秒走字"根本看不出来 —— 表盘 update()
     * 虽然每秒都被调用，但文本没变化，LVGL 也不会重绘。加上秒之后，
     * 一秒一次的变化在屏上肉眼可判，同时也是"时基是否真的在走"的活体指示。
     *
     * 字体是 montserrat_48：8 个字符（6 数字 + 2 冒号）在 320 宽里放得下，
     * 冒号窄，整串约 200px。 */
    snprintf(buf, sizeof(buf), "%02d:%02d:%02d",
             (int)s->hour, (int)s->minute, (int)s->second);
    lv_label_set_text(lbl_time, buf);
}

static void refresh(void)
{
    const w2_watch_state_t *s = w2_watchface_get_state();
    char buf[48];

    lv_label_set_text_fmt(lbl_date, "%s  %d/%d",
                          WEEK_NAME[s->weekday % 7u], s->month, s->day);

    /* 电量未知（电量计初始化/读数失败）时显示 "--%"，**不要显示 0%**：
     * 0% 是"没电了"的断言，而未知只是"还没读到"。 */
    if (s->battery_valid) {
        snprintf(buf, sizeof(buf), "%lu STEPS   %u%%",
                 (unsigned long)s->steps, (unsigned)s->battery);
    } else {
        snprintf(buf, sizeof(buf), "%lu STEPS   --%%",
                 (unsigned long)s->steps);
    }
    lv_label_set_text(lbl_foot, buf);
}

static void deinit(void)
{
    if (scr) {
        lv_obj_del(scr);      /* 会连同 img_bg / lbl_* 一起删掉 */
    }
    /* 这些指针全部置空：lv_obj_del 之后原来的地址已失效，
     * 保留着一旦被 update()/refresh() 用到就是野指针。 */
    scr      = NULL;
    img_bg   = NULL;
    lbl_time = NULL;
    lbl_date = NULL;
    lbl_foot = NULL;
    lbl_idx  = NULL;
}

/* ---- 对外：切到下一张表盘（按键/手势用） ---- */

void w2_digital_face_next(void)
{
    int next;

    if (scr == NULL) {
        return;
    }
    next = s_face_cur + 1;
    if ((unsigned int)next >= w2_face_count) {
        next = 0;
    }
    (void)load_face(next);
#if W2_FACE_AUTOCYCLE
    if (lbl_idx != NULL) {
        lv_label_set_text_fmt(lbl_idx, "%d/%d", s_face_cur + 1,
                              (int)w2_face_count);
    }
#endif
}

int w2_digital_face_index(void)
{
    return scr ? s_face_cur : -1;
}

const w2_watchface_t watchface_digital = {
    .name    = "数字表盘",
    .screen  = NULL,
    .init    = init,
    .update  = update,
    .refresh = refresh,
    .deinit  = deinit,
};
