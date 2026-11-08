/*
 * 官方指针表盘（把原厂 wpanel/2 = a1_1 那一套完整搬过来）
 *
 * 原厂的设计是：一张 320x320 背景 + **三张独立的竖直指针图**，按角度旋转叠加。
 * 不是每个角度一张切图 —— 这一点从资源目录就能确认：a1_1 下只有
 * a1_1_bg / a1_1_h / a1_1_m / a1_1_s 四个文件。
 *
 * 关键发现：wpanel/2.txt 里 SimulationClock_HandHourLocation = "10,87" 这类字段
 * **不是贴图坐标，而是图内的旋转轴心（pivot）**。把它代进去正好落在指针尾部
 * 那个圆环中心（时针 20x96 的 (10,87)、分针 20x138 的 (10,129)），三根针全部吻合。
 * 于是渲染方式就很简单：把图内 pivot 对齐屏幕中心 (160,160)，再按角度旋转。
 *
 * 角度（LVGL 的 lv_img_set_angle 单位 0.1 度，顺时针）：
 *   秒针 = 秒 * 60                （6.0 度/秒）
 *   分针 = 分 * 60 + 秒           （6.0 度/分，外加秒的细分）
 *   时针 = 时 * 300 + 分 * 5      （30.0 度/时，外加分的细分）
 *
 * 指针图是 LV_IMG_CF_TRUE_COLOR_ALPHA（每像素 color_lo/color_hi/alpha），
 * 原厂 .ob 里本来就带完整 alpha 平面，所以边缘是干净的，不是矩形黑块。
 * 旋转由 LVGL 的 lv_draw_sw_transform 完成，依赖 LV_DRAW_COMPLEX=1（本工程默认开）。
 */
#include "w2_watchface.h"
#include "w2_faces.h"
#include "w2_hands.h"

/* ---- 面板参数（来自 apps/watchface/w2_panel_oem.c 的 panel "2"）---- */
#define AN_BG        "a1_1_bg"
#define AN_HAND_H    "a1_1_h"
#define AN_HAND_M    "a1_1_m"
#define AN_HAND_S    "a1_1_s"

#define AN_PIV_H_X   10      /* SimulationClock_HandHourLocation   = 10,87  */
#define AN_PIV_H_Y   87
#define AN_PIV_M_X   10      /* SimulationClock_HandMinuteLocation = 10,129 */
#define AN_PIV_M_Y   129
#define AN_PIV_S_X   4       /* SimulationClock_HandSecondLocation = 4,138  */
#define AN_PIV_S_Y   138

/* 背景是 320x320 满屏图，几何中心就是 (160,160)。
 * 注意这与"可见圆心 (160,158)"不是一回事：可见区是壳体开口决定的，
 * 而表盘设计的旋转中心是画布中心。指针按画布中心转才是原厂效果。 */
#define AN_CX        160
#define AN_CY        160

static lv_obj_t *scr;
static lv_obj_t *img_bg;
static lv_obj_t *img_h;
static lv_obj_t *img_m;
static lv_obj_t *img_s;
static lv_obj_t *lbl_bat;      /* 电量百分比（默认表盘上唯一的数字信息） */

/* 解压后的背景，RGB565 小端，直接当 LVGL 图像源 */
static uint16_t s_an_px[W2_SCREEN_W * W2_SCREEN_H] __attribute__((aligned(4)));

static lv_img_dsc_t s_bg_dsc = {
    .header.always_zero = 0,
    .header.reserved    = 0,
    .header.cf          = LV_IMG_CF_TRUE_COLOR,
    .header.w           = W2_SCREEN_W,
    .header.h           = W2_SCREEN_H,
    .data_size          = sizeof(s_an_px),
    .data               = (const uint8_t *)s_an_px,
};

static lv_img_dsc_t s_h_dsc;
static lv_img_dsc_t s_m_dsc;
static lv_img_dsc_t s_s_dsc;

/* 按名字取指针并把 dsc 填好 */
static const w2_hand_asset_t *bind_hand(lv_img_dsc_t *dsc, const char *name)
{
    const w2_hand_asset_t *a = w2_hand_get(name);

    if (a == NULL) {
        return NULL;
    }
    dsc->header.always_zero = 0;
    dsc->header.reserved    = 0;
    dsc->header.cf          = LV_IMG_CF_TRUE_COLOR_ALPHA;
    dsc->header.w           = a->w;
    dsc->header.h           = a->h;
    /* TRUE_COLOR_ALPHA 在 16 位色深下是 3 字节/像素 */
    dsc->data_size          = (uint32_t)a->w * (uint32_t)a->h * 3u;
    dsc->data               = a->px;
    return a;
}

static lv_obj_t *create_hand(lv_img_dsc_t *dsc, const char *name,
                             int16_t pvx, int16_t pvy)
{
    lv_obj_t *img;

    if (bind_hand(dsc, name) == NULL) {
        return NULL;
    }
    img = lv_img_create(scr);
    lv_img_set_src(img, dsc);
    lv_img_set_pivot(img, pvx, pvy);                  /* 旋转轴心 = 图内轴心 */
    lv_obj_set_pos(img, AN_CX - pvx, AN_CY - pvy);    /* 轴心对齐画布中心 */
    return img;
}

