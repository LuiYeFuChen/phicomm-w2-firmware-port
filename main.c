/*
 * W2 移植固件 — 主程序入口
 *
 * 启动流程：BSP 初始化 → HAL 初始化 → LVGL 初始化 → 表盘系统 → 主循环
 */
#include <stdio.h>

#include "w2_hal.h"
#include "hal/drivers/w2_sensor.h"
#include "hal/drivers/w2_dbg.h"
#include "hal/drivers/w2_lcd.h"
#include "hal/drivers/w2_hub.h"
#include "hal/drivers/w2_charger.h"
#include "hal/drivers/w2_touch_it7258.h"
#include "apps/watchface/w2_watchface.h"
#include "apps/diag/w2_key_probe.h"
#include "apps/input/w2_button.h"
#include "apps/watchface/watchface_digital.h"
#include "hal/gnss/w2_gnss.h"

#include "lvgl/lvgl.h"

#ifdef W2_USB_LOG
#include "usb.h"            /* DEVSTATE_CONFIG / USB_Get_Device_State */
extern bool usb_init(void);
extern void usb_hisr(void);
extern void w2_usb_cmd_poll(void);
#endif

#ifdef W2_CLOCK_INIT
#include "hal_clock.h"
extern void SystemCoreClockUpdate(void);
/* flush 分段计时（定义在 w2_lcd_nt35350.c），用于定位 690ms/帧 的去向 */
extern volatile uint32_t g_flush_t_pixels;
extern volatile uint32_t g_flush_t_dsi;
extern volatile uint32_t g_flush_t_wait;
/* DSI 命令队列等待上限（20000=未降级 / 500=已降级）与累计失败次数 */
extern volatile uint32_t g_dsi_q_guard;
extern uint32_t w2_lcd_dcs_fail_count(void);
#endif

#ifdef W2_OFFICIAL_BOOT
/* 官方开机流程补齐：对照
 * third_party/linkit_sdk/project/mt2523_hdk/apps/headset_ref_design/src/main.c
 * 的 SystemClock_Config() + prvSetupHardware()。这些函数本就已由 Makefile
 * 的 SDK_HAL_SRC wildcard 编进固件，此前只是从未被调用。 */
#include "hal_pmu_wrap_interface.h"      /* pmu_init() */
#include "hal_flash.h"
#include "hal_nvic.h"
#include "hal_display_pwm.h"
#include "hal_mipi_tx_config_internal.h"
#include "hal_dvfs.h"                    /* hal_dvfs_init / target_cpu_frequency */
#include "hal_dcxo.h"                    /* hal_dcxo_init：26M 参考时钟（DSI PHY 依赖）*/
#include "hal_rtc.h"                     /* hal_rtc_init */
#include "mt2523.h"                      /* MIPI_TX_CFG_BASE */
#endif

/* 由 port 层提供：linkit 版在 port/linkit/w2_port_linkit.c，
 * 仿真版在 port/sim/sim_main.c。两者都定义 w2_port_init()，分别完成
 * GNSS（NMEA/UART）与音频（A2DP sink）的接入。 */
void w2_port_init(void);

/* USB CDC-ACM 日志通道（官方 usb_cdc_demo，无 RTOS 依赖）。
 * W2_USB_LOG 未定义时整段不编入，便于快速回退。 */
#ifdef W2_USB_LOG
extern void usb_boot_init(void);
#endif

/* LVGL 显示/输入回调（在 port 层绑定） */
extern void w2_lvgl_disp_init(void);
extern void w2_lvgl_indev_init(void);
extern void w2_cache_init(void);   /* T08：port/linkit/w2_cache.c */

/* USB CDC 诊断（W2_USB_LOG 打开时才有意义，落在报告 word65/66） */
static volatile uint32_t g_usb_init_rc;    /* usb_init() 是否返回 true */
static volatile uint32_t g_usb_state;      /* 枚举结束时的 USB 设备状态 */
static volatile uint32_t g_usb_hisr_cnt;   /* boot 阶段轮询次数 */

static lv_disp_draw_buf_t g_draw_buf;
/* LVGL 的绘制缓冲：**必须整屏一份、且放在非缓存 RAM**。
 *
 * 两个结论都是实机验证出来的：
 *   1) 放 .bss（链接脚本落在 VRAM 0x10000000，可缓存）时，CPU 写进 cache、
 *      LCD 的 DMA 读到的是旧内容全 0 → 屏幕只有 ROI 背景色。
 *      改到 .noncached_zidata（0x0 段）后缓冲才真的能被读到。
 *   2) 每块 10 行的分块推屏在实机上只出 ROI 背景色，而 320×16 的整条、
 *      320×320 的整屏都能正确显示 → 分块尺寸/几何有坑，整屏推是安全的。
 *      所以这里用整屏缓冲 + full_refresh，永远只发整屏一次。 */
static lv_color_t g_buf[W2_SCREEN_W * W2_SCREEN_H]
    __attribute__((section(".noncached_zidata"), aligned(32)));

/* 触摸：主循环 polling 的缓存点，LVGL read_cb 从这里取（不在回调里做 I2C）。 */
static w2_touch_point_t s_touch_pt;

/* LVGL 真正调用 flush 的次数。0 = LVGL 从来没刷新过（时基死了 / 屏幕没被
 * 标脏），非 0 = LVGL 在刷新，问题在图层送显那一层。 */
static volatile uint32_t g_lv_flush_cnt;

/* 上一次 flush 实际花了多少毫秒。这是"主循环为什么慢"的直接证据：
 * disp_drv.full_refresh=1 时每次都是整屏 320x320x2 = 205KB 走 DSI，
 * 如果这个数字是几百毫秒，主循环的一轮就被它拖住了。 */
static volatile uint32_t g_lv_flush_ms;

/* 历史最大 flush 耗时。诊断代码清掉之后，这一项是判断"刷新率是不是真的
 * 上来了"最直接的证据：稳态应该在 20~40ms 量级（整屏 205KB / DSI）。
 * 由自检报告 word46 落盘（见 W2_BOOT_REPORT）。 */
static volatile uint32_t g_lv_flush_ms_max;

/* 帧同步状态快照（取 w2_lcd_frame_sync_status()）。
 *
 * 为什么在主循环里每秒存一份，而不是只在报告里读：
 *   报告整段被 #ifdef W2_BOOT_REPORT 包着，默认镜像里不存在；但"同步到底
 *   生效没有"这个结论**在默认镜像里同样需要**（它就是决定要不要推翻时基
 *   方案的依据）。所以这里每秒无条件刷新一次，代价一次赋值：默认镜像可用
 *   调试器直接看这个变量，验证版镜像再把它写进报告 word51。
 *   取值：0=正常、1=时基死/计数不前进、2=连续超时（见 w2_lcd.h）。
 *   降级后每 300 帧会自愈重试，所以这个值**会变**，必须持续刷新而不是
 *   开机快照一次。 */
static volatile uint8_t g_fsync_status;

/* 帧同步累计降级次数快照（取 w2_lcd_fsync_degrade_count()）。
 *
 * 和 g_fsync_status 完全对称，理由也一样：报告的 word52 只在
 * #ifdef W2_BOOT_REPORT 里被赋值，默认镜像里那唯一的调用点不存在，
 * 于是 w2_lcd_fsync_degrade_count() 会被 --gc-sections 回收——"默认镜像
 * 可用调试器直接看"这条规矩就对它不成立了。
 * 这里每秒无条件存一份：默认镜像看 g_fsync_degrade_cnt，验证版写进 word52。
 * 判读：0/1 且状态回到 0 = 开机误判已自愈；持续增长 = 链路或时基真不稳。 */
static volatile uint16_t g_fsync_degrade_cnt;

/* ---- P0-A：主频快照 --------------------------------------------------
 * 在 w2_app_main() 的官方开机流程里升频之后立刻采，报告 word63/64 落盘用。
 * 做成全局（非 static）volatile：默认镜像没有 W2_BOOT_REPORT、不写报告，
 * 但调试器仍可直接看这两个变量；同时也避免 -Wunused-but-set-variable。
 *
 * 判读 g_cpu_freq_khz（hal_dvfs_get_cpu_frequency() 返回单位是 kHz）：
 *   208000 = 208MHz，升频正常；
 *   26000  = 26MHz，仍停在上电默认档 —— 4.2µs/像素 @26MHz 才解释得通
 *            430ms/帧 的逐像素循环，那才是最大的隐藏瓶颈。
 * SystemCoreClock 在本工程读回恒 0（没被 SystemCoreClockUpdate 正确更新），
 * 不能作为判据，所以必须走 DVFS API。
 * g_dvfs_target_rc：hal_dvfs_target_cpu_frequency() 的 hal_dvfs_status_t
 * 返回码，0=HAL_DVFS_STATUS_OK，负数=升频失败。 */
volatile uint32_t g_cpu_freq_khz;
volatile int32_t  g_dvfs_target_rc;

/* ---- USB CDC 初始化（正常开机路径与低电静置模式共用）----
 * 原来这段内联在 w2_app_main() 里；低电静置充电模式也需要一模一样的
 * CDC 通道（STAT?/BATT? 是充电期间唯一的观测面），提取成函数避免两处
 * 漂移。行为与原内联代码逐行一致。 */
#ifdef W2_USB_LOG
static void w2_usb_bring_up(void)
{
    __asm volatile ("cpsie f" ::: "memory");

    g_usb_init_rc = usb_init() ? 1u : 0u;
    g_usb_hisr_cnt = 0u;
    if (g_usb_init_rc) {
        /* 上限 60000 次（demo 用 103000）；每轮喂狗，避免 WDT 在枚举等待
         * 期间把板子复位。超时也不阻塞启动，报告里能看到实际状态。 */
        for (g_usb_hisr_cnt = 0u;
             g_usb_hisr_cnt < 60000u &&
             USB_Get_Device_State() != DEVSTATE_CONFIG;
             g_usb_hisr_cnt++) {
            usb_hisr();
            if ((g_usb_hisr_cnt & 0x3FFu) == 0u) {
                w2_dbg_feed();
            }
        }
    }
    g_usb_state = (uint32_t)USB_Get_Device_State();
}
#endif

/* ==================================================================
 * 【W2_LOWBATT_GUARD】低电静置充电门（Makefile 默认开）
 *
 * 问题：官方固件在电池过放时保持"关机充电"（CPU 不跑、屏不亮、纯充电，
 * 充到安全电压才开机）。我们此前插 USB → bootloader → 立即全负载开机
 * （208MHz + 背光 + 传感器轨常开），过放电池的充电电流被负载拉穿关机
 * 阈值 → 硬件掉电 → BROM → 再开机 → 死循环。真机现象：USB 反复
 * "枚举几秒→消失→再枚举"，电量永远充不上去。
 *
 * 门的位置：w2_app_main() 里 hal_clock/cache/WDT/日志就绪之后、
 * W2_OFFICIAL_BOOT 板级初始化之前 —— 比一切重负载（DVFS 升频、背光
 * PWM、PMU LDO 组、传感器轨）都早。PMU 寄存器此刻可访问：PMIC 初始化
 * 由 bootloader 完成（见 W2_OFFICIAL_BOOT 注释）。
 *
 * 行为：电压 < 3500mV（或读不出）→ 进入静置充电循环：
 *   · CPU 停在 26MHz 默认档（不调 DVFS），屏不亮（显示/背光全跳过），
 *     传感器轨不开（GPIO22 不拉高）、不跑 I2C 普查、不跑 hub、不开 LVGL；
 *   · 极简循环：每秒采一次电压 + 喂狗 + CDC 轮询照常（STAT? 带
 *     lowbatt=1、BATT? 可查电压/百分比）；
 *   · 连续 3 秒 ≥3500mV → 软件复位，重新走全功能开机（门只在开机
 *     最前面判一次，正常路径行为完全不变）。
 *
 * 电压读取用 hal_charger_meter 原始通道（median of 3），不过
 * w2_pmu_get_battery_mv() 的 3 点滤波/缓存 —— 门前置时滤波还没建立，
 * 而且门不能依赖滤波的有效性语义。w2_port_linkit.c 的电量计逻辑零改动。
 *
 * 回退：make W2_LOWBATT_GUARD=0。
 * ================================================================== */
