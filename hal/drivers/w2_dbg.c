/*
 * W2 启动进度探针 —— 时间编码版
 *
 * 为什么放弃所有"写存储再读回来"的方案：
 *
 *   flash 0x083F0000  应用擦写自己正在执行的 NOR，XIP 下 CPU 在 SFI 控制器上
 *                     stall，被看门狗打断。实测：应用一跑、约 9 秒后 BROM
 *                     回来，flash 一个字节没变。
 *
 *   VRAM 0x1000xxxx   BROM 读 0x1xxxxxxx 窗口一律返回 0（.data 起始地址
 *                     0x100015A0 读出来也是全 0），该窗口不在 BROM 解码范围。
 *
 *   RAM  0x0000xxxx   启动代码第一件事就是往 0xA0881000 写重映射表：
 *                       Remap_Entry_HI0 = 0x10000023
 *                       Remap_Entry_LO0 = 0x00000000
 *                     即"逻辑 0x00000000 → 物理 0x10000000"。应用跑在重映射
 *                     之后，BROM 跑在重映射之前，两边根本不是同一套地址。
 *                     应用往 0x000F0000 写，实际落到物理 0x100F0000，
 *                     BROM 读物理 0x000F0000 当然看不到。
 *
 * 三条通道全堵死，于是换成不依赖任何存储的办法：**把阶段号编码成时间**。
 *
 *   每执行到一个阶段，先喂一次狗，再忙等 DBG_STEP_MS 毫秒。
 *   喂狗保证"只要还在推进就不复位"；一旦卡死，最后一次喂狗之后 15 秒复位。
 *   于是卡得越深，间隔越长：
 *
 *      间隔 ≈ 1s × 已执行阶段数 + WDT(15s) + 复位与 BROM 启动开销(约 1s)
 *
 *   => 阶段数 ≈ 间隔 - 16
 *
 * 这样一次刷写就能定位，不需要读任何存储。工具见 tools/brom_timing.py。
 *
 * 注意：如果初始化全部跑完，w2_dbg_done() 会关掉看门狗，设备不再复位，
 * BROM 也就不会回来——这本身就是"全跑完了"的信号。
 */

#include "w2_dbg.h"

#ifdef W2_SIM

void     w2_dbg_init(void)             { }
void     w2_dbg_mark(uint32_t stage)   { (void)stage; }
void     w2_dbg_done(void)             { }
void     w2_dbg_feed(void)             { }
uint32_t w2_dbg_last(void)             { return 0; }

#else  /* 真机 */

#include "hal_wdt.h"
#include "hal_gpt.h"
#include "hal_gpt_internal.h"   /* HAL_GPT_MS_PORT 定义在这里 */
#include "w2_lcd.h"             /* 故障钩子里用 w2_lcd_clear() 画闪烁信号 */

#ifndef W2_DBG_STEP_MS
#define W2_DBG_STEP_MS   1000u   /* 每个阶段固定延时，读工具据此换算阶段号 */
#endif
#define DBG_STEP_MS      W2_DBG_STEP_MS
#define DBG_WDT_SECONDS  15u

/* 阶段槽 —— 必须放在**非缓存**的 RAM 段。
 *
 * ⚠ 2026-11-25 真机定位到的坑：原来 slot 在 .bss（链接在 VRAM 0x1000xxxx）。
 *   应用开启 data cache 之后，对 slot 的写只落到 cache，不会立刻写回物理 RAM；
 *   而 BROM 是按物理地址读的，于是拿到的是**上一轮**的旧值。
 *   实测铁证：用 0xD6 触发一次启动后，[i2c] 日志已经重新出现在 RAM 里
 *   （证明应用确实跑到了 w2_i2c_init），但 slot 仍停在 stage=18/seq=55
 *   纹丝不动 —— 典型的 cache 行没有回写。若照这个读数判断，会误以为
 *   "应用根本没跑"，方向完全跑偏。
 *
 * .noncached_zidata 链接在 RAM(0x00000000) 段（见 main.c g_buf、
 * w2_hub.c 的同款处理），BROM 直接按物理地址读即可，既不受 cache 影响，
 * 也不需要做 VRAM→RAM 的别名换算。 */
