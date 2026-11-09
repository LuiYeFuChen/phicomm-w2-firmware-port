/* ==================================================================
 * w2_charger.c —— MT6385 PMIC 充电管理实现
 *
 * 官方序列对照（docs/官方充电配置逆向.md §2，反汇编锚点）：
 *   插入处理  do_chrdet_int_task 0x080241C8 区：插入 → 先小电流档
 *             （168mA）→ enable —— 我们简化为插入后直接一步到位配置
 *             到目标档（官方状态机随后也会提到定制档 364mA，中间态
 *             只存在亚秒级，省略不影响结果）；
 *   周期配置  battery_driver_turn_on_charging 0x080227BC：
 *             set_charging_current(定制档) → CV 43500（高压电池分支，
 *             dump 0x8A=0x1A 证明走的这条）→ 喂看门狗；
 *   看门狗    hal_charger_reset_watchdog_timer 0x0804029C：16s 超时，
 *             不喂 PMIC 强制断充 —— service_1hz() 每秒喂。
 *
 * SDK API 语义核实（hal_charger.c 源码）：
 *   · hal_charger_init() = calibration_cv_threshold_table() +
 *     charging_hw_init()（14 项保护寄存器 + 16s 看门狗使能），纯寄存器
 *     写、无状态守卫，可安全重复调用；
 *   · set_charging_current(x)：x*100µV 在降序 CS_VTH 表里取第一个 ≤x
 *     的档（向下取档）。要落官方档 8（36400µV/364mA），输入须 ∈
 *     [364,392)mA；SDK 枚举无 370，用 HAL_CHARGE_CURRENT_380_MA
 *     （38000µV → 档 8），与官方 dump 0x8B=0x8 完全一致；
 *   · set_constant_voltage() 内部先查 CHRDET，未插充电器直接报错不写
 *     寄存器 —— 所以配置必须在插入检测之后做；
 *   · enable(true/false) 写 NORM_CHR_EN（+HWCV_EN）。
 *
 * HIGH_BATTERY_VOLTAGE_SUPPORT：charging_hw_init() 里 VBAT_OV_VTH 的
 * 4.4V 档（官方 dump 0x8D=4.4V）要求定义该宏 —— Makefile 已加
 * -DHIGH_BATTERY_VOLTAGE_SUPPORT（对照官方 dump，W2 是 4.35V 高压电池）。
 * ================================================================== */
#include <stdbool.h>

#include "hal_charger.h"               /* SDK 充电块 API + 档位枚举     */
#include "hal_pmu_wrap_interface.h"    /* pmu_get_register_value（诊断读回）*/
#include "hal_mt2523_pmu_platform.h"   /* PMU_CHR_CON0/2/3/4 地址宏     */

#include "w2_charger.h"

/* ---- 内部状态 ---- */
static bool     s_configured;   /* 当前插入周期内已完成完整配置 */
static bool     s_charging;     /* 最近一次 service 采样的 CHRDET */
static uint32_t s_cfg_fail;     /* 最近一次配置的失败步数（0=全成功） */
static w2_charger_regs_t s_regs;

bool w2_charger_is_charging(void)
{
    return s_charging;
}

uint32_t w2_charger_cfg_fail(void)
{
    return s_cfg_fail;
}

const w2_charger_regs_t *w2_charger_regs(void)
{
    return &s_regs;
}

/* 诊断快照：读 PMU 0x87/0x89/0x8A/0x8B 低 8 位。
 * 用掩码 0xFF 而非整个 16 位 —— pmu_get_register_value 返回
 * unsigned char，整字读会被截断；这几个寄存器的有效位段全在低字节。 */
static void w2_charger_read_regs(void)
{
    s_regs.reg87 = (uint8_t)pmu_get_register_value(PMU_CHR_CON0, 0xFFu, 0);
    s_regs.reg89 = (uint8_t)pmu_get_register_value(PMU_CHR_CON2, 0xFFu, 0);
    s_regs.reg8a = (uint8_t)pmu_get_register_value(PMU_CHR_CON3, 0xFFu, 0);
    s_regs.reg8b = (uint8_t)pmu_get_register_value(PMU_CHR_CON4, 0xFFu, 0);
}