static volatile uint8_t s_lowbatt_mode;   /* 1 = 正处于低电静置充电模式 */

/* STAT? 查询口：无条件编译（命令模块始终可引用），门关闭时恒 0 */
uint32_t w2_stat_lowbatt(void)
{
    return (uint32_t)s_lowbatt_mode;
}

#if defined(W2_LOWBATT_GUARD) && !defined(W2_SIM)
#include "hal_charger.h"   /* hal_charger_meter_init / ..._get_battery_voltage_sense */
#include "hal_wdt.h"       /* hal_wdt_software_reset：电压恢复后正常重启 */

#define W2_LOWBATT_RELEASE_MV  3500   /* 释放阈值（主理人定） */
#define W2_LOWBATT_HOLD_RUNS   3      /* 连续 N 秒达标才复位，防单次噪声 */

/* 原始电压：连采 3 次（间隔 20ms）取中值，抗单次 ADC 毛刺。
 * 直读 hal_charger_meter 通道，不经 w2_pmu_get_battery() 的滤波窗口
 * （理由见上）。失败返回 -1，上层按"不释放"处理。 */
static int32_t w2_lowbatt_median_mv(void)
{
    int32_t v[3];
    int32_t t;
    int     i, j;

    for (i = 0; i < 3; i++) {
        v[i] = -1;
        (void)hal_charger_meter_get_battery_voltage_sense(&v[i]);
        if (i < 2) {
            w2_hal_delay_ms(20u);
        }
    }
    for (i = 0; i < 2; i++) {
        for (j = 0; j < 2 - i; j++) {
            if (v[j] > v[j + 1]) {
                t    = v[j];
                v[j] = v[j + 1];
                v[j + 1] = t;
            }
        }
    }
    return v[1];
}

/* 低电静置充电循环：只做 PMU（保供电/电量计）、毫秒时基、CDC、喂狗。
 * 不返回 —— 唯一出口是电压恢复后的 hal_wdt_software_reset()。 */
static void w2_lowbatt_charge_loop(void)
{
    uint32_t ok_runs = 0u;
    uint32_t last_ms;

    s_lowbatt_mode = 1u;

    /* 毫秒时基：w2_hal_time_init() 幂等（内部 GPT init 重复调返回
     * PORT_USED 被忽略），正常路径随后再调一次无影响。 */
    w2_hal_time_init();

    /* PMU 最小集：PWRHOLD 保供电 + 电源键配置 + sleep manager（usb_init
     * 的前置）+ 电量计。本循环不返回，所以不存在"初始化两次"的冲突；
     * OFFICIAL_BOOT 里的 hal_nvic_init() 在此路径不会执行，电源键中断
     * 不会被重置。 */
    w2_pmu_init();

    /* 充电管理：静置模式能否把电充进来的命门 —— 16s 看门狗不喂 PMIC
     * 强制断充，与全负载开机同样适用。配置（电流档/CV/使能）在插着
     * 时立即做，未插则由下面的 service 检测到插入再配。 */
    w2_charger_init();

#ifdef W2_USB_LOG
    /* CDC 照常可用：STAT?/BATT? 是静置期间唯一的观测面 */
    w2_usb_bring_up();
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("[w2] LOWBATT: under-voltage, quiet charge mode "
           "(STAT?/BATT? available)\r\n");
#endif

    last_ms = w2_hal_millis();
    for (;;) {
        w2_dbg_feed();                    /* 硬约束：循环必须喂狗 */

#ifdef W2_USB_LOG
        usb_hisr();                       /* 维持 USB 枚举/传输 */
        w2_usb_cmd_poll();                /* STAT?/BATT?/DTR 复位全部可用 */
#endif

        {
            uint32_t now = w2_hal_millis();

            if ((uint32_t)(now - last_ms) >= 1000u) {
                int32_t mv;

                last_ms = now;
                (void)w2_pmu_get_battery();   /* 喂电量滤波，BATT? 才有数 */

                /* 充电服务：喂 16s 看门狗 + 插拔检测。静置模式电压能否
                 * 上升全靠它（看门狗断充 = 静置也白充）。 */
                w2_charger_service_1hz();

                mv = w2_lowbatt_median_mv();
                if (mv >= W2_LOWBATT_RELEASE_MV) {
                    ok_runs++;
                    if (ok_runs >= W2_LOWBATT_HOLD_RUNS) {
                        /* 充够了：软复位，重新走全功能开机（门会再判一次） */
                        hal_wdt_software_reset();
                    }
                } else {
                    ok_runs = 0u;             /* 回落即清零，重新计连击 */
                }
            }
        }
        w2_hal_delay_ms(20u);
    }
}

/* 开机门：低于阈值/读失败 → 静置充电（不返回）；电量足够 → 返回正常开机 */
static void w2_lowbatt_gate(void)
{
    int32_t mv;

    /* 电量计是纯 PMU 寄存器配置（ZCV/BATON_TDET_EN，极轻且幂等），
     * 不需要 pmu_init() 先行；PMU 寄存器可访问性由 bootloader 的
     * PMIC 初始化保证。 */
    w2_hal_time_init();                    /* 采样间隔需要毫秒时基（幂等） */
    (void)hal_charger_meter_init();
    mv = w2_lowbatt_median_mv();

    if (mv >= W2_LOWBATT_RELEASE_MV) {
        return;                            /* 电量足够：正常开机 */
    }
    w2_lowbatt_charge_loop();              /* 不返回 */
}
#endif /* W2_LOWBATT_GUARD && !W2_SIM */

/* LVGL 触摸 read_cb（LVGL 8.x）：只读主循环刷新好的缓存点。
 * 坐标来自裸机 IT7258 polling 驱动，不需要 EINT/FreeRTOS。 */
static void w2_touch_indev_read(lv_indev_drv_t *drv, lv_indev_data_t *data)
{
    w2_touch_point_t pt;
    bool pressed = w2_touch_read(&pt);

    (void)drv;
    data->state = pressed ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
    data->point.x = pt.x;
    data->point.y = pt.y;
}

static void lvgl_flush_cb(lv_disp_drv_t *drv, const lv_area_t *area, lv_color_t *color_p)
{
    uint32_t t0 = w2_hal_millis();

    (void)drv;
    g_lv_flush_cnt++;
    w2_display_flush(color_p, area->x1, area->y1,
                     area->x2 - area->x1 + 1, area->y2 - area->y1 + 1);
    g_lv_flush_ms = (uint32_t)(w2_hal_millis() - t0);
    if (g_lv_flush_ms > g_lv_flush_ms_max) {
        g_lv_flush_ms_max = g_lv_flush_ms;
    }
    lv_disp_flush_ready(drv);
}

/* ---------------- 开机时间初值 ----------------
 * RTC 从未被设置过（读到 2000-01-01 00:00:00）时写这套值。
 * 集中成宏，是为了"要改时间就改这一处"，而不是在逻辑里翻常量。
 *
 * 10:10:30 不是随手写的：这是钟表行业拍样品照的经典角度，三根针呈 "V" 字
 * 张开，能一眼看出指针是否都正确地从中心发出；也不像 12:00:00 那样三针完全
 * 重叠、看不出问题。
 *
 * weekday 按 w2_hal.h 的约定：**0=周日, 1=周一 … 6=周六**。
 * 2026-11-06 是周五 → 5。 */
#define W2_BOOT_TIME_YEAR   2026u
#define W2_BOOT_TIME_MON    11u
#define W2_BOOT_TIME_DAY    6u
#define W2_BOOT_TIME_HOUR   10u
#define W2_BOOT_TIME_MIN    10u
#define W2_BOOT_TIME_SEC    30u
#define W2_BOOT_TIME_WEEK   5u

/* 电量采样周期。10 秒：对"看电量"这个用途足够，又能避免和 RTC / 按键
 * 抢 PMU 寄存器访问（AUXADC 读电压要切通道并等转换）。 */
#define W2_BATT_PERIOD_MS   10000u

/* ==================================================================
 * 开机自检报告（Bring-up self test report）
 *
 * 目的：在不依赖屏幕的前提下，客观地证明
 *   ① 设备上跑的是"这一次编译出来的镜像"（构建指纹）
 *   ② 同一镜像确实被反复启动执行（启动计数自增）
 *   ③ 各外设模块初始化的真实结果（逐项 pass/fail）
 *   ④ 执行到了第几步（掉电/复位后仍能看出卡点）
 *
 * 通道：写 flash 独立扇区 0x08063000，复位后用 BROM READ32 读回。
 * 每完成一项就整体重写一次，所以即使后面某项卡死，报告也停在卡死前那一步。
 * ================================================================== */
/* 报告放在 3.5MB 处单独一个擦除块：之前放 0x63000，和诊断块 0x61000/0x62000
 * 落进同一个物理擦除块，后写的诊断块会把报告擦掉（实测踩过）。 */
#define W2_RPT_OFFSET   0x00380000u    /* 相对 flash 基址的偏移 → 绝对 0x08380000 */
#define W2_RPT_MAGIC    0x57325250u    /* "W2RP" */
#define W2_RPT_END      0x454E4421u    /* "END!" */
/* 报告长度从 64 扩到 68 个 word（256 → 272 字节，仍在同一个 4K 擦除块内，
 * 与 W2_PMU_OFFSET=0x00390000 的 PMU 快照不重叠）。
 *   word63 = 实际主频 kHz（hal_dvfs_get_cpu_frequency 读回值，P0-A）
 *   word64 = hal_dvfs_target_cpu_frequency(208000, ...) 的返回码
 *   word65/66 = 预留
 *   word67 = W2_RPT_END「结束标记」
 * 原来 END 固定在 word63，且被 tools/brom_read_report.py 校验；现在 word63
 * 要让给主频，END 挪到最后一个 word，用 W2_RPT_END_WORD 自适应，
 * 以后再扩报告长度也不用改 rpt_flush()。 */
#define W2_RPT_WORDS    68u
#define W2_RPT_END_WORD (W2_RPT_WORDS - 1u)

/* ==================================================================
 * 【开关】W2_BOOT_REPORT —— 开机自检报告
 *
 * 默认**不定义**（在 Makefile 里以注释形式保留开关）。原因：
 *   1) 它在开机路径上连做 6~7 次 flash 擦写 + 一整轮 0x08..0x77 的
 *      GPIO 位翻转 I2C 扫描，肉眼可见地把"屏亮起来"推迟好几秒；
 *   2) 每项一写，等于每次上电都在磨损同一个 flash 扇区；
 *   3) bring-up 阶段已经结束，这些数现在有屏幕可以直接看。
 * 需要再做一次客观自检（无屏读回）时，加 -DW2_BOOT_REPORT 即可。
 * ================================================================== */
#ifdef W2_BOOT_REPORT

static uint32_t g_rpt[W2_RPT_WORDS];

/* 报告里"晚到"的几项：LVGL 的 flush 耗时、电池首次读数、LVGL 堆快照，
 * 都要等主循环跑起来之后才有值，所以先存在这里，开机 3 秒后统一补写一次
 * （见 rpt_update_late）。 */