volatile uint32_t w2_dbg_slot[4]
    __attribute__((section(".noncached_zidata"), aligned(8)));

static uint32_t s_seq;
static uint8_t  s_ready;

void w2_dbg_init(void)
{
    hal_wdt_config_t cfg;

    s_seq   = 0;
    s_ready = 0;

    w2_dbg_slot[0] = W2_DBG_MAGIC;
    w2_dbg_slot[1] = 1u;
    w2_dbg_slot[2] = 0u;

    /* 延时要用硬件定时器，先确保毫秒端口是开的 */
    hal_gpt_init(HAL_GPT_MS_PORT);

    cfg.mode    = HAL_WDT_MODE_RESET;
    cfg.seconds = DBG_WDT_SECONDS;
    if (hal_wdt_init(&cfg) == HAL_WDT_STATUS_OK) {
        hal_wdt_enable(HAL_WDT_ENABLE_MAGIC);
    }

    s_ready = 1u;
}

void w2_dbg_mark(uint32_t stage)
{
    if (!s_ready) {
        return;
    }
    s_seq++;
    w2_dbg_slot[1] = stage;
    w2_dbg_slot[2] = s_seq;

    /* 关键动作 1：喂狗。不喂的话看门狗按真实时间走，卡在哪都是 15 秒后复位，
     *             延时等于白加。喂了之后，复位时刻 = 最后一次喂狗 + 15 秒，
     *             于是"间隔"才携带阶段号信息。 */
    hal_wdt_feed(HAL_WDT_FEED_MAGIC);

    /* 关键动作 2：每个阶段固定延时，把阶段号编码进时间轴。
     * 关掉探针（DBG_STEP_MS==0）时必须整段跳过 —— 不去赌
     * hal_gpt_delay_ms(0) 是安全的。 */
    if (DBG_STEP_MS != 0u) {
        hal_gpt_delay_ms(DBG_STEP_MS);
    }
}

void w2_dbg_done(void)
{
    w2_dbg_slot[1] = W2_DBG_DONE_MAGIC;
    /* 注意：hal_wdt_disable() 在这颗芯片上**无效**（万次实测仍然 15 秒复位），
     * 所以这里不再指望它。真正的续命手段是主循环里的 w2_dbg_feed()。 */
    hal_wdt_disable(HAL_WDT_DISABLE_MAGIC);
    hal_wdt_feed(HAL_WDT_FEED_MAGIC);
}

void w2_dbg_feed(void)
{
    hal_wdt_feed(HAL_WDT_FEED_MAGIC);
}

uint32_t w2_dbg_last(void)
{
    return s_seq;
}

/* 给 SDK 内部插桩用的弱钩子（hal_display_lcd.c 里以 weak 声明调用）。
 *
 * 特殊约定：id 80/81 是 exception_handler.c 在 **HardFault 入口** 调用的。
 * 板子没有可读日志，故障现场必须留下肉眼可见的信号，否则"崩了"和"卡住"
 * 长得一模一样（都是最后一次喂狗后 15 秒复位）。
 * 这里在 id==81 时直接转入**红蓝交替闪**并且永不返回：
 *   · 闪烁 = HardFault（与所有静态关卡颜色都不冲突）
 *   · 同时持续喂狗，避免 15 秒后看门狗复位把现场抹掉 */
void w2_dbg_hook(uint32_t id)
{
    if (id == 81u) {
        for (;;) {
            w2_lcd_clear(0xF800u);        /* 红 */
            w2_dbg_feed();
            hal_gpt_delay_ms(150);
            w2_lcd_clear(0x001Fu);        /* 蓝 */
            w2_dbg_feed();
            hal_gpt_delay_ms(150);
        }
    }
    w2_dbg_mark(id);
}

#endif /* W2_SIM */
