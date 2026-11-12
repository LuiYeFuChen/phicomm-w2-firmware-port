/* ==================================================================
 * w2_charger.h —— MT6385 PMIC 充电管理（轻量复刻官方序列，不用 BM 中间件）
 *
 * 背景（docs/官方充电配置逆向.md）：本工程此前对充电块零配置——只调过
 * pmu_init()（LDO）与 hal_charger_meter_init()（只读 ADC），PMIC 充电块
 * 处于复位默认的硬件兜底小电流模式（充电电流低且不受控，与用户"充电
 * 不稳定、电流低"的现象吻合）。官方标准（运行态 PMU dump 实测）：
 *   PMU 0x8B RG_NORM_CS_VTH = 8   → 364mA 快充档
 *   PMU 0x8A RG_VBAT_NORM_CV_VTH = 0x1A → CV ≈ 4.35V（高压电池）
 *   PMU 0x88 RG_VCDT_HV_VTH = 0xB → 输入过压阈值 7V
 *   PMU 0x96 CHRWDT_TD=2/EN=1     → 16s 充电看门狗（不喂强制断充！）
 *
 * 不移植 MTK battery_management 中间件（依赖 FreeRTOS timer/thread，与
 * 裸机主循环冲突）。用 SDK hal_charger API（已在构建内）轻量复刻官方
 * 的"插入检测 → 电流/CV/输入过压配置 → 使能 → 周期喂狗"序列。
 *
 * 线程模型：裸机主循环直调；w2_charger_service_1hz() 由调用方保证 1Hz
 * 节奏（正常主循环 1Hz 分支与低电静置充电循环共用）。
 * ================================================================== */
#ifndef W2_CHARGER_H
#define W2_CHARGER_H

#include <stdint.h>
#include <stdbool.h>

/**
 * @brief  充电管理初始化（开机调一次，w2_pmu_init() 之后）。
 *         **boot 期零 charger 调用**：不做 CHRDET 读取、不做寄存器
 *         快照、不做任何 PMU 访问 —— 只初始化内部状态 + 写 BROM 可读
 *         阶段槽（15/16）。全部充电活动（探测/配置/喂狗）统一由
 *         w2_charger_service_1hz() 在主循环（或低电静置循环）里完成。
 *         （c31aedb/41af217 满电启动复位循环复盘：控制组证实 bug 在
 *         新增 boot 路径代码，静态排查探测路径无可疑点后按最小化
 *         原则全部延后——boot 序列与控制组 1438d95 完全一致。）
 */
void w2_charger_init(void);

/**
 * @brief  1Hz 充电服务（主循环 1Hz 分支与低电静置循环共用）：
 *         ① 检测 CHRDET，插入且未配置 → 完整配置（电流/CV/7V/使能）；
 *         ② 已配置且插着 → hal_charger_reset_watchdog_timer()——
 *            16s 不喂 PMIC 强制断充，这是本模块存在的关键；
 *         ③ 拔出 → hal_charger_enable(false)，清配置状态；
 *         ④ 顺带刷新诊断寄存器快照（BATT? 读回用），并检测看门狗
 *            断充（0x87 bit4 被硬件清 0 → 下个周期重新配置）。
 */
void w2_charger_service_1hz(void);

/** @brief 最近一次 service 采样的充电器插入状态（CHRDET） */
bool w2_charger_is_charging(void);

/** @brief 配置失败计数（0 = 最近一次配置全部成功；诊断用） */
uint32_t w2_charger_cfg_fail(void);

/* ---- 诊断寄存器快照（BATT? 读回，对照官方充电配置逆向.md §1）----
 * PMU 偏移 0x87/0x89/0x8A/0x8B 的低 8 位原值。
 * 真机核对点：充电时 0x8B 低 4 位应为 0x8（364mA 档）、0x8A 低 6 位
 * 应为 0x1A（CV≈4.35V）、0x87 bit4（NORM_CHR_EN）应为 1。 */
typedef struct {
    uint8_t reg87;   /* CHR_CON0：bit5 CHRDET / bit4 NORM_CHR_EN / bit2 自动模式 */
    uint8_t reg89;   /* CHR_CON2：CV/CC/CS 使能 + 充电阶段只读位 */
    uint8_t reg8a;   /* CHR_CON3：CV 阈值（官方 0x1A）           */
    uint8_t reg8b;   /* CHR_CON4：电流 DAC 档位（官方 0x8）      */
} w2_charger_regs_t;

const w2_charger_regs_t *w2_charger_regs(void);

#endif /* W2_CHARGER_H */