/* 完整充电配置（官方 battery_driver_turn_on_charging 的轻量复刻）。
 * 前置条件：CHRDET=1（set_constant_voltage 内部会再查一次）。
 * 返回失败步数（0=全部成功）。 */
static uint32_t w2_charger_apply_config(void)
{
    uint32_t fails = 0u;

    /* ① SDK init：14 项保护寄存器（VCDT/USBDL/BC11/CSDAC/BATON/ULC/
     *    LOW_ICH_DB…）+ 16s 充电看门狗使能。幂等，重复调用无害。 */
    if (hal_charger_init() != HAL_CHARGER_STATUS_OK) {
        fails++;
    }

    /* ② 充电电流 → 档 8 = 364mA（官方 dump 0x8B=0x8）。
     *    输入 380mA → 38000µV → 降序表第一个 ≤ 的是 36400（档 8）。 */
    if (hal_charger_set_charging_current(HAL_CHARGE_CURRENT_380_MA)
            != HAL_CHARGER_STATUS_OK) {
        fails++;
    }

    /* ③ CV ≈ 4.35V（官方 dump 0x8A=0x1A，高压电池 + efuse trim） */
    if (hal_charger_set_constant_voltage(HAL_BATTERY_VOLT_04_3500_V)
            != HAL_CHARGER_STATUS_OK) {
        fails++;
    }

    /* ④ 输入过压阈值 7V（官方 dump 0x88 [7:4]=0xB） */
    if (hal_charger_set_high_voltage_threshold(HAL_BATTERY_VOLT_07_0000_V)
            != HAL_CHARGER_STATUS_OK) {
        fails++;
    }

    /* ⑤ 软件总使能（NORM_CHR_EN=1，硬件自动模式已由 init 关闭） */
    if (hal_charger_enable(true) != HAL_CHARGER_STATUS_OK) {
        fails++;
    }

    w2_charger_read_regs();
    return fails;
}

void w2_charger_init(void)
{
    bool plugged = false;

    (void)hal_charger_get_charger_detect_status(&plugged);
    s_charging = plugged;

    if (plugged) {
        /* 开机即插着：立即配置到位（官方也是插入事件里就配） */
        s_cfg_fail   = w2_charger_apply_config();
        s_configured = (s_cfg_fail == 0u);
    } else {
        s_cfg_fail   = 0u;
        s_configured = false;
        w2_charger_read_regs();   /* 记录复位默认值（对照逆向文档 §5-4） */
    }
}

void w2_charger_service_1hz(void)
{
    bool plugged = false;

    (void)hal_charger_get_charger_detect_status(&plugged);

    if (plugged) {
        if (!s_configured) {
            /* 新插入 / 开机后首次 / 看门狗断充后重建：完整配置 */
            s_cfg_fail   = w2_charger_apply_config();
            s_configured = (s_cfg_fail == 0u);
        } else {
            /* 关键：16s 看门狗窗口内必须喂，否则 PMIC 强制断充 */
            (void)hal_charger_reset_watchdog_timer();
        }

        /* 看门狗断充检测：0x87 bit4（NORM_CHR_EN）被硬件清 0 说明
         * 看门狗踢了 —— 标记未配置，下个周期重新 apply。 */
        if (s_configured) {
            uint32_t en = pmu_get_register_value(
                PMU_RG_NORM_CHR_EN_ADDR,
                PMU_RG_NORM_CHR_EN_MASK,
                PMU_RG_NORM_CHR_EN_SHIFT);
            if (en == 0u) {
                s_configured = false;
            }
        }
    } else {
        /* 拔出：软件断充（enable(false) 清 NORM_CHR_EN/HWCV_EN），
         * 未充电时看门狗不用喂（官方 BM 同样只在充电态喂）。 */
        if (s_configured) {
            (void)hal_charger_enable(false);
            s_configured = false;
        }
        s_cfg_fail = 0u;
    }

    s_charging = plugged;
    w2_charger_read_regs();
}
