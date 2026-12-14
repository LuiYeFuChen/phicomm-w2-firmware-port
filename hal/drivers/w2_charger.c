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
#include "w2_dbg.h"                    /* w2_dbg_mark：阶段槽（BROM 可读） */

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
 * 返回失败步数（0=全部成功）。
 *
 * 【c31aedb 满电启动复位循环后的位置调整】本函数整体移出开机关键路径，
 * 只在 1Hz service（正常主循环 / 低电静置循环）里调用 —— 此时屏幕已亮、
 * CDC 已通，若序列触发 PMIC 级异常（suspect：charging_hw_init 的
 * USBDL_RST / 16s 看门狗武装时机），可被 CDC/BROM 阶段槽直接观测，
 * 不再表现为无声的 bootloader 复位循环。前后各有 w2_dbg_mark(17/18)。 */
static uint32_t w2_charger_apply_config(void)
{
    uint32_t fails = 0u;

    w2_dbg_mark(W2_ST_CHG_CFG_PRE);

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

    /* ⑥ 配置完立即喂一次充电看门狗：hal_charger_init 已把 16s 看门狗
     *    武装（CHRWDT_EN=1），从这里到下一个 1Hz feed 之间不能留裸窗口。 */
    (void)hal_charger_reset_watchdog_timer();

    w2_dbg_mark(W2_ST_CHG_CFG_DONE);
    w2_charger_read_regs();
    return fails;
}

void w2_charger_init(void)
{
    /* 【41af217 复盘升级】boot 期零 charger 调用（含探测）。
     *
     * 控制组实验（主理人）：1438d95 重编版满电启动正常 → 环境/工具链
     * 无罪，bug 在 8f6f966..41af217 新增的 boot 路径代码里。41af217 已把
     * 配置移出 boot，剩下的探测路径（CHRDET 读 + 4 次寄存器快照）经源码
     * 复核全部是纯 PMU 寄存器读（hal_charger_get_charger_detect_status
     * 无轮询；底层 Wrap_D2D_I2C_Read 重试有界 ≤60 次），调用顺序也在
     * w2_pmu_init() 之后 —— 静态已无可疑点。但真机仍死，无法继续离线
     * 定位 → 按最小化原则把探测也一并延后：本函数不再触碰任何 SDK/PMU
     * 接口，boot 关键路径与 1438d95 控制组完全一致。
     *
     * 代价：开机到主循环 1Hz 首调之间（数秒）充电处于硬件兜底模式 ——
     * 与修复前固件的常态相同，无风险。
     *
     * 探针保留（RAM 阶段槽 15/16，BROM 可读）：若下一轮真机仍异常，
     * w2_dbg_slot@0x10098BFC 的 [1]=末次阶段号可直接定位死点。 */
    s_charging   = false;
    s_cfg_fail   = 0u;
    s_configured = false;

    w2_dbg_mark(W2_ST_CHARGER_INIT);
    w2_dbg_mark(W2_ST_CHARGER_READY);
}

void w2_charger_service_1hz(void)
{
    bool plugged = false;

#ifdef W2_CHARGER_DISABLE
    /* 隔离实验开关（make W2_CHARGER_DISABLE=1）：
     * 2026-11-25 真机阶段槽证据 —— 应用能一路跑到主循环，最后一次 mark 是
     * 18(W2_ST_CHG_CFG_DONE)，即本函数的 apply_config 走完就复位；且只有
     * 插着 USB(plugged=true) 才触发。此处直接返回，把充电动作整体摘除，
     * 用来验证"无充电动作时应用能否稳定运行、USB 能否正常枚举"。
     * 注意：充电完全不工作，仅用于定位，不可作为发布配置。 */
    s_charging = false;
    (void)plugged;
    return;
#else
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
#endif /* W2_CHARGER_DISABLE */
}
