/*
 * LVGL v8.3 配置文件 — W2 移植工程
 *
 * 通过 -DLV_CONF_INCLUDE_SIMPLE + -I. 让 LVGL 以 #include "lv_conf.h" 找到本文件。
 *
 * 【原则：全部显式声明，不依赖模板默认值】
 * 只写一部分、其余交给 lv_conf_internal.h 的默认值是危险的：模板把几乎所有权重
 * 和 extra 部件都默认成 1，一旦与本文件的开关冲突就会命中 LVGL 自己的 #error。
 * 典型踩坑：LV_USE_IMG 设为 0，但 LV_USE_CANVAS / LV_USE_ANIMIMG 默认是 1，
 * 于是 lv_canvas.h 报 "lv_img is required. Enable it in lv_conf.h (LV_USE_IMG 1)"。
 *
 * 选型依据：W2 是 320x320 RGB565 屏 + MT2523（256KB SRAM / 1MB flash 量级），
 * 所以这里只开工程真正用到的部件（label / arc / img / flex），其余全关以省 flash。
 */
#ifndef LV_CONF_H
#define LV_CONF_H

#include <stdint.h>

/* ============ 颜色 ============ */
/* W2 为 RGB565 半透半反屏 */
#define LV_COLOR_DEPTH              16
#define LV_COLOR_16_SWAP            0

/* ============ 内存 ============ */
#define LV_MEM_CUSTOM               0
#define LV_MEM_SIZE                 (64 * 1024)
#define LV_MEM_ADR                  0          /* 0 = 由 LVGL 自行分配 */

/* ============ 节拍 / 日志 / 断言 ============ */
#define LV_TICK_CUSTOM              0
#define LV_USE_LOG                  0
#define LV_USE_ASSERT_NULL          1          /* 首轮 bring-up，先开基本断言 */
#define LV_USE_ASSERT_MALLOC        1
#define LV_USE_ASSERT_STYLE         0
#define LV_USE_ASSERT_MEM_INTEGRITY 0
#define LV_USE_ASSERT_OBJ           0

/* ============ 字体 ============ */
#define LV_FONT_MONTSERRAT_14       1
#define LV_FONT_MONTSERRAT_20       1
#define LV_FONT_MONTSERRAT_40       1
#define LV_FONT_MONTSERRAT_48       1
#define LV_FONT_DEFAULT             &lv_font_montserrat_14
#define LV_USE_FONT_COMPRESSED      0
#define LV_USE_FONT_SUBPX           0          /* 中文不走 LVGL 字体，用位图资源 */
#define LV_USE_FONT_PLACEHOLDER     1

/* ============ 主题 ============ */
#define LV_USE_THEME_DEFAULT        1          /* arc 等部件的默认样式来自这里 */
#define LV_USE_THEME_BASIC          0
#define LV_USE_THEME_MONO           0

/* ============ 布局 ============ */
#define LV_USE_FLEX                 1
#define LV_USE_GRID                 0

/* ============ 基础部件（只开工程用到的） ============ */
#define LV_USE_ARC                  1          /* 运动表盘进度环 */
#define LV_USE_LABEL                1          /* 表盘全部文字 */
#define LV_USE_IMG                  1          /* 表盘位图/图标 */
#define LV_USE_LINE                 0
#define LV_USE_BAR                  0
#define LV_USE_BTN                  0
#define LV_USE_BTNMATRIX            0
#define LV_USE_CANVAS               0
#define LV_USE_CHECKBOX             0
#define LV_USE_DROPDOWN             0
#define LV_USE_ROLLER               0
#define LV_USE_SLIDER               0
#define LV_USE_SWITCH               0
#define LV_USE_TEXTAREA             0
#define LV_USE_TABLE                0

/* ============ Extra 部件（全关） ============ */
#define LV_USE_ANIMIMG              0
#define LV_USE_CALENDAR             0
#define LV_USE_CHART                0
#define LV_USE_COLORWHEEL           0
#define LV_USE_IMGBTN               0
#define LV_USE_KEYBOARD             0
#define LV_USE_LED                  0
#define LV_USE_LIST                 0
#define LV_USE_MENU                 0
#define LV_USE_METER                0
#define LV_USE_MSGBOX               0
#define LV_USE_SPAN                 0
#define LV_USE_SPINBOX              0
#define LV_USE_SPINNER              0
#define LV_USE_TABVIEW              0
#define LV_USE_TILEVIEW             0
#define LV_USE_WIN                  0

/* ============ 文件系统 ============ */
#define LV_USE_FS_STDIO             0
#define LV_USE_FS_POSIX             0
#define LV_USE_FS_WIN32             0
#define LV_USE_FS_FATFS             0
#define LV_USE_FS_LITTLEFS          0

/* ============ 图片编解码 ============ */
#define LV_USE_PNG                  0
#define LV_USE_BMP                  0
#define LV_USE_SJPG                 0
#define LV_USE_GIF                  0
#define LV_USE_QRCODE               0
#define LV_USE_FREETYPE             0
#define LV_USE_TINY_TTF             0
#define LV_USE_RLOTTIE              0
#define LV_USE_FFMPEG               0

/* ============ 其它 ============ */
#define LV_USE_SNAPSHOT             0
#define LV_USE_MONKEY               0
#define LV_USE_GRIDNAV              0
#define LV_USE_FRAGMENT             0
#define LV_USE_IMGFONT              0
#define LV_USE_MSG                  0
#define LV_USE_IME_PINYIN           0

/* ============ Demo（不带，省 flash） ============ */
#define LV_USE_DEMO_WIDGETS         0
#define LV_USE_DEMO_KEYPAD_AND_ENCODER 0
#define LV_USE_DEMO_BENCHMARK       0
#define LV_USE_DEMO_STRESS          0
#define LV_USE_DEMO_MUSIC           0

/* ============ 杂项 ============ */
#define LV_DPI_DEF                  130
#define LV_USE_USER_DATA            1

#endif /* LV_CONF_H */
