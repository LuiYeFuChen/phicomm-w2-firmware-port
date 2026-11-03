/*
 * 小组件公共接口
 * 提供步数、心率、电量等可复用的小组件创建函数。
 */
#ifndef W2_WIDGETS_H
#define W2_WIDGETS_H

#include "lvgl/lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 创建一个步数标签，返回 label 对象 */
lv_obj_t *w2_widget_steps_create(lv_obj_t *parent);

/* 创建一个心率标签，返回 label 对象 */
lv_obj_t *w2_widget_hr_create(lv_obj_t *parent);

/* 创建一个电量标签，返回 label 对象 */
lv_obj_t *w2_widget_battery_create(lv_obj_t *parent);

/* 创建带图标的通用小组件（图标字符 + 数值标签），返回数值 label */
lv_obj_t *w2_widget_meter_create(lv_obj_t *parent, const char *icon, uint32_t color);

#ifdef __cplusplus
}
#endif

#endif /* W2_WIDGETS_H */