static void apply_time(const w2_watch_state_t *st)
{
    int32_t sec = (int32_t)(st->second % 60u);
    int32_t min = (int32_t)(st->minute % 60u);
    int32_t hr  = (int32_t)(st->hour   % 12u);

    if (img_s) {
        lv_img_set_angle(img_s, (int16_t)(sec * 60));
    }
    if (img_m) {
        lv_img_set_angle(img_m, (int16_t)(min * 60 + sec));
    }
    if (img_h) {
        lv_img_set_angle(img_h, (int16_t)(hr * 300 + min * 5));
    }
}

/* 电量文字。指针表盘此前**完全没有电量显示** —— 电量只在状态结构体里躺着，
 * 只有数字表盘会显示它。这里补一个小 label。
 *
 * 位置：中心下方 96px（屏幕坐标 y≈256，水平居中）。
 * 为什么是这里：
 *   · 表盘数字在半径 128 处（6 点的"6"在 y≈288），96 < 128，不会压到数字；
 *   · 可见安全区是 R≤150（w2_lcd.h 的 W2_SAFE_R），96 远在区内，不会被
 *     钢圈裁掉；
 *   · 指针最长 138（秒针），所以任何位置都会被指针扫过。解决方式不是躲，
 *     而是**把 label 建在指针之前**（先创建 = 在更下层），让指针压在文字
 *     上面 —— 这才是指针表该有的观感（指针在玻璃下、文字在盘面上）。
 * 注意 LVGL 的 y 轴向下，LV_ALIGN_CENTER 的 +96 就是"中心往下 96"。 */
#define AN_BAT_Y_OFF    96

static void update_battery(const w2_watch_state_t *st)
{
    if (lbl_bat == NULL) {
        return;
    }
    /* 电量未知时**必须**显示 "--%"，不能显示 0%。
     * 0% 是一个断言（"没电了"），而未知只是"还没读到"；把两者混为一谈会让
     * 电量计初始化失败表现成"设备快关机"，比不显示更糟。 */
    if (!st->battery_valid) {
        lv_label_set_text(lbl_bat, "--%");
        lv_obj_set_style_text_color(lbl_bat, lv_color_hex(0x506070), 0);
        return;
    }
    /* 用 LVGL 自带的格式化（lv_label_set_text_fmt → lv_snprintf，已随 LVGL
     * 链接）而不是再引一个 newlib snprintf 调用点：本工程唯一的输出通道是屏，
     * printf 系在真机上看不到任何东西（_write 是空实现），没有必要为"拼字符串"
     * 增加对标准 IO 的依赖。 */
    if (st->is_charging) {
        /* 充电时前缀 CHG，颜色换成亮青，和"在用电池"区分开 */
        lv_label_set_text_fmt(lbl_bat, "CHG %u%%", (unsigned)st->battery);
        lv_obj_set_style_text_color(lbl_bat, lv_color_hex(0x00E5A0), 0);
    } else {
        lv_label_set_text_fmt(lbl_bat, "%u%%", (unsigned)st->battery);
        lv_obj_set_style_text_color(lbl_bat, lv_color_hex(0x8FB8D8), 0);
    }
}

static void init(void)
{
    int idx;

    idx = w2_face_index(AN_BG);
    if (idx >= 0) {
        (void)w2_face_decode(&w2_faces[idx], s_an_px,
                             W2_SCREEN_W * W2_SCREEN_H);
    }

    scr = lv_obj_create(NULL);
    lv_obj_set_style_bg_color(scr, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_clear_flag(scr, LV_OBJ_FLAG_SCROLLABLE);

    img_bg = lv_img_create(scr);
    lv_img_set_src(img_bg, &s_bg_dsc);
    lv_obj_set_pos(img_bg, 0, 0);

    /* 电量 label：**必须在指针之前创建**，让它待在指针下面（见上面的注释） */
    lbl_bat = lv_label_create(scr);
    lv_obj_set_style_text_font(lbl_bat, &lv_font_montserrat_20, 0);
    lv_obj_set_style_text_color(lbl_bat, lv_color_hex(0x506070), 0);
    lv_label_set_text(lbl_bat, "--%");
    lv_obj_align(lbl_bat, LV_ALIGN_CENTER, 0, AN_BAT_Y_OFF);

    /* 叠放顺序 = 创建顺序：时针在下，秒针在上 */
    img_h = create_hand(&s_h_dsc, AN_HAND_H, AN_PIV_H_X, AN_PIV_H_Y);
    img_m = create_hand(&s_m_dsc, AN_HAND_M, AN_PIV_M_X, AN_PIV_M_Y);
    img_s = create_hand(&s_s_dsc, AN_HAND_S, AN_PIV_S_X, AN_PIV_S_Y);

    apply_time(w2_watchface_get_state());
    /* 不在这里"先写一个数"：状态里的 battery_valid 一旦为假，update_battery()
     * 保持 "--%"；为真才显示实测值。避免用假值覆盖再被改回来。 */
    update_battery(w2_watchface_get_state());
    lv_scr_load(scr);
}

static void update(void)
{
    apply_time(w2_watchface_get_state());
}

static void refresh(void)
{
    const w2_watch_state_t *st = w2_watchface_get_state();

    apply_time(st);
    update_battery(st);
}

static void deinit(void)
{
    if (scr) {
        lv_obj_del(scr);
    }
    scr     = NULL;
    img_bg  = NULL;
    img_h   = NULL;
    img_m   = NULL;
    img_s   = NULL;
    lbl_bat = NULL;
}

const w2_watchface_t watchface_analog = {
    .name    = "官方指针表盘",
    .screen  = NULL,
    .init    = init,
    .update  = update,
    .refresh = refresh,
    .deinit  = deinit,
};
