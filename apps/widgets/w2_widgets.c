/*
 * 小组件实现
 */
#include "w2_widgets.h"

lv_obj_t *w2_widget_steps_create(lv_obj_t *parent)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, "0");
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x00C853), 0);
    return lbl;
}

lv_obj_t *w2_widget_hr_create(lv_obj_t *parent)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, "--");
    lv_obj_set_style_text_color(lbl, lv_color_hex(0xFF1744), 0);
    return lbl;
}

lv_obj_t *w2_widget_battery_create(lv_obj_t *parent)
{
    lv_obj_t *lbl = lv_label_create(parent);
    lv_label_set_text(lbl, "100%");
    lv_obj_set_style_text_color(lbl, lv_color_hex(0x40C4FF), 0);
    return lbl;
}

lv_obj_t *w2_widget_meter_create(lv_obj_t *parent, const char *icon, uint32_t color)
{
    lv_obj_t *row = lv_obj_create(parent);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);

    lv_obj_t *ic = lv_label_create(row);
    lv_label_set_text(ic, icon);
    lv_obj_set_style_text_color(ic, lv_color_hex(color), 0);

    lv_obj_t *val = lv_label_create(row);
    lv_label_set_text(val, "0");
    lv_obj_set_style_text_color(val, lv_color_hex(color), 0);

    return val;
}
