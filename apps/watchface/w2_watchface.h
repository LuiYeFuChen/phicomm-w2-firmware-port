/*
 * W2 表盘接口定义（参照 InfiniTime 的 WatchFace 抽象）
 * 不依赖任何 SDK 头文件，只依赖 LVGL 与标准库。
 */
#ifndef W2_WATCHFACE_H
#define W2_WATCHFACE_H

#include <stdint.h>
#include <stdbool.h>
#include "lvgl/lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/* 屏幕分辨率（W2 原厂 320x320） */
#define W2_SCREEN_W   320
#define W2_SCREEN_H   320

/* 表盘统一接口：InfiniTime 的 WatchFace 概念 */
typedef struct w2_watchface {
    const char *name;          /* 表盘名称 */
    lv_obj_t   *screen;        /* 该表盘根对象 */
    void (*init)   (void);     /* 创建 LVGL 对象树 */
    void (*update) (void);     /* 每秒调用，刷新时间 */
    void (*refresh)(void);     /* 数据状态变化时调用（步数/心率/电量） */
    void (*deinit) (void);     /* 释放 */
} w2_watchface_t;

/*
 * 表盘共享的数据源（由服务层每秒/每次采样后更新）
 * 表盘通过 w2_watchface_get_state() 读取。
 */
typedef struct {
    uint8_t  hour;
    uint8_t  minute;
    uint8_t  second;
    uint8_t  day;              /* 1-31 */
    uint8_t  month;            /* 1-12 */
    uint16_t year;
    uint8_t  weekday;          /* 1=周一 ... 7=周日 */
    uint32_t steps;            /* 步数 */
    uint8_t  heart_rate;       /* 心率 bpm，0=无效 */
    uint8_t  battery;          /* 电量 0-100 */
    bool     is_charging;
    bool     ble_connected;
    /* GNSS（开源 NMEA 解析，无需联发科 NDA 中间件） */
    bool     gnss_fix;         /* GPS 是否定位 */
    float    latitude;         /* 纬度，北纬为正 */
    float    longitude;        /* 经度，东经为正 */
    uint8_t  sats;             /* 跟踪到的卫星数 */
} w2_watch_state_t;

/* 全局表盘状态访问 */
const w2_watch_state_t *w2_watchface_get_state(void);
void w2_watchface_set_state(const w2_watch_state_t *s);

/* 表盘注册与切换 */
typedef enum {
    W2_WATCHFACE_DIGITAL = 0,  /* 数字表盘（默认） */
    W2_WATCHFACE_SPORT,        /* 运动表盘 */
    W2_WATCHFACE_COUNT
} w2_watchface_id_t;

const w2_watchface_t *w2_watchface_get(w2_watchface_id_t id);
int  w2_watchface_switch(w2_watchface_id_t id);   /* 0=成功 */

/* 表盘系统的启动与周期驱动（由 main.c 的主循环调用） */
void w2_watchface_init(void);      /* 创建并加载默认表盘 */
void w2_watchface_tick_1s(void);   /* 每秒驱动当前表盘的 update() */

#ifdef __cplusplus
}
#endif

#endif /* W2_WATCHFACE_H */