static uint32_t s_rpt_flush_ms_max;
/* 报告定期回写用（见主循环里的 W2_BOOT_REPORT 块）。
 * 起因：rpt_update_late() 原来只在开机 3 秒调一次，而"按键事件数""表盘切换
 * 次数"这些量只有用户上手操作之后才会变 —— 3 秒那次读到的永远是 0，
 * 于是 crc 报告看起来像"按键一次都没到软件"，其实是采样点错了。
 * 现在改成：按键事件数变化时立即回写，否则每 30 秒保底一次，
 * 最小间隔 3 秒（擦写 NOR 会让 XIP stall，不能连按连写）。 */
static uint32_t s_rpt_write_ms;
static uint32_t s_rpt_pwrkey_ev;
static int32_t  s_rpt_batt_mv;
static uint32_t s_rpt_batt_pct;
static bool     s_rpt_batt_valid;

static uint32_t rpt_build_id(void)
{
    const char *s = "W2PORT|" __DATE__ "|" __TIME__;
    uint32_t h = 2166136261u;                  /* FNV-1a */

    while (*s != '\0') {
        h ^= (uint32_t)(uint8_t)(*s++);
        h *= 16777619u;
    }
    return h & 0x7FFFFFFFu;                    /* 避开 0/0xFFFFFFFF 便于判读 */
}

static void rpt_flush(uint32_t step)
{
    g_rpt[3]  = step;
    g_rpt[W2_RPT_END_WORD] = W2_RPT_END;   /* END 在最后一个 word，word63 让给主频 */
    /* 擦和写之间也喂一次狗：擦除 NOR 期间 CPU 是在 SFI 控制器上等，
     * 喂不进去；把喂狗点放在两次操作之间能把"连续两个长操作"拆开，
     * 降低撞上看门狗周期的概率（w2_dbg.h 里记过擦写导致的复位）。
     * 注意返回值**一律不看**：写不进去只会让报告内容陈旧，绝不能因此
     * 改变启动流程 —— 报告是旁路，不是前置条件。 */
    hal_flash_erase(W2_RPT_OFFSET, HAL_FLASH_BLOCK_4K);
    w2_dbg_feed();
    hal_flash_write(W2_RPT_OFFSET, (const uint8_t *)g_rpt,
                    W2_RPT_WORDS * 4u);
    w2_dbg_feed();
}

/* I2C 总线扫描：0x08..0x77 逐个探，每条总线各存 4 个 32 位位图。
 * 这是区分"总线上根本没有器件"和"器件在但我们的驱动写错了"的最快判据；
 * 三条总线分开存，是为了回答"传感器到底挂在哪条 I2C 上"。 */
static void rpt_i2c_scan(void)
{
    uint32_t bus;

    for (bus = 0; bus < 3u; bus++) {
        uint32_t bitmap[4];
        uint32_t cnt;
        uint32_t i;

        if (bus == 1u) {
            /* I2C1 在 W2 上没有引出（候选脚全被别的功能占了），跳过，
             * 免得对着悬空总线发命令把 HAL 的死循环卡住 */
            for (i = 0; i < 4u; i++) {
                g_rpt[18u + 4u + i] = 0;
            }
            continue;
        }

        cnt = w2_i2c_bb_scan((uint8_t)bus, bitmap, 4u);
        for (i = 0; i < 4u; i++) {
            g_rpt[18u + bus * 4u + i] = bitmap[i];
        }
        g_rpt[30] |= (cnt & 0xFFu) << (bus * 8u);   /* 每条总线命中数，8 位一格 */
    }
    g_rpt[15] = (uint32_t)w2_i2c_active_bus();      /* 实际选中哪条总线 */
    g_rpt[14] = g_rpt[30] & 0xFFu;                  /* 兼容旧读法：总线0命中数 */
}

/* PMU 快照：把 MT6385 的 0x00..0xFF 共 256 个寄存器整批写进 flash，
 * 用来和原厂固件运行态的快照（docs/atci_官方PMU寄存器.json）逐字节对比。
 * 电源轨配错是"传感器总线悬空 / 屏幕不亮"最可能的共同根因，必须有个客观对照。 */
#define W2_PMU_OFFSET   0x00390000u    /* 相对基址偏移 → 绝对 0x08390000 */
#define W2_PMU_MAGIC    0x554D5057u    /* "WPMU" */
#define W2_PMU_COUNT    256u

static void rpt_pmu_dump(void)
{
    static uint8_t buf[4u + W2_PMU_COUNT];
    uint32_t i;

    buf[0] = (uint8_t)(W2_PMU_MAGIC & 0xFFu);
    buf[1] = (uint8_t)((W2_PMU_MAGIC >> 8) & 0xFFu);
    buf[2] = (uint8_t)((W2_PMU_MAGIC >> 16) & 0xFFu);
    buf[3] = (uint8_t)((W2_PMU_MAGIC >> 24) & 0xFFu);
    for (i = 0; i < W2_PMU_COUNT; i++) {
        buf[4u + i] = (uint8_t)pmu_get_register_value((unsigned short int)i, 0xFF, 0);
    }

    hal_flash_erase(W2_PMU_OFFSET, HAL_FLASH_BLOCK_4K);
    hal_flash_write(W2_PMU_OFFSET, buf, sizeof(buf));
}

static void w2_report_run(void)
{
    uint32_t prev[2] = { 0xFFFFFFFFu, 0xFFFFFFFFu };
    uint32_t i;

    for (i = 0; i < W2_RPT_WORDS; i++) {
        g_rpt[i] = 0;
    }

    /* 先读上一次的报告头（必须在擦除之前）：word0=魔数, word1=启动计数 */
    hal_flash_read(W2_RPT_OFFSET, (uint8_t *)prev, sizeof(prev));

    g_rpt[0] = W2_RPT_MAGIC;
    g_rpt[1] = (prev[0] != W2_RPT_MAGIC || prev[1] == 0u ||
                prev[1] == 0xFFFFFFFFu) ? 1u : (prev[1] + 1u);
    g_rpt[2] = rpt_build_id();
    /* word4 保留 SystemCoreClock 原样：本工程里它读回恒 0（没有被
     * SystemCoreClockUpdate 正确更新过），**不能**拿它判断主频。真正可信的
     * 主频在 word63（hal_dvfs_get_cpu_frequency 读回值，见 P0-A）。 */
    g_rpt[4] = (uint32_t)SystemCoreClock;
    /* word63/64：主频与升频 API 返回码。快照在 w2_app_main() 的官方开机
     * 流程里采（升频之后立刻读），报告只是把它落盘。
     * 判读 word63：208000 = 208MHz 正常；26000 = 仍停在 26MHz 默认档，
     * 那才是 4.2µs/像素、430ms/帧 的真正瓶颈。
     * 判读 word64：0 = HAL_DVFS_STATUS_OK，负数 = 升频失败。 */
    g_rpt[63] = g_cpu_freq_khz;
    g_rpt[64] = (uint32_t)g_dvfs_target_rc;
    g_rpt[16] = w2_gpio_applied_count();       /* 引脚表套用了多少个脚（期望 49） */
    g_rpt[17] = w2_i2c_live_bus_mask();        /* 哪些 I2C 控制器 init 成功 */
    g_rpt[31] = w2_i2c_up_bus_mask();          /* 哪些总线的 SCL/SDA 自检为空闲高 */
    g_rpt[34] = w2_i2c_idle_levels(0u);        /* I2C0 空闲电平 bit1=SCL bit0=SDA */
    g_rpt[35] = w2_i2c_idle_levels(2u);        /* I2C2 同上 */
    /* 判别实验：同一条线在 "无上下拉 / 内部上拉(1,0,1) / 内部下拉(1,1,1)" 下的电平。
     * 无上下拉就是高 → 外部上拉正常；只有内部上拉才变高 → 外部上拉那路电源没开；
     * 三种都拉不高 → 有器件把线按住，需要总线恢复（打 9 个时钟）。 */
    g_rpt[36] = w2_i2c_line_test(0u, 1u, 0u, 1u);   /* I2C0 + 内部上拉 */
    g_rpt[37] = w2_i2c_line_test(2u, 1u, 0u, 1u);   /* I2C2 + 内部上拉 */
    g_rpt[38] = w2_i2c_line_test(0u, 1u, 1u, 1u);   /* I2C0 + 内部下拉 */
    g_rpt[39] = w2_i2c_line_test(2u, 1u, 1u, 1u);   /* I2C2 + 内部下拉 */
    g_rpt[40] = w2_gpio_loopback_test(46u);    /* 回环自检：读引脚这条链路可信吗 */
    g_rpt[41] = w2_gpio_loopback_test(45u);
    g_rpt[42] = w2_gpio_loopback_test(24u);    /* 24 是输入脚，换个方向再验一次 */
    /* 显示链路的硬证据：如果 DSI 包大小寄存器仍然是 0，说明 apply_setting()
     * 根本没走到写 PSCON 那一步（格式码不被识别），长包必然发不完。 */
    g_rpt[43] = w2_lcd_pscon();                /* bit0..13=DSI_PS_WC, bit15..16=PS_SEL */
    g_rpt[44] = w2_lcd_roicon();               /* bit5..3=输出格式码, bit31=EN0 */
    g_rpt[45] = (uint32_t)w2_lcd_apply_rc();   /* 0=OK，其它=格式被 default 挡掉 */
    rpt_flush(1u);                             /* 走到这里 = 主流程已启动 */

    rpt_i2c_scan();                            rpt_flush(2u);

    g_rpt[5]  = w2_bmi160_init() ? 1u : 0u;
    g_rpt[32] = ((uint32_t)w2_bmi160_addr() << 8) | (uint32_t)w2_bmi160_chipid();
    g_rpt[33] = (uint32_t)w2_bmi160_bus();
    rpt_flush(3u);
    g_rpt[6]  = w2_yas533_init() ? 1u : 0u;    rpt_flush(4u);
    g_rpt[7]  = w2_mt2511_init() ? 1u : 0u;    rpt_flush(5u);

    /* flash 自检：写已知图样再读回比对（读的就是刚写进去的报告本身） */
    {
        uint32_t rb[2] = { 0, 0 };
        hal_flash_read(W2_RPT_OFFSET, (uint8_t *)rb, sizeof(rb));
        g_rpt[8] = (rb[0] == W2_RPT_MAGIC && rb[1] == g_rpt[1]) ? 1u : 0u;
    }
    g_rpt[9] = 1u;                             /* 自检流程完整跑完 */
    rpt_flush(6u);

    rpt_pmu_dump();                            /* 最后再存一份 PMU 快照 */
}

/* 开机报告里有几项必须等"跑起来"才有值：
 *   word46 = LVGL 单次 flush 的历史最大耗时（ms）
 *            → 判断"刷新率是不是真的上来了"的唯一硬指标；
 *   word47 = 电池电压首次读数（mV）
 *   word48 = 对应百分比（**0xFFFFFFFF = 未知**，不要按 0% 读）
 *            → 判断"电量到底读没读对"，比看百分比更可靠（分段表可能错，
 *              mV 不会）；
 *   word49 = LVGL 空闲堆（字节）  word50 = 表盘切换次数
 *   word51 = 帧同步状态：0=正常、1=时基死/计数不前进、2=连续超时后降级
 *            （见 w2_lcd.h 的 W2_LCD_FSYNC_*；非 0 表示 flush 结尾那次
 *              FRAME_DONE 等待已被永久关闭）
 * 这几项在主循环里才拿到，所以开机 3 秒时补写一次。写 flash 会 stall CPU，
 * 所以全程只做**一次**，并且前后都喂狗。 */
