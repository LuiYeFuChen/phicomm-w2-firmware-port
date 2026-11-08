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

/* 注意：这里原来还有一个 w2_widget_battery_create()，已删除。
 * 它创建出来的 label 初值是 "--%"，但既没有配套的 set 函数、也**没有任何
 * 调用点**——谁把它接进表盘，那个表盘就会永久显示 "--%"，而编译期不会有
 * 任何提示。电量显示现在统一由各表盘自己从 w2_watch_state_t 取
 * （battery + battery_valid）并用 lv_label_set_text_fmt() 更新，
 * 见 watchface_analog.c 的 update_battery()。 */

/* 创建带图标的通用小组件（图标字符 + 数值标签），返回数值 label */
lv_obj_t *w2_widget_meter_create(lv_obj_t *parent, const char *icon, uint32_t color);

#ifdef __cplusplus
}
#endif

#endif /* W2_WIDGETS_H */
