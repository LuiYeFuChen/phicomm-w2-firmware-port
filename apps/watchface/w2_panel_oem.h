/*
 * 官方表盘布局参数（自动生成，勿手改）
 *
 * 数据来源：斐讯 W2 原厂固件文件系统 wpanel/<id>.txt（原厂 V2.44）
 * 生成方式：python tools/extract_oem_params.py <OEM_SYSTEM_DIR>
 * 数据本体在同目录 w2_panel_oem.c。
 *
 * 约定：
 *   - 坐标均为【绝对左上角像素】（屏幕 320x320），对应 LVGL 的 lv_obj_set_pos()
 *   - 整数 -1 表示该面板的该字段在官方配置里没有定义
 *   - 颜色为 0xRRGGBB；0xFFFFFFFF 表示未定义（官方原本写成 "R,G,B"）
 *   - *_loc 是文本/图标左上角，*_rect 是 "x,y,w,h" 区域
 *   - ampm_12h 来自 DigitalClock_AMPMType：0=24 小时制，1=12 小时制
 *     （由"只有 12 小时制面板才给 AMPM 坐标"反推，见 docs/官方固件参数提取.md）
 *   - registered=0 表示该布局文件存在但不在官方 wpanel/WpanelConfig.txt 里
 */
#ifndef W2_PANEL_OEM_H
#define W2_PANEL_OEM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 官方注册表声明的表盘套数（WatchPanelNumber） */
#define W2_PANEL_OEM_REGISTRY_COUNT  13
/* 本次实际提取到的布局条目数 */
#define W2_PANEL_OEM_COUNT           13

typedef struct {
    const char *   id;
    int16_t        clock_type;
    int16_t        registered;
    const char *   bg_image;  /* DigitalClock_BGImage */
    int16_t        bg_loc_x, bg_loc_y;  /* DigitalClock_BGLocation */
    int16_t        time_loc_x, time_loc_y;  /* DigitalClock_TimeLocation */
    uint32_t       time_color;  /* DigitalClock_TimeColor */
    int16_t        minute_loc_x, minute_loc_y;  /* DigitalClock_MinuteLocation */
    uint32_t       minute_color;  /* DigitalClock_MinuteColor */
    int16_t        second_loc_x, second_loc_y;  /* DigitalClock_SecondLocation */
    int16_t        ampm_loc_x, ampm_loc_y;  /* DigitalClock_AMPMLocation */
    int16_t        ampm_12h;  /* DigitalClock_AMPMType */
    const char *   analog_bg;  /* SimulationClock_BGImage */
    int16_t        analog_bg_loc_x, analog_bg_loc_y;  /* SimulationClock_BGLocation */
    const char *   hand_h_img;  /* SimulationClock_HandHourImage */
    int16_t        hand_h_loc_x, hand_h_loc_y;  /* SimulationClock_HandHourLocation */
    const char *   hand_m_img;  /* SimulationClock_HandMinuteImage */
    int16_t        hand_m_loc_x, hand_m_loc_y;  /* SimulationClock_HandMinuteLocation */
    const char *   hand_s_img;  /* SimulationClock_HandSecondImage */
    int16_t        hand_s_loc_x, hand_s_loc_y;  /* SimulationClock_HandSecondLocation */
    int16_t        date_loc_x, date_loc_y;  /* Date_Location */
    int16_t        date_type;  /* Date_Type */
    uint32_t       date_color;  /* Date_Color */
    int16_t        week_loc_x, week_loc_y;  /* Week_Location */
    int16_t        week_type;  /* Week_Type */
    uint32_t       week_color;  /* Week_Color */
    int16_t        week_img_rect_x, week_img_rect_y, week_img_rect_w, week_img_rect_h;  /* Week_ImageRect */
    int16_t        batt_rect_x, batt_rect_y, batt_rect_w, batt_rect_h;  /* Battery_Rect */
    int16_t        batt_img_loc_x, batt_img_loc_y;  /* Battery_ImageLocation */
    int16_t        batt_txt_rect_x, batt_txt_rect_y, batt_txt_rect_w, batt_txt_rect_h;  /* Battery_TextRect */
    int16_t        batt_txt_loc_x, batt_txt_loc_y;  /* Battery_TextLocation */
    int16_t        batt_type;  /* Battery_Type */
    int16_t        step_rect_x, step_rect_y, step_rect_w, step_rect_h;  /* StepNumber_Rect */
    int16_t        step_img_loc_x, step_img_loc_y;  /* StepNumber_ImageLocation */
    int16_t        step_txt_rect_x, step_txt_rect_y, step_txt_rect_w, step_txt_rect_h;  /* StepNumber_TextRect */
    int16_t        step_txt_loc_x, step_txt_loc_y;  /* StepNumber_TextLocation */
    int16_t        step_type;  /* StepNumber_Type */
    int16_t        hr_rect_x, hr_rect_y, hr_rect_w, hr_rect_h;  /* HeartRate_Rect */
    int16_t        hr_img_loc_x, hr_img_loc_y;  /* HeartRate_ImageLocation */
    int16_t        hr_txt_rect_x, hr_txt_rect_y, hr_txt_rect_w, hr_txt_rect_h;  /* HeartRate_TextRect */
    int16_t        hr_txt_loc_x, hr_txt_loc_y;  /* HeartRate_TextLocation */
    int16_t        dist_rect_x, dist_rect_y, dist_rect_w, dist_rect_h;  /* Distance_Rect */
    int16_t        dist_img_loc_x, dist_img_loc_y;  /* Distance_ImageLocation */
    int16_t        dist_txt_rect_x, dist_txt_rect_y, dist_txt_rect_w, dist_txt_rect_h;  /* Distance_TextRect */
    int16_t        dist_txt_loc_x, dist_txt_loc_y;  /* Distance_TextLocation */
    int16_t        cal_rect_x, cal_rect_y, cal_rect_w, cal_rect_h;  /* Calories_Rect */
    int16_t        cal_img_loc_x, cal_img_loc_y;  /* Calories_ImageLocation */
    int16_t        cal_txt_rect_x, cal_txt_rect_y, cal_txt_rect_w, cal_txt_rect_h;  /* Calories_TextRect */
    int16_t        cal_txt_loc_x, cal_txt_loc_y;  /* Calories_TextLocation */
    int16_t        cal_type;  /* Calories_Type */
    int16_t        wx_rect_x, wx_rect_y, wx_rect_w, wx_rect_h;  /* Weather_Rect */
    int16_t        wx_img_loc_x, wx_img_loc_y;  /* Weather_ImageLocation */
    int16_t        wx_txt_rect_x, wx_txt_rect_y, wx_txt_rect_w, wx_txt_rect_h;  /* Weather_TextRect */
    int16_t        wx_txt_loc_x, wx_txt_loc_y;  /* Weather_TextLocation */
    int16_t        status_rect_x, status_rect_y, status_rect_w, status_rect_h;  /* ConnectStatus_Rect */
    int16_t        status_img_loc_x, status_img_loc_y;  /* ConnectStatus_ImageLocation */
    int16_t        status_txt_loc_x, status_txt_loc_y;  /* ConnectStatus_TextLocation */
} w2_panel_oem_t;

extern const w2_panel_oem_t w2_panel_oem[W2_PANEL_OEM_COUNT];

/* 出厂默认表盘（面板 0） */
extern const w2_panel_oem_t w2_panel_oem_default;

#ifdef __cplusplus
}
#endif

#endif /* W2_PANEL_OEM_H */
