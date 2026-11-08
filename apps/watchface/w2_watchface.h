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
    uint8_t  weekday;          /* **0=周日, 1=周一 … 6=周六**（与 w2_datetime_t 一致） */
    uint32_t steps;            /* 步数 */
    uint8_t  heart_rate;       /* 心率 bpm，0=无效 */
    uint8_t  battery;          /* 电量 0-100；**仅在 battery_valid 为真时有意义** */
    /* 电量是否已知。
     *
     * 没有这一位的话，"0%" 同时表示"没电"和"还没读到"，表盘只能瞎猜。这正是
     * 之前那条假象链的来源：初值 100% → 首采失败 → 永久 0%。现在未知就是
     * 未知，表盘显示 "--%"。 */
    bool     battery_valid;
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
    W2_WATCHFACE_ANALOG = 0,   /* 官方指针表盘（原厂 wpanel/2 = a1_1，默认） */
    W2_WATCHFACE_DIGITAL,      /* 数字表盘（官方位图 + 文字叠加） */
    W2_WATCHFACE_SPORT,        /* 运动表盘 */
    W2_WATCHFACE_COUNT
} w2_watchface_id_t;

const w2_watchface_t *w2_watchface_get(w2_watchface_id_t id);
int  w2_watchface_switch(w2_watchface_id_t id);   /* 0=成功 */

/* 切到**下一张**表盘（循环 (cur+1) % W2_WATCHFACE_COUNT）。
 * 这是按键"短按换表盘"的唯一入口 —— 之前 main.c 调的是
 * w2_digital_face_next()，而数字表盘开机从未 init，那个函数第一句就
 * `if (scr == NULL) return;`，所以短按一直没反应。 */
void w2_watchface_next(void);

/* 当前表盘 id（切换后可用于显示/调试） */
w2_watchface_id_t w2_watchface_current(void);

/* ---- 堆快照（每次切换用 lv_mem_monitor() 采一次）----
 * LVGL 堆固定 64KB，表盘 init/deinit 不对称就会泄漏。反复切换电源键，用
 * 调试器看 w2_watchface_heap_free() 是否稳定回到同一量级即可判定。
 * 开机自检报告（W2_BOOT_REPORT）也会把这两个值写进 word49/word50。 */
uint32_t w2_watchface_heap_free(void);      /* 最近一次切换后的空闲字节数 */
uint8_t  w2_watchface_heap_used_pct(void);  /* 最近一次切换后的占用率（%） */
uint32_t w2_watchface_switch_count(void);   /* 累计切换次数 */

/* 表盘系统的启动与周期驱动（由 main.c 的主循环调用） */
void w2_watchface_init(void);      /* 创建并加载默认表盘 */
void w2_watchface_tick_1s(void);   /* 每秒驱动当前表盘的 update() */

#ifdef __cplusplus
}
#endif

#endif /* W2_WATCHFACE_H */