static void rpt_update_late(uint32_t step)
{
    /* 前置条件：开机那轮报告必须真的写进去过（word8 是"写已知图样再读回
     * 比对"的自检结果）。若那时就读不回来，说明这个 flash 扇区不可用
     * （擦写失败/XIP stall），此时**再擦一次只会把启动流程暴露在同一个
     * 风险里，收益是 0** —— 直接放弃，报告停在开机那一版。
     * 这是运行期唯一一次 flash 擦写，必须"能不做就不做"。 */
    if (g_rpt[8] != 1u) {
        return;
    }
    g_rpt[46] = s_rpt_flush_ms_max;
    g_rpt[47] = (uint32_t)s_rpt_batt_mv;
    g_rpt[48] = s_rpt_batt_valid ? s_rpt_batt_pct : 0xFFFFFFFFu;
    /* word49/50：LVGL 堆快照 + 切换次数。
     * 反复切换表盘后再上电看这两个值 —— free 应该稳定回到同一量级，
     * 持续下降就是 64KB 堆泄漏（表盘 deinit 漏删对象）。 */
    g_rpt[49] = w2_watchface_heap_free();
    g_rpt[50] = w2_watchface_switch_count();
    g_rpt[51] = (uint32_t)g_fsync_status;
    /* word52：累计降级次数。判读：
     *   0     = 一次都没降级过（同步一直好）；
     *   1~2   = 开机早期面板未稳，已自愈（状态位应回到 0），不用管；
     *   持续涨 = 链路/时基真的不稳，要按 word51 的原因处理。
     * 读的是主循环每秒刷新的快照，与 word51 保持同一种处理方式
     * （这样默认镜像和验证版看到的是同一份数据）。 */
    g_rpt[52] = (uint32_t)g_fsync_degrade_cnt;
    /* word53：电源键中断事件累计数。
     *   0 = PMU PWRKEY 中断通路完全没起来（按键永远无效）；
     *  >0 = 中断在跑，按键事件确实进到了软件，问题只可能在去抖或分发层。
     * 这一条是区分"硬件没给事件"和"软件没处理"的唯一客观依据。 */
    g_rpt[53] = w2_pwrkey_event_count();
    /* word54：当前表盘 id（0=指针 1=数字 2=运动）。
     * 这是"按键到底有没有生效"最直接的证据：用户短按后这个值应变化；
     * 如果一直是 0，说明 on_power_key() 根本没被调用。
     * 原本这里放 SystemCoreClock，实测读回恒 0（该变量没被
     * SystemCoreClockUpdate 更新过），没有诊断价值，换掉。 */
    g_rpt[54] = (uint32_t)w2_watchface_current();
    /* word55：最近一次 flush 耗时（不是历史最大值）。
     * word46 是 max，开机头 3 帧那两次 993ms 的 TE/idle 空转会永远留在里面，
     * 光看它无法判断"降级之后到底快没快"。这一位是瞬时值，
     * 用来验证性能优化是否真的生效：期望从 993 降到 50 以下。 */
    g_rpt[55] = g_lv_flush_ms;
    /* word56/57/58：flush 三段耗时（像素预处理 / DSI 送显 / FRAME_DONE 等待）。
     * 三者之和 ≈ word55。用它们给"690ms 花在哪"定罪，不再靠猜：
     *   pixels 大 → 逐像素圆裁剪是瓶颈（已做行级优化，仍大就查表化）
     *   dsi    大 → apply_setting / CASET / 发 0x2C 里有隐藏等待
     *   wait   大 → FRAME_DONE 每帧等满 50ms 却仍被调用很多次 */
    g_rpt[56] = g_flush_t_pixels;
    g_rpt[57] = g_flush_t_dsi;
    g_rpt[58] = g_flush_t_wait;
    /* word59/60：DSI 命令队列等待的自适应上限与累计失败次数。
     * 20000 = 还没降级（每帧仍烧 8 万次外设读）；500 = 已降级。
     * 顺带修掉了 send_queue 里 guard-- 下溢导致 ok 恒真的老 bug，
     * 所以 dcs_fail 现在才会真的涨，可以据此确认 CMD_DONE 到底来不来。 */
    g_rpt[59] = g_dsi_q_guard;
    g_rpt[60] = w2_lcd_dcs_fail_count();
    /* word61/62：累计 flush 次数 + 运行时长(ms)，用来算"每秒刷几次"。
     * 如果一秒刷了十几次，那除了让单次变快，还应该压刷新频率
     * （表盘内容本来每秒才变一次）。 */
    g_rpt[61] = g_lv_flush_cnt;
    g_rpt[62] = w2_hal_millis();
    /* word65/66：USB CDC 枚举诊断。
     *   word65 = usb_init() 返回码(1=OK) | (USB 设备状态 << 8)
     *   word66 = boot 阶段 usb_hisr 轮询次数（60000 = 没枚举成功、跑满上限）
     * DEVSTATE_CONFIG = 3（usb.h 枚举：DEFAULT=0 / SET_ADDRESS=1 /
     * ADDRESS=2 / CONFIG=3）；读到 3 就说明主机已完成配置。 */
    g_rpt[65] = g_usb_init_rc | (g_usb_state << 8);
    g_rpt[66] = g_usb_hisr_cnt;
    w2_dbg_feed();
    rpt_flush(step);
    w2_dbg_feed();
}

#endif /* W2_BOOT_REPORT */

/* ---------------- 校准图 ----------------
 * 表盘已经能画出来了（实机看到 GPS / 20:08），但颜色和几何还需要核对。
 * 这张图一次回答四件事：
 *   1) 8 条标准彩条顺序对不对 → 判定 R/B 是否互换、565 通道顺序
 *   2) 四角白块在不在正确角落 → 判定是否镜像 / 旋转 180°
 *   3) 中心十字在不在正中   → 判定 ROI 偏移与行/列是否填反
 *   4) 白条白不白           → 判定亮度/对比度（背光拉到最大）
 * 彩条从左到右：白 黄 青 绿 品红 红 蓝 黑（各 40px 宽）
 */
/* 标定/几何屏只在对应宏打开时被调用，平时保留代码但标成 unused，
 * 免得每次换功能都冒两条 -Wunused-function。 */
static void w2_calib_screen(void) __attribute__((unused));
static void w2_calib_screen(void)
{
    lv_obj_t *s = lv_obj_create(NULL);
    lv_obj_t *o;
    int i;

    lv_obj_set_style_bg_color(s, lv_color_black(), 0);
    lv_obj_set_style_bg_opa(s, LV_OPA_COVER, 0);

    /* ---- 同心圆：320 屏幕中心在 (160,160)，半径 150 / 120 / 80 ----
     * 最外圈刚好内切 320×320。它完整可见 ⇒ 有效显示直径 ≥300；
     * 被削掉 ⇒ 有效直径更小，后续所有界面都要按更小的安全区排版。 */
    static const int16_t ring_d[3] = { 300, 240, 160 };
    for (i = 0; i < 3; i++) {
        o = lv_obj_create(s);
        lv_obj_remove_style_all(o);
        lv_obj_set_size(o, ring_d[i], ring_d[i]);
        lv_obj_set_pos(o, (320 - ring_d[i]) / 2, (320 - ring_d[i]) / 2);
        lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_border_width(o, 2, 0);
        lv_obj_set_style_border_color(o, lv_color_white(), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    }

    /* ---- 十字：贯穿整个 320×320，用来判断圆心是否居中、有无偏移 ---- */
    o = lv_obj_create(s);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, 0, 159);
    lv_obj_set_size(o, 320, 2);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x808080), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);

    o = lv_obj_create(s);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, 159, 0);
    lv_obj_set_size(o, 2, 320);
    lv_obj_set_style_bg_color(o, lv_color_hex(0x808080), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);

    /* ---- 四个正方向刻度（半径 145 处，长 20px）：判断圆边上是否被裁 ---- */
    static const int16_t tick[4][2] = {
        {152, 15}, {152, 285}, {15, 152}, {285, 152}   /* 上 下 左 右 */
    };
    for (i = 0; i < 4; i++) {
        o = lv_obj_create(s);
        lv_obj_remove_style_all(o);
        if (i < 2) {
            lv_obj_set_size(o, 16, 20);
        } else {
            lv_obj_set_size(o, 20, 16);
        }
        lv_obj_set_pos(o, tick[i][0], tick[i][1]);
        lv_obj_set_style_bg_color(o, lv_color_hex(0x00FF00), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }

    /* ---- 四个对角刻度（45°，半径为 145 时偏移约 103）：测对角方向 ---- */
    static const int16_t diag[4][2] = {
        {57, 57}, {239, 57}, {57, 239}, {239, 239}
    };
    for (i = 0; i < 4; i++) {
        o = lv_obj_create(s);
        lv_obj_remove_style_all(o);
        lv_obj_set_size(o, 12, 12);
        lv_obj_set_pos(o, diag[i][0], diag[i][1]);
        lv_obj_set_style_bg_color(o, lv_color_hex(0xFF8000), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }

    /* ---- 中心点 + 四色小块（顺便核对颜色通道）---- */
    o = lv_obj_create(s);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, 154, 154);
    lv_obj_set_size(o, 12, 12);
    lv_obj_set_style_bg_color(o, lv_color_white(), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, LV_RADIUS_CIRCLE, 0);

    static const uint32_t quad[4] = { 0xFF0000u, 0x00FF00u, 0x0000FFu, 0xFFFFFFu };
    for (i = 0; i < 4; i++) {
        o = lv_obj_create(s);
        lv_obj_remove_style_all(o);
        lv_obj_set_size(o, 40, 40);
        lv_obj_set_pos(o, 160 - 120 + (i % 2) * 200, 160 - 60 + (i / 2) * 90);
        lv_obj_set_style_bg_color(o, lv_color_hex(quad[i]), 0);
        lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    }

    /* ---- 文字：位置覆盖上下左右，判断是否被圆边裁掉 ---- */
    static const char *txt[4] = { "TOP", "BOTTOM", "W2", "320" };
    static const int16_t tpos[4][2] = { {140, 22}, {130, 282}, {150, 148}, {150, 170} };
    for (i = 0; i < 4; i++) {
        o = lv_label_create(s);
        lv_label_set_text(o, txt[i]);
        lv_obj_set_style_text_color(o, lv_color_white(), 0);
        lv_obj_set_pos(o, tpos[i][0], tpos[i][1]);
    }

    lv_scr_load(s);
}

/* ---------------- 自绘标定图（不经过 LVGL） ----------------
 * 第三版：同心圆环。之所以用圆环而不是横条色带，是因为圆环**左右上下对称**，
 * 就算画面整体上下翻转、或者不知道哪边是第 0 行，也能判读：
 *
 *   - 只看"哪一圈刚好贴住表盘玻璃的边缘" → 直接量出可见半径（单位：像素）
 *   - 圆环的圆心是不是落在玻璃中心 → 判断有没有整体偏移
 *   - 四条边框线哪条看不见 → 那一边被切了
 *   - 顶部白条 / 底部红条 → 判断画面有没有上下翻转（白在上=正常）
 *
 * 背景全黑 + 粗线，是为了手机翻拍时能看清（细线在黑底上拍不出来）。
 */
static void geom_px(int x, int y, uint16_t c)
{
    if (x < 0 || y < 0 || x >= W2_SCREEN_W || y >= W2_SCREEN_H) {
        return;
    }
    g_buf[(uint32_t)y * W2_SCREEN_W + (uint32_t)x].full = c;
}

static void geom_rect(int x, int y, int w, int h, uint16_t c)
{
    int i, j;

    for (j = y; j < y + h; j++) {
        for (i = x; i < x + w; i++) {
            geom_px(i, j, c);
        }
    }
}

/* 画一圈圆环（粗 th 像素）。逐行算半弦长，比中点画圆更不容易漏点。 */
static void geom_ring(int cx, int cy, int r, int th, uint16_t c)
{
    int dy, dx, lim;

    for (dy = -r; dy <= r; dy++) {
        lim = r * r - dy * dy;
        dx = 0;
        while ((dx + 1) * (dx + 1) <= lim) {
            dx++;
        }
        geom_rect(cx - dx, cy + dy, th, 1, c);
        geom_rect(cx + dx - th + 1, cy + dy, th, 1, c);
    }
}

