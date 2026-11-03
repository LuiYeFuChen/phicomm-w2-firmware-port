/* 仿真用 lvgl 入口：直接转交 mock_lvgl.h。
 * 仿真构建通过 -Iport/sim 让 #include "lvgl/lvgl.h" 解析到这里。 */
#ifndef LVGL_LVGL_H_SIM
#define LVGL_LVGL_H_SIM
#include "mock_lvgl.h"
#endif
