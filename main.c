/*
 * W2 移植固件 — 主程序入口
 *
 * 启动流程：BSP 初始化 → HAL 初始化 → LVGL 初始化 → 表盘系统 → 主循环
 */
#include <stdio.h>

#include "w2_hal.h"
#include "hal/drivers/w2_sensor.h"
#include "apps/watchface/w2_watchface.h"
#include "hal/gnss/w2_gnss.h"

#include "lvgl/lvgl.h"

/* 由 port 层提供：linkit 版在 port/linkit/w2_port_linkit.c，
 * 仿真版在 port/sim/sim_main.c。两者都定义 w2_port_init()，分别完成
 * GNSS（NMEA/UART）与音频（A2DP sink）的接入。 */
void w2_port_init(void);

/* LVGL 显示/输入回调（在 port 层绑定） */
extern void w2_lvgl_disp_init(void);
extern void w2_lvgl_indev_init(void);

static lv_disp_draw_buf_t g_draw_buf;
static lv_color_t g_buf[W2_SCREEN_W * 10];   /* 10 行缓冲 */

static void lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    (void)drv;
    w2_display_flush(color_p, area->x1, area->y1,
                     area->x2 - area->x1 + 1, area->y2 - area->y1 + 1);
    lv_disp_flush_ready(drv);
}

/* 应用主流程：真机由 linkit_sdk 启动代码调用，仿真由 port/sim/sim_main.c
 * 的 main() 调用，因此不能是 static。 */
void w2_app_main(void)
{
    /* 0. 时间基准必须最先就绪：后面所有初始化都要靠它做延时 */
    w2_hal_time_init();

    /* 1. HAL 初始化 */
    w2_gpio_init();
    w2_i2c_init();
    w2_pmu_init();
    w2_display_init();

    /* 1.5 板级外设（GNSS/音频），由 port 层实现 */
    w2_port_init();

    /* 2. 传感器初始化 */
    w2_bmi160_init();
    w2_yas533_init();
    w2_mt2511_init();

    /* 3. LVGL 初始化 */
    lv_init();
    lv_disp_draw_buf_init(&g_draw_buf, g_buf, NULL, W2_SCREEN_W * 10);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = W2_SCREEN_W;
    disp_drv.ver_res = W2_SCREEN_H;
    disp_drv.flush_cb = lvgl_flush_cb;
    disp_drv.draw_buf = &g_draw_buf;
    lv_disp_drv_register(&disp_drv);

    /* 4. 表盘系统 */
    w2_watchface_init();

    /* 5. 主循环 */
    uint32_t last_tick = 0;
    uint32_t lv_last_ms = w2_hal_millis();
    for (;;) {
        uint32_t now = w2_hal_millis();

        /* LVGL 的心跳：lv_conf.h 里 LV_TICK_CUSTOM=0，必须由外部推进，
         * 否则所有 lv_timer 都不到期，界面永远不刷新。 */
        if (now != lv_last_ms) {
            lv_tick_inc(now - lv_last_ms);
            lv_last_ms = now;
        }
#ifdef W2_SIM
        /* 仿真：跑约 8 秒后主动退出，避免 PC 上死循环 */
        if (now >= 8000) { printf("[sim] 仿真运行约 8 秒后退出\n"); break; }
#endif
        lv_timer_handler();               /* 驱动 LVGL */

        /* GNSS：每轮都读串口，保证行装配不丢字节；解析结果留在驱动里 */
        w2_gnss_poll();

        if (now - last_tick >= 1000) {    /* 每秒 */
            last_tick = now;

            /* 汇总本秒所有状态变更，最后只提交一次 —— 因为
             * w2_watchface_set_state() 内部会触发 refresh()，提交多次就等于
             * 多次重绘；同理整段必须待在 1Hz 分支里，否则主循环每 5ms 就
             * 重绘一次整个表盘。 */
            w2_watch_state_t st = *w2_watchface_get_state();

            /* 合并最新定位结果 */
            const w2_gnss_fix_t *fix = w2_gnss_get_fix();
            if (fix) {
                st.gnss_fix  = fix->fix;
                st.latitude  = fix->latitude;
                st.longitude = fix->longitude;
                st.sats      = fix->sats;
            }

#ifdef W2_SIM
            /* 仿真：没有真实 RTC，用软件时钟把表盘时间走起来，用于验证
             * update() 的每秒刷新链路。
             * TODO(真机)：linkit port 层目前还没有把 MT2523 的 RTC 接进来，
             * 真机跑起来时 time 不会自增，需要补一个 w2_rtc_get() 之类的接口。
             * 传感器在仿真里是空实现，这里给步数递增 + 读一次电量，
             * 便于观察 refresh() 是否真的被调用。 */
            if (++st.second >= 60) {
                st.second = 0;
                if (++st.minute >= 60) {
                    st.minute = 0;
                    st.hour   = (uint8_t)((st.hour + 1) % 24);
                }
            }
            st.steps  += 3;
            st.battery = w2_pmu_get_battery();
#endif

            w2_watchface_set_state(&st);
            w2_watchface_tick_1s();

#ifdef W2_SIM
            /* 仿真：每秒打一行状态，便于肉眼确认各管线是否真的在跑 */
            const w2_watch_state_t *s = w2_watchface_get_state();
            printf("[sim] t=%4.1fs  %02d:%02d:%02d  steps=%lu  batt=%u%%  "
                   "gps=%s sats=%u\n",
                   now / 1000.0, s->hour, s->minute, s->second,
                   (unsigned long)s->steps, s->battery,
                   s->gnss_fix ? "FIX" : "---", s->sats);
#endif
        }
        w2_hal_delay_ms(5);
    }
}