/* 可见区模型（2026-11-06 由照片反推，误差 ±3px）
 *
 *   照片里三块已知标记给了两个方向的换算比例（约 3.03 / 3.09 像素/设备像素）：
 *     · 顶部白框行 0..3 —— **看得见**  → 第 0 行没被遮
 *     · 底部红条 280..314 —— 只看到 280..294 就被钢圈切掉
 *     · 中间 7 根白条（y 120..200）上下边完全吻合
 *   由此得到：可见区是一个**半径约 147、圆心 (160,147)** 的圆
 *   （圆心比面板几何中心高 13 像素，所以底部那 26 行永远看不到）。
 *
 * 这一版就画这个圆：如果照片里我们画的圆和钢圈边缘严丝合缝，
 * 模型就成立，以后 UI 只要画在半径 140 以内即可。
 * 同时画 4 个纯色块（红/绿/蓝/白），用来确认颜色通道顺序。 */
#define W2_AP_CX   160
#define W2_AP_CY   147
#define W2_AP_R    147

static void w2_geom_screen(void) __attribute__((unused));
static void w2_geom_screen(void)
{
    /* 四个色块：红 绿 蓝 白 */
    geom_rect(40, 96, 40, 40, 0xF800u);
    geom_rect(88, 96, 40, 40, 0x07E0u);
    geom_rect(136, 96, 40, 40, 0x001Fu);
    geom_rect(184, 96, 40, 40, 0xFFFFu);

    /* 可见圆边界：白 3px */
    geom_ring(W2_AP_CX, W2_AP_CY, W2_AP_R, 3, 0xFFFFu);

    /* 圆心十字，臂长 20、粗 3 */
    geom_rect(W2_AP_CX - 20, W2_AP_CY - 1, 41, 3, 0xFFFFu);
    geom_rect(W2_AP_CX - 1, W2_AP_CY - 20, 3, 41, 0xFFFFu);

    /* 四向刻度：在 r=140 处点四小段，围出"安全区" */
    geom_rect(W2_AP_CX - 2, W2_AP_CY - 140, 5, 12, 0xFFFFu);
    geom_rect(W2_AP_CX - 2, W2_AP_CY + 129, 5, 12, 0xFFFFu);
    geom_rect(W2_AP_CX - 140, W2_AP_CY - 2, 12, 5, 0xFFFFu);
    geom_rect(W2_AP_CX + 129, W2_AP_CY - 2, 12, 5, 0xFFFFu);

    w2_display_flush(g_buf, 0, 0, W2_SCREEN_W, W2_SCREEN_H);
}


/* ---------------- 电源键动作 ----------------
 * 键的来源：PMU 硬件电源键（见 w2_key_power_pressed 的注释），
 * 经 apps/input/w2_button.c 去抖后变成 PRESS / SHORT / LONG 事件。
 *
 *   短按 → 切下一张表盘
 *   长按 → 关机（进 PMU power-off）
 *
 * 这里**不再**做背光三档循环：那是 bring-up 期验证背光通路的实验，不是产品
 * 行为。背光亮度现在固定在 w2_display_set_brightness(60) 那一处，
 * 要调就改那里。 */
/* ---- CDC STAT? 查询需要的运行期读数（命令通道模块调用） ---- */
uint32_t w2_stat_flush_ms(void)     { return g_lv_flush_ms; }
uint32_t w2_stat_flush_ms_max(void) { return g_lv_flush_ms_max; }
uint32_t w2_stat_lv_free(void)
{
    lv_mem_monitor_t mon;
    lv_mem_monitor(&mon);
    return (uint32_t)mon.free_size;
}

/* ---- 熄屏 / 唤醒（伪睡眠，W2_SLEEP_ENABLE 时启用）----
 * 无操作超时 -> 背光 0 + 停 LVGL 定时器（面板靠自身刷新保持画面）；
 * 任意按键 -> 先把新帧推上屏，再恢复背光（第一帧就是当前时间，不会先闪
 *             一下睡前的旧画面）。
 * 真 halt_sleep_manager 深度睡眠风险高，先做这版稳的。
 * 唤醒安全性：按键经 w2_btn_poll() 主循环轮询（不依赖 LVGL 定时器），
 * 熄屏时主循环照跑，所以按键回调仍会触发，唤醒路径不会被一起停掉。 */
#ifdef W2_SLEEP_ENABLE
#ifndef W2_SLEEP_TIMEOUT_MS
#define W2_SLEEP_TIMEOUT_MS 10000u   /* 无操作 10s 后熄屏 */
#endif
/* W2_LCD_BL_DEFAULT 在 w2_lcd_nt35350.c 内部定义，main.c 看不到；
 * 这里按 w2_app_main() 开机亮度（60）补一份，唤醒恢复用同一亮度。 */
#ifndef W2_LCD_BL_DEFAULT
#define W2_LCD_BL_DEFAULT 60
#endif
static uint32_t s_last_act_ms;
static uint8_t  s_sleeping;
static uint8_t  s_wake_pend;      /* 已唤醒、等第一帧上屏后再开背光 */
static uint8_t  s_wake_swallow;   /* 睡着时开始的那次按键：整段吞掉直到松开 */
#endif

/* 唤醒时把 RTC 当前时间合进表盘状态并提交（1Hz 分支同一套字段逻辑）。
 * set_state() 内部会标脏触发重绘；只动时间字段，不动电量/定位。 */
static void watch_state_sync_time(void)
{
    w2_watch_state_t st = *w2_watchface_get_state();
    w2_datetime_t dt;
    if (w2_time_get(&dt)) {
        st.hour    = dt.hour;
        st.minute  = dt.minute;
        st.second  = dt.second;
        st.day     = dt.day   ? dt.day   : st.day;
        st.month   = dt.month ? dt.month : st.month;
        st.year    = dt.year;
        st.weekday = dt.weekday;
    }
    w2_watchface_set_state(&st);
    w2_watchface_tick_1s();
}

/* STAT? 查询熄屏状态：W2_SLEEP_ENABLE 未开时恒 0（w2_usb_cmd.c 调用） */
uint32_t w2_stat_sleeping(void)
{
#ifdef W2_SLEEP_ENABLE
    return (uint32_t)s_sleeping;
#else
    return 0u;
#endif
}

static void on_power_key(w2_btn_event_t ev, uint32_t held_ms) __attribute__((unused));
#ifdef W2_BTN_DIAG
static volatile uint32_t s_diag_ev;      /* 收到的事件总数 */
#endif
static void on_power_key(w2_btn_event_t ev, uint32_t held_ms)
{
#ifdef W2_BTN_DIAG
    s_diag_ev++;
#endif

#ifdef W2_SLEEP_ENABLE
    /* 任意按键都算"有活动"；若正处于熄屏态则先唤醒。
     * 唤醒顺序（保证第一帧就是当前时间）：
     *   ① 同步 RTC 时间进表盘状态（set_state 内部会标脏）
     *   ② 整屏 invalidate 兜底
     *   ③ 背光先不开 —— 置 s_wake_pend，等主循环 lv_timer_handler() 把
     *      新帧真正推上屏之后再点亮，用户不会看到睡前旧画面闪一下。 */
    s_last_act_ms = w2_hal_millis();
    if (s_sleeping) {
        s_sleeping = 0;
        s_wake_pend = 1;
        s_wake_swallow = 1;
        lv_timer_enable(true);
        watch_state_sync_time();
        lv_obj_invalidate(lv_scr_act());
    }
    /* 睡着时开始的那次按键整段吞掉：PRESS/SHORT/LONG 都不执行操作，
     * 松开（RELEASE）才解除。只吞第一个事件不够——一次短按实际会发
     * PRESS+SHORT+RELEASE 三个事件，只挡 PRESS 的话 SHORT 仍会换表盘
     * （这正是"一按既亮屏又切换"的原因）。睡着时长按也只是唤醒，
     * 松开后重新长按才关机，与官方表交互一致。 */
    if (s_wake_swallow) {
        if (ev == W2_BTN_RELEASE) {
            s_wake_swallow = 0;
        }
        return;
    }
#endif

    switch (ev) {
    case W2_BTN_SHORT:
        (void)held_ms;
        /* 切下一张表盘。
         *
         * 【原来这里是 w2_digital_face_next()，一直是坏的】
         * 那个函数操作的是 watchface_digital.c 里的**文件内静态** scr，而开机
         * 默认加载的是指针表盘，数字表盘的 init() 从未被调用 → scr 恒为 NULL
         * → 函数第一句 `if (scr == NULL) return;` 直接返回。
         * 现象就是"短按完全没反应"。
         * 现在改走表盘框架的统一入口 w2_watchface_next()，任何表盘都能切。 */
        w2_watchface_next();
        break;

    case W2_BTN_LONG:
        (void)held_ms;
        /* 长按关机。
         *
         * 【此路径需真机确认】PMU 对电源键长按本身有硬件行为 —— 可能直接切断
         * 电源，也可能把按键事件吞掉、根本不给软件。软件这一层能做的只是
         * "收到长按事件就主动进 power-off"。真机上要区分三种情况：
         *   ① 屏立刻灭、无闪动      → 硬件自己动作了，本函数没被调用；
         *   ② 屏先闪一下（背光/画面变化）再灭 → 走到了这里；
         *   ③ 完全没反应            → 事件没到，需要查 PMU keypad 长按配置。
         * 另外 hal_sleep_manager_init() 在 w2_pmu_init() 里已经补上（此前全工程
         * 从未调用过），没有它 enter_power_off_mode() 内部状态是未定义的。 */
        w2_power_off();
        break;

    default:
        break;
    }
}

/* ---------------- 按键链诊断叠加层 ----------------
 * "按了没反应"有三种完全不同的原因，肉眼看屏幕是分不出来的：
 *
 *   A. 读不到键       —— PMU 寄存器在正式固件里没被拉起来，raw 恒 1
 *   B. 读到了但没事件 —— 采样点被主循环速度吃掉（一轮若 300ms，
 *                        一次 100ms 的短按可能整段落在两次采样之间）
 *   C. 有事件但没效果 —— 换表盘 / 调背光 的下游失败
 *
 * 所以在屏幕左下角叠三行小字，全部是**原始计数**，不做任何时间推算
 * （时基一旦停摆，任何按毫秒换算出来的数都会骗人）：
 *
 *   T1234 L56   ← 毫秒时基的低 4 位 / 主循环轮次
 *   P48 X2 E0   ← poll 采样次数 / 见到的电平变化次数 / 收到的按键事件数
 *   K1U F320ms  ← PMU 原始电平(1=松开) + 稳定态(U/D) / 上次整屏送显耗时
 *
 * 判读：
 *   按住键时 T 涨得慢（比如 2 秒才涨 300）→ 时基有问题
 *   L 涨得慢、F 很大                     → 主循环被整屏送显拖住，这是根因
 *   X 涨而 E 不涨                        → 采样到了，状态机没认账
 *   X、E 都涨但屏不换                    → 下游（换表盘/背光）失败
 * 诊断完成后把 Makefile 里的 -DW2_BTN_DIAG 去掉即可。 */
#ifdef W2_BTN_DIAG
static lv_obj_t *s_diag_lbl;

static void diag_create(void)
{
    s_diag_lbl = lv_label_create(lv_layer_top());
    lv_obj_set_style_text_font(s_diag_lbl, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_diag_lbl, lv_color_hex(0x00E5A0), 0);
    lv_obj_set_style_text_align(s_diag_lbl, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_text(s_diag_lbl, "T0000 L0\nP0 X0 E0\nK1U F--ms");
    lv_obj_align(s_diag_lbl, LV_ALIGN_BOTTOM_MID, 0, -74);
}

static void diag_update(uint32_t now)
{
    static uint32_t loop_cnt;
    static uint32_t last_tag;
    char     b[64];
    uint32_t tag;

    loop_cnt++;

    /* 节流用**轮次**而不是毫秒：时基一旦停摆，按毫秒节流的文本就永远不更新，
     * 会把"时基死了"和"代码没跑"混成同一个现象。
     * 但按键状态/事件数一变就立刻刷新，否则按住 2 秒也看不到反馈。 */
    tag = ((uint32_t)w2_btn_last_raw() << 24) ^ (s_diag_ev & 0xFFFFu);
    if (tag == last_tag && (loop_cnt & 3u) != 0u) {
        return;
    }
    last_tag = tag;

    snprintf(b, sizeof(b), "T%lu L%lu\nP%lu X%lu E%lu\nK%u%c F%lums",
             (unsigned long)(now % 10000u),
             (unsigned long)loop_cnt,
             (unsigned long)w2_btn_poll_count(),
             (unsigned long)w2_btn_change_count(),
             (unsigned long)s_diag_ev,
             (unsigned)w2_btn_last_raw(),
             w2_btn_is_down() ? 'D' : 'U',
             (unsigned long)g_lv_flush_ms);
    lv_label_set_text(s_diag_lbl, b);
}
#endif

/* ---------------- RTC 开机同步 ----------------
 * 只在这里读一次**完整** RTC（年月日时分秒星期），并判定是否需要写初值。
 * 之后主循环每秒只读时分秒。
 *
 * 为什么改：原实现把"读完整时间 + 判初值 + 可能写 RTC"整套动作放在
 * **每秒一次的循环里**。除了白耗时间，还有一个隐患 —— RTC 某一秒读失败时
 * （hal_rtc_get_time 偶发返回非 OK）会走不到写初值的分支，下一轮又重来；
 * 更糟的是如果初值判定条件在临界状态下反复成立，就会每秒擦写一次 RTC。
 *
 * 返回值 true 表示 dt 里是可用的时间。 */
static w2_datetime_t g_boot_dt;
static bool          g_boot_dt_ok;

static bool rtc_boot_sync(w2_datetime_t *dt)
{
    if (dt == NULL) {
        return false;
    }
    if (!w2_time_get(dt)) {
        return false;                        /* RTC 不可用：保留原值，不写 */
    }

    /* "没设置过"的判据：年份停在 BASE_YEAR(2000) 且时分秒全 0。
     * 不要求年月日都是 1，是因为有些芯片上电后是 2000-01-01 00:00:00，
     * 有些年月日是 0，只要年份 <= 2000 且时间全 0 就一定是未初始化。 */
    if (dt->year <= 2000u && dt->hour == 0u &&
        dt->minute == 0u && dt->second == 0u) {
        w2_datetime_t init;

        init.year    = W2_BOOT_TIME_YEAR;
        init.month   = W2_BOOT_TIME_MON;
        init.day     = W2_BOOT_TIME_DAY;
        init.hour    = W2_BOOT_TIME_HOUR;
        init.minute  = W2_BOOT_TIME_MIN;
        init.second  = W2_BOOT_TIME_SEC;
        init.weekday = W2_BOOT_TIME_WEEK;

        if (w2_time_set(&init)) {
            *dt = init;                      /* 写成功就按初值显示 */
        }
    }
    return true;
}

/* 应用主流程：真机由 linkit_sdk 启动代码调用，仿真由 port/sim/sim_main.c
 * 的 main() 调用，因此不能是 static。 */
void w2_app_main(void)
{
#ifdef W2_CLOCK_INIT
    /* 官方 usb_cdc_demo 的 main() 第一句就是 SystemClock_Config() =
     * hal_clock_init()。SDK 里 DSI PLL、LCD 串行时钟、TE 帧时序的计算都基于
     * SystemCoreClock；不配 PLL 的话主频停在复位默认值，DSI 波形频率就是错的。
     * 本工程此前从未调用过它 —— 这是与官方启动流程最基础的一处差异。 */
    hal_clock_init();
    SystemCoreClockUpdate();
#endif

    /* T08：开 CPU cache（官方 sys_init.c 的 cache_init() 移植，见 w2_cache.c）。
     * 只把 flash(XIP) 和 VRAM 配成 cacheable；帧缓冲/CDC 缓冲都在非缓存段，
     * RAM 本就不在区域表里，无 DMA 一致性风险。放最前面，让后续所有初始化
     * 代码也吃到 XIP 加速。 */
    w2_cache_init();

    /* 0. 最先立日志 + 开看门狗。之后任何一步卡死，8 秒后芯片复位，
     *    BROM 重新出现，那时读 RAM 进度槽就知道停在哪一阶段（见 w2_dbg.h）。 */
    w2_dbg_init();
    w2_dbg_mark(W2_ST_DBG_INIT);

    /* 【低电静置充电门 W2_LOWBATT_GUARD】调用位置已于 2026-12-14 修正：
     * 必须放在 pmu_init() 之后（见下方 W2_OFFICIAL_BOOT 块内），因为门控
     * 内部要调 hal_charger_meter_init()+AUXADC，PMU LDO 未就绪时会 HardFault。
     * 12-11 曾把门控错放在此处（mark1 之后、pmu_init 之前）导致 app 一进
     * main 就崩、被长期误判为"bootloader 拒绝跳转"；移到 pmu_init 后正式版
     * 真机跑通。此处不得再放门控调用，否则旧 Bug 立即复现。 */

#ifdef W2_OFFICIAL_BOOT
    /* ==== 官方开机流程补齐（结构性对齐，不是单点猜测）====
     *
     * 逆向原厂 4MB dump + 对照官方 SDK 源码得到两条事实：
     *
     * ① bootloader（0x0800BDxx 日志区）已完成 PLL / EMI / PSRAM / PMIC /
     *    NOR flash / WDT 初始化，然后直接 Jump to 0x08010000。app 入口
     *    Reset_Handler 与我们同构，SystemInit(FPU/VTOR/fault) 也都调了。
     *
     * ② 但官方 app 的 main() 还有一整层板级初始化：
     *      SystemClock_Config(): hal_clock_init(); pmu_init(); hal_dvfs_init();
     *      prvSetupHardware():    cache_init(); mpu_init(); hal_flash_init();
     *                            hal_nvic_init(); hal_rtc_init(); hal_dcxo_init();
     *                            mipi_power_init();
     *      hal_sleep_manager_init(); nvdm_init(); ...
     *    原厂 dump 里 "use internal pmic"(0x081F50CC) / "PMU Version : E1/E2"
     *    / DVFS 日志证明这一层确实链接并执行过。而我们的固件九步一步未做，
     *    w2_pmu_init() 还是空桩。
     *
     * 这里补与显示直接相关、且不依赖 RTOS 的部分：
     *   - pmu_init() → pmu_init_mt6385() → pmu_init_power_mode() 配置 10 路
     *     LDO（VA28 / VMC / VIO28 …），正是屏与 DSI 的模拟电源轨；
     *   - hal_flash_init() / hal_nvic_init()：官方 prvSetupHardware 标配；
     *   - mipi_power_init()：MIPITX_CON6.RG_LNT_BGR_EN = 0；
     *   - NVMD 的 backlightType=1 是 BACKLIGHT_TYPE_DISPLAY_PWM，
     *     官方走 hal_display_pwm_init(26MHz) + set_duty(80)。
     *     我们此前一直发 DCS 0x51（LCM_BRIGHTNESS 分支）、又试过 GPIO_44
     *     （ISINK 分支），两个都不是这块屏用的那个。
     */
    pmu_init();

#if defined(W2_LOWBATT_GUARD) && !defined(W2_SIM)
    /* 低电静置充电门：此处 pmu_init() 已配置 10 路 LDO、PMU 就绪，
     * hal_charger_meter_init()+AUXADC 可安全调用（12-11 真机验证的位置）。
     * 低于 3500mV 进静置充电循环不返回；电量足够直接返回，正常开机。 */
    w2_lowbatt_gate();
#endif

    /* 官方 SystemClock_Config() = hal_clock_init() + pmu_init() + DVFS 升频。
     * 缺 hal_dvfs_init/target_cpu_frequency 时 CPU 停在上电默认频率，
     * DSI PLL 的参考时钟/分频基于 SystemCoreClock，主频不对 → DSI 波形频率
     * 错误 → 面板收不到数据（表现为 TE 不通、FRAME_DONE 不置位）。 */
    hal_dvfs_init();
    /* P0-A：以前这一句返回值被丢掉，主频到底升没升无从判断（SystemCoreClock
     * 又读回恒 0）。现在把返回码存进 g_dvfs_target_rc，紧接着用
     * hal_dvfs_get_cpu_frequency()（返回 kHz）读回实际主频存进 g_cpu_freq_khz，
     * 由开机自检报告 word63/64 落盘。判读见文件顶部变量注释。 */
    g_dvfs_target_rc = (int32_t)hal_dvfs_target_cpu_frequency(208000,
                                                             HAL_DVFS_FREQ_RELATION_H);
    g_cpu_freq_khz = hal_dvfs_get_cpu_frequency();
    hal_flash_init();
    hal_nvic_init();
    /* 官方 prvSetupHardware()：hal_rtc_init() → hal_dcxo_init()。
     * DCXO 是 26M 参考时钟源，DSI PHY 的 PLL 靠 RG_MIPI_26M_REQ_EN 请求它。
     * 不初始化 DCXO 模拟参数（EXT_DCXO_CTL_EN 等），26M 不干净 → DSI 波形
     * 锁不住 → 面板收不到数据。 */
    hal_rtc_init();
    hal_dcxo_init();
    ((MIPITX_CONFIG_REGISTER_T *)MIPI_TX_CFG_BASE)
        ->mipitx_con6_register.field.RG_LNT_BGR_EN = 0;
    hal_display_pwm_init(HAL_DISPLAY_PWM_CLOCK_26MHZ);
    hal_display_pwm_set_duty(80);
    __asm volatile ("cpsie i" ::: "memory");
#endif

#ifdef W2_USB_LOG
/* USB CDC 初始化已移到 w2_pmu_init() 之后：usb_init() 内部会调
 * hal_sleep_manager_lock_sleep()，而 sleep manager 由 w2_pmu_init() 初始化；
 * 电源键中断也在那里注册。放在这里（板级初始化刚完、外设还没起）会踩到
 * 两处未初始化的状态，是历史上 USB-1/2/3 三版都枚举失败的嫌疑之一。
 * 见后面 "USB CDC-ACM 日志通道" 一段。 */
#endif

    /* 时间基准必须最先就绪：后面所有初始化都要靠它做延时 */
    w2_hal_time_init();
    w2_dbg_mark(W2_ST_TIME_INIT);

    /* RTC：**开机只读这一次**，顺带判定是否需要写初值。
     * 放在这里而不是主循环里，理由见 rtc_boot_sync() 的注释。 */
    g_boot_dt_ok = rtc_boot_sync(&g_boot_dt);

    /* 1. HAL 初始化 */
    w2_gpio_init();      w2_dbg_mark(W2_ST_GPIO);
    w2_i2c_init();       w2_dbg_mark(W2_ST_I2C);
    /* w2_pmu_init() 内部还会补两件此前全工程缺失的事：
     *   hal_sleep_manager_init()   —— 长按关机（enter_power_off_mode）的前置条件；
     *   hal_charger_meter_init()   —— AUXADC 电量计，w2_pmu_get_battery() 的数据源。 */
    w2_pmu_init();       w2_dbg_mark(W2_ST_PMU);
#ifndef W2_SIM
    /* 充电管理：hal_charger_init（14 项保护寄存器 + 16s 看门狗）+
     * 电流档 8（364mA）+ CV 4.35V + 输入过压 7V + 软件使能；插着充电器
     * 立即配置，未插则等 service_1hz() 检测到插入再配（docs/官方充电
     * 配置逆向.md）。周期喂看门狗在主循环 1Hz 分支。 */
    w2_dbg_mark(W2_ST_CHARGER_INIT);
    w2_charger_init();
    w2_dbg_mark(W2_ST_CHARGER_READY);
#endif
    w2_display_init();   w2_dbg_mark(W2_ST_DISPLAY);

#ifdef W2_USB_LOG
    /* ---- USB CDC-ACM 日志通道 ----
     * 放在 w2_pmu_init() 之后，两个前置条件才成立：
     *   · usb_init() 内部调 hal_sleep_manager_lock_sleep()，依赖 sleep manager
     *   · 电源键中断已在 w2_pmu_init() 里注册，不能再被 hal_nvic_init() 重置
     * 板级初始化块（W2_OFFICIAL_BOOT）已经做过 hal_nvic_init() + cpsie i，
     * 这里只补 demo 要求的 fault IRQ，不重复初始化 NVIC。
     *
     * 不走 usb_boot_init()：它开头的 is_vusb_ready() 读 MT6385 的 CHRDET，
     * W2 上读不到，会把整个 usb_init() 跳过。USB 线此刻必然插着（BROM 刚
     * 枚举过），直接初始化。
     *
     * 实现细节（枚举等待上限、喂狗节奏）见 w2_usb_bring_up()——
     * 低电静置充电模式复用同一函数。 */
    w2_usb_bring_up();
#endif

    /* 背光开起来：走 PMU ISINK 通道 0（实测唯一有效的通路）。
     * 亮度先给 60%，翻拍和肉眼看都够；要调就改这个数。
     * （长按调亮度那条实验通路已经删掉，见 on_power_key） */
#ifdef W2_LOW_CURRENT_BOOT
    /* 低电流启动实验：背光保持熄灭，避开电池弱电时的开机浪涌。 */
    w2_display_set_brightness(0);
#else
    w2_display_set_brightness(60);
#endif

    /* 开机第一帧。
     *
     * 报告打开时推白屏：既是第 0 帧（证明链路通），也是无屏读回时最容易用
     * 肉眼确认的画面；而且报告里的显示诊断（PSCON / WROICON / apply_setting
     * 返回值）必须在**真正送过一帧之后**采 —— apply_setting() 只在送显路径里
     * 被调用，不推帧就读，拿到的是变量初值（-999）和 PSCON=0，什么都证明不了。
     *
     * 报告关闭时（默认）推**纯黑**：面板在 LVGL 起来之前就有确定内容，不会
     * 显示上一次残留的随机像素；同时避免"白 → 黑"闪一下（表盘是深色主题）。
     * 之后主循环立刻由 LVGL 画表盘，屏不会一直黑着。 */
#ifdef W2_BOOT_REPORT
    w2_lcd_clear(0xFFFFu);

    /* 自检报告放在显示初始化之后：实测在此之前写 flash 会静默失败
     * （擦写在更早的阶段返回错误），这里已经有"能写"的实证。 */
    w2_report_run();
#else
    w2_lcd_clear(0x0000u);
#endif

#ifdef W2_GEOM_UI
    /* 标定一帧：4 个纯色块 + 可见圆 + 圆心十字 + 安全区刻度。
     *
     * 背光已经确定走 **PMU ISINK 通道 0**（另一条线：DCS 0x51 无效，
     * GPIO_44 是面板供电、切成 PWM 会直接黑屏）。这里直接把背光开起来，
     * 亮度给 180/255，方便翻拍时看清颜色和边缘。 */
    w2_lcd_backlight_isink_level(180u);
    w2_geom_screen();
    for (;;) {
        w2_dbg_feed();
        w2_hal_delay_ms(200u);
    }
#endif

#ifdef W2_LCD_SELFTEST
    /* 屏幕自检：整屏轮播纯色，永不返回。
     * 后面的 port / 传感器 / LVGL 全部跳过 —— 这一版只回答一个问题：
     * 初始化命令到底有没有变成屏幕上的像素。 */
    w2_lcd_selftest();
#endif

    /* ============ 启动关卡颜色探针 ============
     * 板子没有可读日志，而"卡在哪一步"是当前最需要的信息。
     * 做法：每过一个关卡就把整屏刷成一种颜色（覆盖前一种），于是
     * **最后看到的颜色 = 最后一个跑完的关卡**：
     *   白   → 卡在 w2_report_run()
     *   蓝   → 卡在 w2_port_init()
     *   绿   → 卡在传感器初始化
     *   红   → 卡在 lv_init() / 显示驱动注册
     *   黄   → 卡在 w2_watchface_init()，或主循环里 lv_timer_handler 没产出
     *   黑底白字 → 全部跑通，就是表盘
     * 定位完就把这几句删掉。 */
#define W2_PROBE(c)  do { } while (0)

    /* 1.5 板级外设（GNSS/音频），由 port 层实现 */
    W2_PROBE(0x001Fu);                    /* 蓝：port_init 之前 */
    w2_port_init();      w2_dbg_mark(W2_ST_PORT);

    /* 2. 传感器初始化。先开传感器电源（GPIO22 = LDO 使能，真机实验实证；
     * 官方表里 G22=0 是省电态）。给 50ms 让 LDO 和器件上电稳定。 */
    W2_PROBE(0x07E0u);                    /* 绿：port_init 返回 */
    w2_sensor_power(1u);
    w2_hal_delay_ms(50);
    w2_bmi160_init();    w2_dbg_mark(W2_ST_BMI160);
    w2_yas533_init();    w2_dbg_mark(W2_ST_YAS533);
    w2_mt2511_init();    w2_dbg_mark(W2_ST_MT2511);

#ifndef W2_SIM
    /* hub（cmh1000）SPI3 通道初始化：GPIO22 传感器 LDO 已开，引脚 25-28
     * mode5 + hal_spi_master_init。只做 init，不探测、不下发固件 ——
     * probe 由 CDC 命令 HUB?、下载由 HUBDL 按需触发（boot 期不做长活，
     * 也避免 hub 未上电稳就把失败形态写死在开机日志里）。
     * 放在 I2C 普查之前：SPI 与 I2C 互不干扰，先占住初始化位次。 */
    w2_hub_init();
#endif

    /* 开机 I2C 普查：先位 bang（对照用，GPIO 模式有假 ACK），再硬件控制器
     * （权威，NACK 会返回错误）。位 bang 扫完会把引脚恢复成 I2C 复用模式，
     * 所以硬件普查必须在它之后跑。逐总线分开打印，哪条总线出问题日志能
     * 直接定位。 */
    w2_i2c_bb_scan_print(0u);
    w2_dbg_feed();
    w2_i2c_bb_scan_print(2u);
    w2_dbg_feed();
    w2_i2c_hw_scan_print(0u);
    w2_dbg_feed();
    w2_i2c_hw_scan_print(2u);
    w2_dbg_feed();
    /* 焊盘驱动测试：判 SDA 钳低是"缺上拉"还是"被器件钳死" */
    w2_i2c_pad_drive_test(0u);
    w2_i2c_pad_drive_test(2u);
    w2_dbg_feed();
    /* 传感器供电探针：候选 GPIO 逐个变电平后扫总线找 LDO 使能脚 */
    w2_i2c_sensor_power_probe();
    w2_dbg_feed();

    /* 3. LVGL 初始化 */
    W2_PROBE(0xF800u);                    /* 红：三个传感器都返回了 */
    lv_init();           w2_dbg_mark(W2_ST_LVGL_INIT);
    lv_disp_draw_buf_init(&g_draw_buf, g_buf, NULL, W2_SCREEN_W * W2_SCREEN_H);

    static lv_disp_drv_t disp_drv;
    lv_disp_drv_init(&disp_drv);
    disp_drv.hor_res = W2_SCREEN_W;
    disp_drv.ver_res = W2_SCREEN_H;
    disp_drv.flush_cb = lvgl_flush_cb;
    disp_drv.draw_buf = &g_draw_buf;
    /* 整屏刷新：LVGL 每次都重画整个屏幕、只调一次 flush(0,0,320,320)。
     * 分块推屏在实机上只出 ROI 背景色，整屏推屏已验证可正确显示。 */
    disp_drv.full_refresh = 1;
    lv_disp_drv_register(&disp_drv);
    w2_dbg_mark(W2_ST_DISP_DRV);

    /* 3b. 触摸输入设备（IT7258 裸机 polling）
     * Sensor LDO（GPIO22）已在 §2 由 w2_sensor_power(1) 打开。
     * read_cb 只读主循环刷新好的缓存点，不在回调里做 I2C，
     * 避免 LVGL 定时器上下文被 I2C 阻塞。
     *
     * ⚠ 2026-11-25 真机排查：首次带触摸的固件刷入后设备反复回 BROM
     *   （+1 回显、17s 周期重启），疑触摸 I2C 探测在开机期卡死触发 WDT。
     *   加 W2_TOUCH_ENABLE 宏门控，默认**关闭**以隔离问题；
     *   确认基线能正常进应用后，用 -DW2_TOUCH_ENABLE=1 单独复现。 */
#ifdef W2_TOUCH_ENABLE
    w2_touch_init();
    {
        static lv_indev_drv_t indev_drv;
        lv_indev_drv_init(&indev_drv);
        indev_drv.type = LV_INDEV_TYPE_POINTER;
        indev_drv.read_cb = w2_touch_indev_read;
        lv_indev_drv_register(&indev_drv);
    }
#endif

    /* 4. 界面 */
    W2_PROBE(0xFFE0u);                    /* 黄：LVGL 起来了；之后交给 LVGL 画 */
#ifdef W2_KEY_PROBE
    /* 诊断版：屏幕画成电源键引脚电平表，用来确定按键接在哪个 GPIO。
     * 结论一旦确认，就把这里换回表盘，并把引脚写进 w2_gpio_read()。 */
    w2_key_probe_init();
#else
    w2_watchface_init();
    w2_btn_init(on_power_key);            /* 电源键 → 短按换表盘 / 长按关机 */
#ifdef W2_BTN_DIAG
    diag_create();                        /* 屏上按键诊断角标 */
#endif
#endif
#ifdef W2_CALIB_UI
    /* 校准图：表盘已能显示，先核对颜色/几何/亮度。背光拉到最大便于观察。 */
    w2_calib_screen();
    w2_lcd_set_backlight(255u);
    w2_backlight_variant(0);              /* 从 A（GPIO 输出高）开始 */
#endif

    /* 把开机读到的时间立刻喂给表盘一次。
     * 不喂的话，第一个 1Hz tick 之前表盘显示的是状态结构体的初值 12:00:00，
     * 上电后会有最多 1 秒的"错时间"，翻拍时很容易被当成走时 bug。 */
    if (g_boot_dt_ok && g_boot_dt.year >= 2001u) {
        w2_watch_state_t st0 = *w2_watchface_get_state();

        st0.hour    = g_boot_dt.hour;
        st0.minute  = g_boot_dt.minute;
        st0.second  = g_boot_dt.second;
        st0.day     = g_boot_dt.day   ? g_boot_dt.day   : st0.day;
        st0.month   = g_boot_dt.month ? g_boot_dt.month : st0.month;
        st0.year    = g_boot_dt.year;
        st0.weekday = g_boot_dt.weekday;        /* 0=周日 … 6=周六 */
        w2_watchface_set_state(&st0);
    }
    w2_dbg_mark(W2_ST_WATCHFACE);

    /* 初始化全部走完：先记一笔"进主循环"，再关看门狗并把完成标记写成最后一条，
     * 这样日志里最后一条是 DONE，读的时候一眼能分辨"跑完了"和"卡在某处" */
    w2_dbg_mark(W2_ST_MAIN_LOOP);
    w2_dbg_done();

    /* 关闭 newlib stdout 缓冲：否则短行 printf 会留在 newlib 内部缓冲里、
     * 永远不调用 _write，导致 CDC 上看不到任何日志。设为无缓冲后每次 printf
     * 立即经 _write -> w2_cdc_write -> CDC 发出。 */
    setvbuf(stdout, NULL, _IONBF, 0);

    /* printf 现在经 CDC 串口输出（见 w2_syscalls.c -> w2_cdc_write），
     * 开机打一行日志证明这条路径通。 */
    printf("[w2] firmware up, USB CDC command channel ready\r\n");

    /* 5. 主循环 */
    uint32_t last_tick = 0;
    uint32_t lv_last_ms = w2_hal_millis();

    /* ---- 时基自检 ----
     * w2_hal_millis() 读 32K 自由计数器，失败时返回 0。若它恒为 0，
     * lv_tick_inc() 永远不会被调用 → LVGL 的所有定时器都不到期 →
     * 屏幕只停在最后一次 w2_lcd_clear() 的颜色上，永远不会画出界面。
     * 这里隔 50ms 采两次，不动就说明时基是死的。 */
    {
        uint32_t t1 = w2_hal_millis();
        w2_hal_delay_ms(50);
        if (w2_hal_millis() == t1) {
            w2_lcd_clear(0xF81Fu);        /* 品红：毫秒时基不动 */
        }
    }

    uint32_t boot_ms = w2_hal_millis();
    uint32_t probe_done = 0;
    uint32_t batt_last_ms = 0u;          /* 0 = 还没采过电量，第一秒就采 */

#ifdef W2_SLEEP_ENABLE
    s_last_act_ms = w2_hal_millis();
#endif

    for (;;) {
        /* 喂狗放在最前面：hal_wdt_disable() 在这颗芯片上无效（实测万次仍然
         * 15 秒复位），不喂狗就会跑 15 秒后自动重启，永远停在初始化阶段。 */
        w2_dbg_feed();

#ifdef W2_USB_LOG
        usb_hisr();
        /* 检测 PC 端的复位脉冲：DTR 保持 600ms 再拉低 → 软件复位进 BROM。
         * 这样我（或脚本）可以让设备自己重启，不用人工拔插。 */
        w2_usb_cmd_poll();
#endif

        uint32_t now = w2_hal_millis();

        /* 触摸 polling：约 20ms 一次（50Hz），主循环里做同步 I2C。
         * 与 §3b 的 W2_TOUCH_ENABLE 门控一致，默认关闭以隔离开机崩溃问题。 */
#if !defined(W2_SIM) && defined(W2_TOUCH_ENABLE)
        {
            static uint32_t s_touch_poll_ms = 0u;
            if ((uint32_t)(now - s_touch_poll_ms) >= 20u) {
                s_touch_poll_ms = now;
                w2_touch_it7258_poll(&s_touch_pt);
            }
        }
#endif

#ifdef W2_SLEEP_ENABLE
        /* 无操作超时 -> 熄屏（停 LVGL 定时器，面板靠自身刷新保持画面） */
        if (!s_sleeping && (uint32_t)(now - s_last_act_ms) >= W2_SLEEP_TIMEOUT_MS) {
            s_sleeping = 1u;
            lv_timer_enable(false);
            w2_display_set_brightness(0);
        }
#endif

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

#ifdef W2_SLEEP_ENABLE
        /* 唤醒收尾：上面的 lv_timer_handler() 已把新帧推上屏（flush 阻塞到
         * 帧完成），此时才点亮背光——用户看到的第一帧就是当前时间。 */
        if (s_wake_pend) {
            s_wake_pend = 0;
            w2_display_set_brightness(W2_LCD_BL_DEFAULT);
        }
#endif

#ifdef W2_BOOT_REPORT
        /* 报告定期回写：按键事件数 / 表盘切换次数只有操作后才有值，
         * 开机 3 秒那次永远采样不到。策略见 s_rpt_write_ms 的定义处。 */
        {
            uint32_t ev    = w2_pwrkey_event_count();
            uint32_t since = (uint32_t)(now - s_rpt_write_ms);

            if (since >= 3000u && (ev != s_rpt_pwrkey_ev || since >= 30000u)) {
                s_rpt_pwrkey_ev = ev;
                s_rpt_write_ms  = now;
                s_rpt_flush_ms_max = g_lv_flush_ms_max;
                rpt_update_late(7u);
            }
        }
#endif

        /* 开机 3 秒后判一次：LVGL 有没有真的调过 flush。
         *   橙色 → 时基正常但 LVGL 一次都没刷 → 屏幕没被标脏 / 刷新定时器没跑
         *   仍是黄 → LVGL 在刷，但图层送显没画出东西（问题在 flush 内部） */
        if (!probe_done && (uint32_t)(now - boot_ms) > 3000u) {
            probe_done = 1;
            if (g_lv_flush_cnt == 0u) {
                w2_lcd_clear(0xFD20u);    /* 橙：LVGL 从未刷新 */
            }
#ifdef W2_BOOT_REPORT
            /* 补写"晚到"的几项：
             *   word46 = flush 历史最大耗时（判断刷新率上没上来）
             *   word47/48 = 电池首次电压 / 百分比（判断电量读得对不对）
             *   word49/50 = LVGL 空闲堆 / 表盘切换次数
             *   word51 = 帧同步状态   word52 = 累计降级次数
             * 这几项在主循环里才有值，所以报告要分两次落盘。
             * 全程只写这一次 flash，前后都喂狗。 */
            s_rpt_flush_ms_max = g_lv_flush_ms_max;
            rpt_update_late(7u);
#endif
        }

        /* GNSS：每轮都读串口，保证行装配不丢字节；解析结果留在驱动里 */
        w2_gnss_poll();

        /* 尺寸对照实验已经做完（结论：整屏推屏 OK，10 行分块不行），
         * 这里不再推测试图案，屏幕完全交给 LVGL 的整屏刷新。 */

        /* 之前这里有两段调试代码，已删除：
         *   1. 背光 A/B 每 8 秒切换 —— B 档会把 GPIO_44 复用成 DISP_PWM，
         *      而 44 是面板模拟电源使能，切过去屏幕直接断电。表现为
         *      「每 8 秒黑一次」，当时被误当成刷新慢。
         *   2. 马达脚盲试 —— 开机 15 秒后阻塞 8 秒逐个脉冲 GPIO45~48，
         *      会让手表莫名振动、界面冻住 8 秒。
         * 结论：背光是 PMU ISINK 通道 0（已验证），马达脚尚未定位，
         * 真要找再单独做一版，不要留在正常固件里。 */

#ifdef W2_KEY_PROBE
        w2_key_probe_tick();              /* 电源键引脚探测（诊断版） */
#else
        w2_btn_poll();                    /* 电源键：去抖 + 短按/长按事件 */
#ifdef W2_BTN_DIAG
        diag_update(now);                 /* 屏上角标：K 电平 / E 事件数 / Hz */
#endif
#endif

        if (now - last_tick >= 1000) {    /* 每秒 */
            last_tick = now;

#ifndef W2_SIM
            /* 充电服务：喂 16s PMIC 充电看门狗 + 插拔检测/重配置 +
             * 诊断寄存器快照（BATT? 读回）。必须在 1Hz 节奏内，
             * 16s 不喂 PMIC 会强制断充。 */
            w2_charger_service_1hz();
#endif

            /* 帧同步状态快照。必须**每秒**刷新：同步降级后每 300 帧会自愈
             * 重试，状态是会变的，只快照一次会读到过期值。
             * 默认镜像用调试器看这两个变量；验证版写进报告 word51/word52。 */
            g_fsync_status      = w2_lcd_frame_sync_status();
            g_fsync_degrade_cnt = w2_lcd_fsync_degrade_count();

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
             * update() 的每秒刷新链路（真机构建走下面的 w2_time_get()）。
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
            /* 仿真的 mock 电量恒为有效值；有效性照样从 HAL 问，保持两条路径
             * 的判定逻辑一致（否则仿真里表盘会一直显示 "--%"）。 */
            st.battery       = w2_pmu_get_battery();
            st.battery_valid = w2_pmu_battery_valid();
#else
            /* 真机：时间来自 PMU RTC（独立电源域，换电池也不丢）。
             *
             * 开机时 rtc_boot_sync() 已经读过一次完整时间、并且判过"要不要写
             * 初值"。这里**每秒只读时分秒**，不再做判初值/写 RTC 那套动作。
             *
             * 星期约定（全工程统一）：**0=周日, 1=周一 … 6=周六**。
             * hal_rtc_set_time 内部把 week+1 写进寄存器、hal_rtc_get_time 再 -1
             * 读回，SDK 这一层已经是 0..6 自洽的，所以这里**不再做任何 ±1**。
             * 原来的 (wk % 7) + 1 是多余的一次映射，正好把周五(5) 变成周六(6)
             * —— 这就是"设 2026-11-06 却显示 SAT"的 off-by-one 来源。 */
            {
                w2_datetime_t dt;

                if (w2_time_get(&dt)) {
                    st.hour    = dt.hour;
                    st.minute  = dt.minute;
                    st.second  = dt.second;
                    st.day     = dt.day   ? dt.day   : st.day;
                    st.month   = dt.month ? dt.month : st.month;
                    st.year    = dt.year;
                    st.weekday = dt.weekday;
                }
                /* 读失败时保留上一秒的值：RTC 偶发抖动不该让表盘冻住或跳 0 */
            }

            /* 步数：BMI160 硬件计步器（1Hz 读寄存器，回绕在驱动里处理；
             * 芯片未应答时恒 0，运动表盘显示 0 也属正常态）。 */
            w2_bmi160_poll();
            st.steps = w2_bmi160_get_steps();

#ifdef W2_HUB_T3_ENABLE
            /* T3：hub 邮箱数据链路轮询（1Hz，非阻塞——只读一次邮箱寄存器，
             * 无包立即返回）。收到事件只更新 w2_hub_t3_stat() 快照与原始包，
             * 不改 st.steps（hub 步数字段语义未确认，真机抓包对齐后再接）。
             * 前置：HUBDL 已下发固件且 hub 在跑；否则读回噪声，统计里记为
             * pkt_bad_hdr，无副作用。CDC HUBT3 命令看计数/原始包。 */
            if (w2_hub_init_rc() == 0) {
                w2_hub_poll();
            }
#endif
#endif

            /* 电量：每 10 秒采一次（原来每秒一次）。
             * 读电池电压要切 PMU AUXADC 通道并等转换，每秒一次既无意义，
             * 也会和 RTC / 按键抢 PMU 寄存器访问。10 秒对电量显示足够了。
             * batt_last_ms == 0 表示"还没采过"，第一秒就采一次。
             *
             * 采集失败时**保持未知态**（battery_valid 保持 false），表盘继续
             * 显示 "--%"；下一次 10 秒再试，绝不把 0% 当成事实喂给界面。 */
            if (batt_last_ms == 0u ||
                (uint32_t)(now - batt_last_ms) >= W2_BATT_PERIOD_MS) {
                batt_last_ms  = now;
                st.battery       = w2_pmu_get_battery();
                st.battery_valid = w2_pmu_battery_valid();
                /* 充电状态只有在电量可信时才有意义（同一路 AUXADC/CHRDET） */
                st.is_charging   = st.battery_valid ? w2_pmu_is_charging() : false;
#ifdef W2_BOOT_REPORT
                /* 首次读数单独留一份给自检报告：百分比来自分段表，可能写错；
                 * mV 是 ADC 原始量，能独立验证分段表。 */
                s_rpt_batt_mv    = w2_pmu_get_battery_mv();
                s_rpt_batt_pct   = st.battery;
                s_rpt_batt_valid = st.battery_valid;
#endif
            }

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
