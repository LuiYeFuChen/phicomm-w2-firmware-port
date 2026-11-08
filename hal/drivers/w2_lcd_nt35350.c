/*
 * W2 屏幕驱动实现：Novatek NT35350 / 320x320 / MIPI DSI
 *
 * 参数来源：原厂 4MB flash 备份的定点反汇编，逐条见 docs/屏幕参数.md。
 *
 * 与原厂实现的差异（有意为之）：
 *   1. 不走 bsp_lcd 的 lcm_list 探测 —— 列表里没有 NT35350，探测必然失败；
 *   2. 不启用 TE —— 本工程构建未定义 MTK_TE_ENABLE，改用普通 HS 传输；
 *   3. flush 用阻塞方式等 DMA 结束，配合 LVGL 单缓冲；
 *   4. 初始化命令序列**原样照抄**，包括第 6 条那个 WC 与实发字数不符的怪现象。
 */

#include "hal_platform.h"

#ifdef HAL_DISPLAY_LCD_MODULE_ENABLED

#include "hal_display_lcd.h"
#include "hal_display_dsi.h"
#include "hal_display_lcd_internal.h"   /* LCD_IS_RUNNING：等 DMA 搬完 */
#include "hal_display_dsi_internal.h"   /* lcd_dsi_register_ptr / ULPM 字段 */
#include <string.h>                     /* memset：圆外整段涂黑 */

/* 2026-11-08：flush 分段计时（诊断 690ms/帧 到底花在哪）。
 * 用 w2_hal_millis()（32K GPT，可靠时基），不依赖可能不走字的 1M 端口。
 * 单位是毫秒，分辨率 1ms；目标是区分"几十毫秒"和"几百毫秒"，够用。 */
extern uint32_t w2_hal_millis(void);
volatile uint32_t g_flush_t_pixels;   /* 像素预处理 */
volatile uint32_t g_flush_t_dsi;      /* 图层/ROI/CASET/发 0x2C */
volatile uint32_t g_flush_t_wait;     /* 结尾 FRAME_DONE 等待 */
#include "hal_display_color.h"          /* hal_display_color_init：色彩引擎 */
#include "hal_gpt.h"
#include "hal_flash.h"                  /* 诊断快照落 flash，复位后 BROM 读回 */
#include "hal_gpio.h"                   /* GPIO_44：面板模拟电源使能 */
#include "hal_pinmux_define.h"          /* HAL_GPIO_43_LPTE / 44_DISP_PWM */
#include "hal_display_pwm.h"            /* DISP_PWM：原厂真正的背光通路 */
#include "hal_isink.h"                  /* 兜底：PMU ISINK 电流沉 */

#include "w2_lcd.h"
#include "w2_dbg.h"

/* DSI 寄存器基址指针（SDK 在 hal_display_dsi_internal.c 里定义，
 * 头文件没有 extern 出来，这里自己声明） */
extern volatile LCD_DSI_REGISTER_T *lcd_dsi_register_ptr;

/* LCD_BASE = 0xA0450000，命令/数据窗口 = +0xF80 / +0xF90 */
#define W2_LCD_CMD_ADDR     (0xA0450000u + 0xF80u)
#define W2_LCD_DATA_ADDR    (0xA0450000u + 0xF90u)
/* 【必须用 LCM_8BIT_24_BPP_RGB888_1 = 0x20，不能用枚举值 4】
 *
 * 一度以为"FORMAT 只有 3 位，传 0x20 会被截成 0"，于是改成枚举 4 —— 这是错的，
 * 而且正是黑屏的直接原因。真相在 SDK 的**解码**一侧：
 *
 *   display_lcd_apply_setting() / display_lcd_init_te() 都是
 *       fmt = (value & 0x38) >> 3;
 *
 * 也就是说格式码必须在 bit5..3。手里有 0x18(RGB666)=0b011000、(0x20)=0b100000、
 * 0x50(RGB565)=0b101000，全都被这条解码正确解出 3 / 4 / 2，可以反证。
 *
 * 传枚举值 4 → 寄存器 0x80000004 → (4 & 0x38)>>3 = 0 = RGB332
 *   → apply_setting() 的 switch 落到 default，**在写 DSI_PS_WC 之前就 return**
 *   → PSCON 恒为 0 → 长包声明 0 字节 → DSI 引擎永远等数据 → DSI_BUSY(bit31) 死锁
 *   → FRAME_DONE 不来、面板收不到任何像素 → 全黑。
 * 这与实测完全吻合：PSCON=0、INTSTA=0x80000000、FRAME_DONE 15/15 超时。
 *
 * 之前"传 0x20 会变成 0"的观测，真实原因是当时绕过 hal_display_lcd_init() 直接调
 * display_lcd_init()，全局 lcd_config.main_lcd_output_format 没被赋值，
 * 后面 hal_display_lcd_config_roi() 用 0 覆盖了 FORMAT。现在走 hal_ 外壳，
 * 该全局会被正确设置，0x20 能一路带到寄存器。 */
/* ==================================================================
 * 【显示管线方案总开关】由 Makefile 的 W2_LCD_OFFICIAL_24BPP ?= 1 统一驱动。
 * 一组开关同时决定四个量，默认走官方新方案，回退只需一条 make 命令：
 *
 *   W2_LCD_OUTPUT_FMT   —— 输出格式码（必须落在 bit5..3，见上面 :48-68 的解码说明）
 *   W2_LCD_DCS_3A_VALUE —— 首次送显前补发的 DCS 0x3A 命令字
 *   W2_LCD_SWAP_RG      —— CPU 逐像素 R/G 交换分支是否编入
 *   W2_LCD_CPU_PIXFIX   —— w2_lcd_flush() 是否调用 lcd_pixels_fix()（默认不定义）
 *
 *  =1（默认，本轮改法）：官方 24bpp 方案
 *      RGB565 图层输入 + 24bpp RGB888 输出，565→888 由 LCD 硬件引擎完成，
 *      CPU 不碰像素。对照 SDK 例程
 *      apps/display_drawing_image/src/display_demo.c:100/110 ——
 *      roi.main_lcd_output = lcm_setting.main_lcd_output（24bpp），
 *      layer.color_format  = HAL_DISPLAY_LCD_LAYER_COLOR_RGB565。
 *      输出 0x20、DCS 0x3A<-0x09、SWAP_RG=0、不调用 lcd_pixels_fix()。
 *  =0（回退）：改之前可用的 16bpp + SWAP 方案
 *      输出 0x50、DCS 0x3A<-0x05、SWAP_RG=1、调用 lcd_pixels_fix()。
 *
 * 为什么默认换回 24bpp：真机分段计时 word56/57/58 显示 430ms/帧 全耗在
 * lcd_pixels_fix() —— 102400 个 .noncached_zidata 像素逐点圆裁剪 + R/G 交换。
 * 圆外区域物理上被钢圈遮住、roi 背景已是 0x0000、full_refresh=1 每帧整屏
 * 重画不会残留，这个 CPU 循环本来就不该存在；R/G 反相改由输出格式与面板
 * 0x3A 保持一致来解决。旧代码一概不删，全部用宏隔离，回退命令见 Makefile。
 * ================================================================== */
#if !defined(W2_LCD_OFFICIAL_24BPP)
#define W2_LCD_OFFICIAL_24BPP 1     /* 脱离 Makefile 单独预处理时的兜底：默认新方案 */
#endif

#if W2_LCD_OFFICIAL_24BPP
#define W2_LCD_OUTPUT_FMT   0x20u  /* LCM_8BIT_24_BPP_RGB888_1：(0x20 & 0x38)>>3 = 4 */
#define W2_LCD_DCS_3A_VALUE 0x093A1500u  /* DCS 0x3A <- 0x09（24bpp），原厂值 */
#else
#define W2_LCD_OUTPUT_FMT   0x50u  /* LCM_16BIT_16_BPP_RGB565_1：(0x50 & 0x38)>>3 = 2 = RGB565
                                     *
                                     * 以下是 16bpp 回退分支的历史背景（原注释原样保留）：
                                     * 为什么从 24bpp 改回 16bpp：
                                     * 图层给的是 RGB565（每像素 2 字节），而输出设成 24bpp 时
                                     * 实测面板显示的是"整屏绿色 + 随机杂块"。把 LVGL 的紫色
                                     * 0x7A00C8 换成 RGB565 是 0x7819，字节序列 19 78 19 ——
                                     * 正好被当成 RGB888 三字节读出来就是绿色 (0x19,0x78,0x19)。
                                     * 也就是说引擎没有在 565→888 之间做转换，而是按输出位深
                                     * 直接消费源字节。统一成 16bpp 后三方（图层 / 输出 / 面板
                                     * 0x3A）全部一致，也顺带把 DSI 数据量减半。
                                     *
                                     * 【2026-11-09 真机复核：上面这段归因是错的，别再据此
                                     *  判断 24bpp 不可用】当时的真正原因是**面板侧 0x3A
                                     *  仍停在初始化序列的 0x06（18bpp）**，我们从没补发
                                     *  原厂 BlockWrite 里的 0x093A1500（0x3A<-0x09 24bpp），
                                     *  于是主机按 24bpp 送、面板按 18bpp 收，字节自然错位。
                                     *  本次在 nt35350_send_mem_write() 里补回 0x09 之后，
                                     *  24bpp + RGB565 图层真机颜色完全正常（蓝色刻度、
                                     *  白色数字、绿色电量），且 CPU 不再需要逐像素交换。
                                     *  即：565→888 由 LCD 硬件完成，与官方 demo 一致。
                                     *  保留这段注释只为说明 =0 回退分支的来历。 */
#define W2_LCD_DCS_3A_VALUE 0x053A1500u  /* DCS 0x3A <- 0x05（16bpp） */
#endif

/* W2_LCD_SWAP_RG 由 Makefile 显式传入（新方案 0 / 回退 1）。
 * 这里只做「脱离 Makefile 单独预处理本文件」时的兜底，避免行为漂移；
 * 下方 :1259 那组 #ifndef 是更早期的就地兜底，顶部一旦定义它就不再生效。 */
#if !defined(W2_LCD_SWAP_RG)
#if W2_LCD_OFFICIAL_24BPP
#define W2_LCD_SWAP_RG 0
#else
#define W2_LCD_SWAP_RG 1
#endif
#endif

/* W2_LCD_CPU_PIXFIX 默认【不定义】：w2_lcd_flush() 里那句 lcd_pixels_fix()
 * 被 #if defined(...) && ... 剪掉，但 t0/t1 分段计时保留，word56 应归零。
 * 只有 Makefile 的回退分支（W2_LCD_OFFICIAL_24BPP=0）才传 =1。 */

/* 原厂上电默认亮度就是 30（0x080C46C0: movs r0,#30） */
#define W2_LCD_BL_DEFAULT   30

/* 等 TE_RDY 的上限。TE 周期 = 1/60s ≈ 16.7 ms，这里给 3 个周期左右。
 *
 * 官方 display_dsi_start_bta_transfer() 里这一句是无超时的
 *     while (TE_RDY_INT_FLAG == 0);
 * 面板不出 TE 时它就永久卡死。我们保留官方流程，但加下限：
 * 等不到就退回普通发送，同时把 s_te_ok 记下来供自检编码。 */
#define W2_TE_WAIT_MAX      400000u

static uint8_t s_bl_level = 0xFF;   /* 0xFF = 还没设过 */

/* internal 头里的 LCD_IS_RUNNING 宏依赖这个指针（SDK 的 board 层也是这么 extern 的） */
extern volatile LCD_REGISTER_T *lcd_register_ptr;

/* ------------------------------------------------------------------ */
/* 基础：发一条单字命令                                                 */
/*                                                                     */
/* 为什么不直接用 hal_display_dsi_set_command_queue(..., true)：        */
/* SDK 的 force_update 分支是                                          */
/*     while (LCD_DSI_INTSTA_REGISTER.field.CMD_DONE_INT_FLAG == 0);    */
/* 没有任何超时。只要有一条包发不出去（WC 与实际字数不符、DSI 时钟没起来、 */
/* 引擎被上一条 Stream Start 拖住……），整个启动就永久卡死在这里，          */
/* 而且现场什么都看不到。这里改成"不阻塞 + 自己限次轮询"。                 */
/* ------------------------------------------------------------------ */
/* 轮询上限刻意压到 1 ms 量级：既保证"永不无限等"，又让每个标记之间
 * 的代码耗时稳定在微秒级 —— 时间编码法才能准确换算阶段号。 */
#define W2_CMDQ_POLL_MAX   20000u

/*
 * 发一个命令队列，流程照 MTK 自家 Linux 驱动 mtk_dsi.c 写：
 *
 *   mtk_dsi_wait_for_idle()                 先等 DSI_BUSY(INTSTA bit31) 清零
 *   mtk_dsi_cmdq(); mtk_dsi_start();        写队列 + 启动
 *   mtk_dsi_wait_for_irq_done(2000ms)       等完成位
 *   do { write(DSI_RACK, RACK); }           应答，再等 BUSY 清零
 *   while (read(DSI_INTSTA) & DSI_BUSY);
 *
 * SDK 的 hal_display_dsi_set_command_queue() 只做了中间两步：不查 BUSY、
 * 也从不写 RACK。官方 bsp_lcd 之所以没暴露这个缺陷，是因为它每次操作都被
 * bsp_lcd_power_on()/bsp_lcd_power_off() 包着（后者会 hal_display_dsi_deinit()
 * 并关 MTCMOS），DSI 引擎每次重建；我们一直通电连续发命令，攒到第 7 条时
 * 引擎还挂在上一条的 BUSY 状态，新包被丢、CMD_DONE 永不到来 —— 现场表现
 * 就是永久卡在"第 7 条 DCS 命令"。
 */
/* 统计 DSI 命令超时次数。用来判断"命令到底有没有真的发出去"：
 * 全 0 说明每一条都等到了 CMD_DONE（DSI 确实在发波）；
 * 非 0 说明连控制器的完成位都拿不到（PLL/时钟/引擎没起来）。 */
static uint32_t s_dcs_fail;

/* 初始化过程中（原厂位置）读到的面板 ID 等级，编码成秒数：
 * 0=读失败 / 10=ID 不像 NT35xxx / 20=部分对上 / 30=完全符合原厂判据。 */
static uint32_t s_id_penalty;

/* 推帧过程中采到的两个事实，供屏幕自检编码进复位间隔：
 *   s_run_seen  —— 写下 START 位之后，LCD 引擎有没有真的进入 RUN。
 *                  0 表示引擎压根没启动（ROI/触发配置问题）。
 *   s_fd_seen   —— 有没有等到 FRAME_DONE。
 *                  0 表示这一帧从来没"搬完"过。 */
static uint8_t  s_run_seen;
static uint8_t  s_fd_seen;

/* LCD 控制器寄存器块到底能不能写进去。这是"电源/时钟到底通没通"的直接判据：
 *   s_init_rc_fail —— display_lcd_init() 自己的回读自检失败了（块不响应）
 *   s_roi_zero     —— 写完 ROI 尺寸后回读为 0（块活着的话必然是 0x01400140） */
static uint8_t  s_init_rc_fail;
static uint8_t  s_roi_zero;

/* apply_setting() 的返回值与它写完之后的 PSCON，作为"包大小到底有没有被写进去"
 * 的直接证据。s_apply_rc 非 0 就是格式码没被识别（走 default 提前 return）。 */
static int32_t  s_apply_rc = -999;

/* 图层窗口的行/列是否按"交换"填（见 w2_lcd_flush 里的说明），仅用于对照实验 */
/* apply_setting() 刚返回时的 PSCON 快照。用快照而不是事后读实时寄存器，
 * 避免后续（帧结束、teardown）有别的代码改动它造成假阴性。 */
static uint32_t s_pscon_apply;

/* TE 同步到底通不通。
 *   s_te_ok = 1 —— BTA 请求发出后等到了 TE_RDY，面板确实在输出 TE 脉冲。
 *   s_te_ok = 0 —— 等不到，已退回普通发送。
 * 这是"面板是否真的开始工作"最直接的一个指标：TE 是面板主动发出的，
 * 只有面板内部时序发生器跑起来、并且收到过 DCS 0x35 才会输出。 */
static uint8_t  s_te_ok;

/* 手动 exit_ulps 是否等到 SLEEPOUT_DONE（PHY 是否真正退出 ULPS）。 */
static uint8_t  s_ulps_ok;

/* ================================================================== */
/* 阶段快照：把寄存器状态写进 RAM 固定地址，复位后由 BROM 读回           */
/*                                                                    */
/* 这颗芯片没有串口日志，之前只能把状态编码成"复位间隔"（1 bit/10s），   */
/* 太慢。改成写 RAM 后，一次复位就能拿到全部寄存器值。                   */
/*                                                                    */
/* 地址选 0x003FF000：RAM 区 0x00000000..0x00400000 共 4MB，            */
/* 固件只用了开头 5.6KB（.ram_text），末尾这一页不会被覆盖。             */
/* 每个阶段占 0x80 字节，互不干扰。                                     */
/* ================================================================== */
#define W2_DIAG_STRIDE      40u
#define W2_DIAG_MAGIC       0x57324447u    /* "W2DG" */
#define W2_DIAG_END         0xDEADBEEFu
/* hal_flash_* 的地址是「相对 flash 基址的偏移」：
 *   writeRawDiskData: dest = MTD.BaseAddr + addr，且首先判 addr >= DiskSize。
 * 传绝对地址 0x08060000 会被判 WRONG_ADDRESS 直接拒掉（之前踩过）。
 * 这里用偏移；对应 BROM 读回的绝对地址 = 0x08000000 + 偏移。 */
#define W2_DIAG_FLASH_ADDR  0x00061000u    /* 绝对 0x08061000：阶段 0..3 */
#define W2_DIAG_FRAME_ADDR  0x00062000u    /* 绝对 0x08062000：送帧时间序列 */

/* 运行期累积在 .bss（VRAM，跑的时候有效），最后一次性落到 flash。
 * SRAM 会被 BROM 自己覆盖、VRAM 在下载模式断电，只有 flash 一定保留，
 * 所以 flash 是这块板子上唯一可靠的日志通道。 */
volatile uint32_t g_w2_diag[5][W2_DIAG_STRIDE];
/* hal_flash 擦/写的返回码。flash 写不进去时，只能靠这两个值定因：
 *   -3 地址错 / -5 未初始化 / -7 擦除失败 …… */
volatile int32_t  g_flash_rc[2];

void w2_diag_flush_to_flash(void)
{
    g_flash_rc[0] = (int32_t)hal_flash_erase(W2_DIAG_FLASH_ADDR, HAL_FLASH_BLOCK_4K);
    g_flash_rc[1] = (int32_t)hal_flash_write(W2_DIAG_FLASH_ADDR,
                                             (const uint8_t *)g_w2_diag,
                                             4u * W2_DIAG_STRIDE * 4u);

    /* 送帧时间序列单独一个扇区（和上面分开写，避免单次写入过长） */
    hal_flash_erase(W2_DIAG_FRAME_ADDR, HAL_FLASH_BLOCK_4K);
    hal_flash_write(W2_DIAG_FRAME_ADDR,
                    (const uint8_t *)g_w2_diag[4],
                    W2_DIAG_STRIDE * 4u);
}

/* 送帧之后的时间序列：直接回答「DSI_BUSY 是正在传，还是永远传不完」。
 * t=0 / +1ms / +20ms / +200ms 各采一组，看 FRAME_DONE(bit4) 和 BUSY(bit31)
 * 有没有变化；同时回读图层/ROI 寄存器，确认引擎侧真的拿到了有效窗口。 */
void w2_diag_frame_timeline(void)
{
    volatile uint32_t *p = g_w2_diag[4];
    const uint16_t dly[3] = { 1u, 20u, 200u };
    uint32_t k;

    p[0] = W2_DIAG_MAGIC;
    p[1] = 4u;

    for (k = 0u; k < 4u; k++) {
        if (k != 0u) {
            hal_gpt_delay_ms(dly[k - 1u]);
        }
        p[2u + k * 5u + 0u] = lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.value;
        p[2u + k * 5u + 1u] = lcd_register_ptr->lcd_sta_register.value;
        p[2u + k * 5u + 2u] = lcd_dsi_register_ptr->LCD_DSI_STATE_DBG0_REGISTER.value;
        p[2u + k * 5u + 3u] = lcd_dsi_register_ptr->LCD_DSI_PSCON_REGISTER.value;
        p[2u + k * 5u + 4u] = lcd_register_ptr->lcd_start_register.value;
    }

    /* 22..31：引擎侧配置回读 */
    p[22] = lcd_register_ptr->lcd_wroisize_register.value;
    p[23] = lcd_register_ptr->lcd_wroicon_register.value;
    p[24] = lcd_register_ptr->lcd_wroicadd_register.value;
    p[25] = lcd_register_ptr->lcd_wroidadd_register.value;
    p[26] = lcd_register_ptr->lcd_layer_register[0].lcd_lwinadd_register.value;
    p[27] = lcd_register_ptr->lcd_layer_register[0].lcd_lwinsize_register.value;
    p[28] = lcd_register_ptr->lcd_layer_register[0].lcd_lwincon_register.value;
    p[29] = lcd_register_ptr->lcd_layer_register[0].lcd_lwinpitch_register.value;
    p[30] = lcd_register_ptr->lcd_tecon_register.value;
    p[31] = (uint32_t)s_te_ok | ((uint32_t)s_fd_seen << 1) | ((uint32_t)s_run_seen << 2);
    p[39] = W2_DIAG_END;
}

void w2_diag_record(uint32_t stage)
{
    volatile uint32_t *p;

    if (stage > 3u) {
        return;
    }
    p = g_w2_diag[stage];

    p[0]  = W2_DIAG_MAGIC;
    p[1]  = stage;
    /* --- DSI 控制器 --- */
    p[2]  = lcd_dsi_register_ptr->LCD_DSI_START_REGISTER.value;
    p[3]  = lcd_dsi_register_ptr->LCD_DSI_STATUS_REGISTER.value;
    p[4]  = lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.value;
    p[5]  = lcd_dsi_register_ptr->LCD_DSI_TXRX_CON_REGISTER.value;
    p[6]  = lcd_dsi_register_ptr->LCD_DSI_MODE_CON_REGISTER.value;
    p[7]  = lcd_dsi_register_ptr->LCD_DSI_COM_CON_REGISTER.value;
    p[8]  = lcd_dsi_register_ptr->LCD_DSI_PSCON_REGISTER.value;
    /* --- DPHY --- */
    p[9]  = lcd_dsi_register_ptr->LCD_DSI_STATE_DBG0_REGISTER.value;
    p[10] = lcd_dsi_register_ptr->LCD_DSI_STATE_DBG1_REGISTER.value;
    p[11] = lcd_dsi_register_ptr->LCD_DSI_PHY_LCCON_REGISTER.value;
    p[12] = lcd_dsi_register_ptr->LCD_DSI_PHY_LD0CON_REGISTER.value;
    p[13] = lcd_dsi_register_ptr->LCD_DSI_PHY_TIMCON0_REGISTER.value;
    p[14] = lcd_dsi_register_ptr->LCD_DSI_PHY_TIMCON1_REGISTER.value;
    p[15] = lcd_dsi_register_ptr->LCD_DSI_PHY_TIMCON2_REGISTER.value;
    p[16] = lcd_dsi_register_ptr->LCD_DSI_PHY_TIMCON3_REGISTER.value;
    /* --- 时钟门控 / 数据通路 --- */
    p[17] = *((volatile uint32_t *)0xA20A0000u);      /* CM_PDN_COND0  */
    p[34] = *((volatile uint32_t *)0xA0480010u);      /* 数据通路位    */
    /* --- MIPITX (PLL / PHY) --- */
    p[18] = *((volatile uint32_t *)0xA2090000u);      /* CON0          */
    p[19] = *((volatile uint32_t *)0xA2090004u);      /* CON1          */
    p[20] = *((volatile uint32_t *)0xA2090008u);      /* CON2          */
    p[21] = *((volatile uint32_t *)0xA209000Cu);      /* CON3          */
    p[22] = *((volatile uint32_t *)0xA2090010u);      /* CON4          */
    p[23] = *((volatile uint32_t *)0xA2090014u);      /* CON5          */
    p[24] = *((volatile uint32_t *)0xA2090040u);      /* CON6          */
    p[25] = *((volatile uint32_t *)0xA2090044u);      /* CON7          */
    p[26] = *((volatile uint32_t *)0xA2090050u);      /* CON8          */
    p[27] = *((volatile uint32_t *)0xA2090054u);      /* CON9          */
    p[28] = *((volatile uint32_t *)0xA2090084u);      /* LCDDS (PCW)   */
    p[29] = *((volatile uint32_t *)0xA2090088u);      /* LCDDS1        */
    p[30] = *((volatile uint32_t *)0xA209008Cu);      /* LCDDS2        */
    /* --- LCD 控制器 --- */
    p[31] = *((volatile uint32_t *)0xA0450000u);      /* LCD_START     */
    p[32] = *((volatile uint32_t *)0xA0450004u);      /* LCD_STATUS    */
    p[33] = *((volatile uint32_t *)0xA0450030u);      /* LCD_TECON     */
    /* --- 软件判据打包（每位一个结论，便于逐位读）--- */
    p[35] = (uint32_t)s_te_ok
          | ((uint32_t)s_fd_seen      << 1)
          | ((uint32_t)s_run_seen     << 2)
          | ((uint32_t)s_init_rc_fail << 3)
          | ((uint32_t)s_roi_zero     << 4)
          | ((uint32_t)s_ulps_ok      << 5);
    p[36] = 0;
    p[37] = 0;
    p[38] = 0;
    p[39] = W2_DIAG_END;
}

/* ------------------------------------------------------------------ */
/* 官方 power_on/off 模型（对照 mt25x3_hdk_lcd.c 的 bsp_lcd_power_on/off）*/
/*                                                                    */
/*   power_on  = hal_display_lcd_turn_on_mtcmos()                      */
/*             + hal_display_dsi_restore_callback()                    */
/*               （后者内部 = hal_display_dsi_init(false)              */
/*                + display_dsi_restore_dsi_setting()，重新拉起 DSI PLL  */
/*                并恢复 DPHY 时序快照）                                */
/*   power_off = hal_display_dsi_deinit()                              */
/*             + hal_display_lcd_turn_off_mtcmos()                     */
/*                                                                    */
/* 官方 bsp_lcd_init() 收尾就 power_off，之后每次送显都是              */
/*   power_on → 送一帧 → power_off                                     */
/* 靠 NT35350 面板自刷新保持画面。这解释了为什么官方稳态显示组时钟     */
/* 全关、DSI/LCD 寄存器全 0（ATCI 实测 0xA20A0000=0x3FF）。            */
/*                                                                    */
/* 用 s_lcd_powered 保证幂等：init / set_backlight / clear / flush 里  */
/* 都各自包一层，重复上电/断电是安全的。                               */
/*                                                                    */
/* 注意：display_dsi_deinit() 里有两处进 ULPS 后的无超时死等           */
/*   while (DPHY_CTL_STATE != 0x80); while (DPHY_ESC_STATE != 0x20);  */
/* 若 DSI 从未真正起波会永久卡住。定义 W2_LCD_POWER_OFF_SKIP_ULPS      */
/* 可只关 MTCMOS、不进 ULPS（寄存器随断电复位，效果等价）。            */
/* ------------------------------------------------------------------ */
#ifdef W2_LCD_POWER_CYCLE
static bool s_lcd_powered;

static void w2_lcd_power_on(void)
{
    if (s_lcd_powered) {
        return;
    }
    hal_display_lcd_turn_on_mtcmos();
    hal_display_dsi_restore_callback();
    s_lcd_powered = true;
}

static void w2_lcd_power_off(void)
{
    if (!s_lcd_powered) {
        return;
    }
#ifndef W2_LCD_POWER_OFF_SKIP_ULPS
    hal_display_dsi_deinit();
#endif
    hal_display_lcd_turn_off_mtcmos();
    s_lcd_powered = false;
}
#endif /* W2_LCD_POWER_CYCLE */

/* 等 FRAME_DONE 的轮询上限（无中断、无调度器，只能忙等；约 100ms 量级） */
#define W2_FRAME_DONE_POLL_MAX  2000000u

uint32_t w2_lcd_dcs_fail_count(void)
{
    return s_dcs_fail;
}

/* 2026-11-08：命令队列等待的"自适应上限"。
 * 默认 W2_CMDQ_POLL_MAX(20000)。每帧 CASET/RASET 各调一次，每次两个等待
 * = 4 × 20000 次外设读，实测正是 DSI 段 353ms 的来源。
 * 若连续 3 次等到上限（标志根本不工作），把上限降到 500 并持续沿用：
 * 命令照发、RACK 应答照做，只是不再为等不到的标志空转。
 * 不降到 0 是刻意的——保留一点点间隔，避免两条 DCS 在 CMDQ 里叠在一起。 */
static uint32_t s_q_guard = W2_CMDQ_POLL_MAX;
volatile uint32_t g_dsi_q_guard = W2_CMDQ_POLL_MAX;

static bool nt35350_send_queue(uint32_t *d, uint8_t n)
{
    uint32_t guard;
    uint8_t  i;
    bool     ok;
    bool     timed_out;
    static uint8_t s_q_fail_run;

    /* ① 等引擎空闲。
     * 注意：原来写的是 while (guard-- && ...)，跑满时 guard 会无符号下溢成
     * 0xFFFFFFFF，后面 ok = (guard != 0) 恒为真 —— s_dcs_fail 永远不涨，
     * 诊断字段形同虚设。现在改成显式计数 + 独立 timed_out 标志。 */
    guard     = s_q_guard;
    timed_out = true;
    while (guard > 0u) {
        if (lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.DSI_BUSY == 0) {
            timed_out = false;
            break;
        }
        guard--;
    }

    hal_display_dsi_set_command_queue(d, n, false);       /* 不阻塞 */

    /* ② 等完成位 */
    guard = s_q_guard;
    ok = false;
    while (guard > 0u) {
        if (lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.CMD_DONE_INT_FLAG != 0) {
            ok = true;
            break;
        }
        guard--;
    }
    if (!ok) {
        s_dcs_fail++;
    }

    /* ③ 应答：写 RACK，再等 BUSY 清零。不做这一步，BUSY 会一直挂着，
     *    下一条命令就发不出去。 */
    for (i = 0; i < 64u; i++) {
        lcd_dsi_register_ptr->LCD_DSI_RX_RACK_REGISTER.field.RACK = 1;
        if (lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.DSI_BUSY == 0) {
            break;
        }
    }

    /* 自适应：两个等待都跑满过才算一次"这路不通"，连续 3 次后降上限。
     * 只要有一次正常等到就清零，避免偶发卡顿被误判。 */
    if (timed_out && !ok) {
        if (s_q_fail_run < 0xFFu) { s_q_fail_run++; }
        if (s_q_fail_run >= 3u && s_q_guard > 500u) {
            s_q_guard = 500u;
            g_dsi_q_guard = 500u;
        }
    } else {
        s_q_fail_run = 0u;
    }

    return ok;
}

static bool nt35350_send(uint32_t cmd_word)
{
    uint32_t d[1];

    d[0] = cmd_word;
    return nt35350_send_queue(d, 1);
}

/* ------------------------------------------------------------------ */
/* 送显的最后一击：0x2C3909（Memory Write，触发搬运）                  */
/*                                                                    */
/* 官方所有 DSI LCM（NT35510 / RM67160 / RM69032 / RM69080）都这么写： */
/*                                                                    */
/*     hal_display_lcd_start_dma(0);                                   */
/* #ifdef MTK_TE_ENABLE                                                */
/*     if (para.te_enable)  hal_display_dsi_start_bta_transfer(0x2C3909); */
/*     else                 set_command_queue(&0x2C3909, 1, 0);        */
/* #endif                                                              */
/*                                                                    */
/* 也就是 **te_enable 为真时必须走 BTA**：先发一个 config=0x20 的短包     */
/* 请求总线转向，等面板回 TE_RDY，应答之后再真正发 0x2C。               */
/*                                                                    */
/* 我们这块屏 NVMD 里记录的就是 te_enable=1（原厂固件也用了 TE），        */
/* 但移植时一直走的是下面的普通分支 —— 面板在等 TE 才收数据，主机却       */
/* 不等就发，于是：命令都"完成"、面板一声不响、FRAME_DONE 永不置位。      */
/*                                                                    */
/* 这里照官方流程实现，只做一处改动：等 TE_RDY 加了上限。               */
/* ------------------------------------------------------------------ */
static bool nt35350_send_mem_write(void)
{
    uint32_t d[1];
    uint32_t guard = W2_TE_WAIT_MAX;
    bool     te_ok = false;
    /* TE 等待的"永久降级"状态：见文件里 ③ 处的说明。
     * W2_TE_WAIT_MAX = 400000 次外设读，面板不出 TE 时每帧白烧几百毫秒，
     * 与 lcd_wait_idle 的 20 万次合起来正是实测的 993ms/帧。 */
    static uint8_t s_te_fail_run;
    static bool    s_te_wait_useless;

    /* ---- 首次送显前，补发原厂 BlockWrite 的三条前置命令 ----
     *
     * 原厂 LCD_BlockWrite_NT35350 (0x080C484C) 在 CASET/RASET 之前，
     * 会根据一个 RAM 标志 (0x103DAFBB) 条件补发三条 DCS：
     *
     *     0x080C492C : 0x10FF1500     DCS 0xFF <- 0x10
     *     0x080C4930 : 0x10BB1500     DCS 0xBB <- 0x10
     *     0x080C4934 : 0x093A1500     DCS 0x3A <- 0x09   ← 关键
     *
     * 初始化序列里第 4 条是 0x063A1500（0x3A <- 0x06），也就是面板
     * 上电后被设成 18bpp；而主机侧 lcm_config_para_t 的
     * main_lcd_output = 0x20 是 24bpp RGB888。原厂在真正推像素前
     * 把 0x3A 改成 0x09，两边格式才对得上。
     *
     * 我们从来没发过这三条，于是主机按 24bpp 发、面板按 18bpp 收，
     * 数据进不了 GRAM，FRAME_DONE 自然永不置位。
     * 这里无条件补一次（那个标志是运行时变量，冷启动时无从读取）。 */
    {
        static uint8_t first = 1;
        if (first) {
            first = 0;
            nt35350_send(0x10FF1500);
            nt35350_send(0x10BB1500);
            /* 原厂这里发 0x09（24bpp），与它自己的 24bpp 输出配套。
             * 送显格式必须与 W2_LCD_OUTPUT_FMT 一致，否则面板按另一种位深
             * 收、主机按这种位深发，颜色会整体错位。命令字由顶部的
             * 【显示管线方案总开关】统一给出：
             *   新方案 0x093A1500（DCS 0x3A <- 0x09 / 24bpp，原厂值）
             *   回退   0x053A1500（DCS 0x3A <- 0x05 / 16bpp）
             * 注意：初始化序列里的 0x063A1500（0x3A <- 0x06）保持原样，
             * 那是原厂 8 条上电序列的第 4 条，不能改。 */
            nt35350_send(W2_LCD_DCS_3A_VALUE);
        }
    }

    /* ① 排一个 config=0x20 的单字：这就是官方那行 CMDQ[0] = 0x20 */
    lcd_dsi_register_ptr->LCD_DSI_CMDQ_REGISTER[0].value = 0x20;
    lcd_dsi_register_ptr->LCD_DSI_CMDQ_CON_REGISTER.field.CMDQ_SIZE = 1;

    /* ② 清中断、拉 RACK、启动一次传输（这一拍就是 BTA 请求） */
    lcd_dsi_register_ptr->LCD_DSI_RX_RACK_REGISTER.field.RACK = 1;
    lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.value = 0;
    lcd_dsi_register_ptr->LCD_DSI_START_REGISTER.field.START = 0;
    lcd_dsi_register_ptr->LCD_DSI_START_REGISTER.field.START = 1;

    /* ③ 等面板回 TE（官方在这里死等，我们加上限）
     *
     * 【2026-11-08】真机实测这块面板不出 TE，于是 400000 次循环每帧都跑满，
     * 是 993ms/帧 的另一半。现在：连续 3 次没等到就判定"TE 不可用"，
     * 后续帧整个跳过这段等待（④ 的 RACK 应答和 ⑤ 发 0x2C 照常执行，
     * 所以送显本身不受影响，只是不再靠 TE 做同步）。
     * 帧完整性由 flush 结尾的 lcd_wait_frame_done() 保证。 */
    if (!s_te_wait_useless) {
        while (guard--) {
            if (lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.TE_RDY_INT_FLAG) {
                te_ok = true;
                break;
            }
        }
        if (te_ok) {
            s_te_fail_run = 0u;
        } else {
            if (s_te_fail_run < 0xFFu) {
                s_te_fail_run++;
            }
            if (s_te_fail_run >= 3u) {
                s_te_wait_useless = true;
            }
        }
    }

    /* ④ 无论等没等到，都要应答一次释放 DSI 通道，否则后面的包全被丢弃 */
    lcd_dsi_register_ptr->LCD_DSI_RX_RACK_REGISTER.field.RACK = 1;

    hal_display_dsi_set_transfer_mode(HAL_DISPLAY_DSI_TRANSFER_MODE_HS);

    /* ⑤ 真正把 0x2C3909 发出去 */
    d[0] = 0x2C3909;
    hal_display_dsi_set_command_queue(d, 1, false);

    if (te_ok) {
        s_te_ok = 1;
    }
    return te_ok;
}

/* ------------------------------------------------------------------ */
/* DPHY 时序：与 SDK 的 NT35510 模板完全一致（反汇编 0x080C4734 印证）*/
/* ------------------------------------------------------------------ */
static void nt35350_dphy_timing(void)
{
    hal_display_dsi_dphy_timing_struct_t t;

    t.da_hs_trail  = 0x04;
    t.da_hs_zero   = 0x07;
    t.da_hs_prep   = 0x02;
    t.lpx          = 0x03;
    t.da_hs_exit   = 0x04;
    t.ta_get       = 0x0F;
    t.ta_sure      = 0x02;
    t.ta_go        = 0x0C;
    t.clk_hs_trail = 0x03;
    t.clk_hs_zero  = 0x0C;
    t.clk_hs_post  = 0x09;
    t.clk_hs_prep  = 0x01;

    hal_display_dsi_set_dphy_timing(&t);
}

/* ------------------------------------------------------------------ */
/* 初始化序列（原厂 LCD_Init_NT35350 @ 0x080C476C，8 条 + 4 处延时）  */
/* ------------------------------------------------------------------ */
static void nt35350_init_sequence(void)
{
    w2_dbg_mark(W2_ST_LCD_RESET);
    hal_display_lcd_toggle_reset(10, 120);

    w2_dbg_mark(W2_ST_LCD_SEQ + 1);
    /* 0x00010500：data0=0x01、dataID=0x05（短写 0 参数）、config=0x00
     *           → **DCS 0x01 Soft Reset**，屏上电后第一件事。
     *
     * 这里原来写的是 0x01000500（多了一个 0），解出来是 dataID=0x00、
     * data0=0x01 —— dataID 0x00 在 MIPI 里是"VSYNC start"短包，不是
     * 任何 DCS 命令，等于整条初始化序列缺了软复位。
     * 常量表已从原厂 4MB dump 的 0x080C482C 处逐字读出核对：
     *   00010500 02B31500 10BB1500 063A1500 00110500 002C3902 00290500 10FF1500 */
    nt35350_send(0x00010500);            /* DCS 0x01 Soft Reset      */
    hal_gpt_delay_ms(20);
    w2_dbg_mark(W2_ST_LCD_SEQ + 2);
    nt35350_send(0x02B31500);            /* DCS 0xB3 <- 0x02         */
    w2_dbg_mark(W2_ST_LCD_SEQ + 3);
    nt35350_send(0x10BB1500);            /* DCS 0xBB <- 0x10         */
    hal_gpt_delay_ms(20);
    /* 这里曾按 SDK 的 NT35510 模板补发过 `0x00351500`（DCS 0x35
     * Set Tear On），但完整反汇编原厂 LCD_Init_NT35350 (0x080C476C)
     * 确认：**原厂 8 条序列里没有 0x35**。TE 相关配置在那三条
     * 送显前置命令里（0xBB / 0xFF / 0x3A），见 nt35350_send_mem_write。
     * 严格对齐原厂，撤销这一条。 */
    w2_dbg_mark(72);
    w2_dbg_mark(W2_ST_LCD_SEQ + 4);
    nt35350_send(0x063A1500);            /* DCS 0x3A <- 0x06 (18bpp) */
    w2_dbg_mark(W2_ST_LCD_SEQ + 5);
    nt35350_send(0x00110500);            /* DCS 0x11 Sleep Out       */
    hal_gpt_delay_ms(20);
    w2_dbg_mark(W2_ST_LCD_SEQ + 6);
    /* 原厂第 6 条 `0x002C3902`：data0=0x2C、dataID=0x39（DCS 长写）、
     * config=0x02，而队列里只有这一个字、没有 payload。
     *
     * 之前我判定"包不合法"就把它整条删了 —— 这是错的：反汇编 0x080C47EC
     * 处原厂确实是 size=1、force_update=1 地发这一个字，屏能正常工作。
     * 必须原样照发，少一条命令和原厂的初始化状态就不一样了。 */
    nt35350_send(0x002C3902);
    hal_gpt_delay_ms(150);
    w2_dbg_mark(W2_ST_LCD_SEQ + 7);
    nt35350_send(0x00290500);            /* DCS 0x29 Display On      */
    w2_dbg_mark(71);                     /* 0x29 返回了（RACK 修好没）*/
    hal_gpt_delay_ms(20);
    w2_dbg_mark(W2_ST_LCD_SEQ + 8);
    nt35350_send(0x10FF1500);            /* DCS 0xFF <- 0x10         */
}

/* ------------------------------------------------------------------ */
/* 等 LCD 引擎把当前这一块搬完                                        */
/*                                                                    */
/* 本工程没有启用 TE，也没有跑 RTOS，拿不到传输完成中断，只能轮询 RUN  */
/* 位。带超时兜底：万一状态位不按预期翻转，宁可丢一帧也不能把主循环    */
/* 卡死在这里（卡死 = 界面彻底不动，比花屏更难排查）。                */
/* ------------------------------------------------------------------ */
static void lcd_wait_idle(void)
{
    /* 上限从 200 万降到 20 万：实测每块都等到超时（引擎的 RUN 位经常不清），
     * 200 万次空转 ≈ 每帧几十毫秒 × 32 块，整屏要好几秒才刷完，
     * 肉眼就是"一行一行慢慢刷"。留 20 万次足够覆盖正常传输，异常时快速放弃。
     *
     * 【2026-11-08 真机实测：这 20 万次本身就是 993ms/帧 的大头之一】
     * 既然 RUN 位从来不清，那这个等待从头到尾一次都没成功过 ——
     * 每帧白烧几十万次外设读，换来的"保护"等于零。
     * 现在改成"连续 N 次都没等到就永久跳过"：开机头几次仍然按原样等
     * （万一初始化早期 RUN 能清），一旦确认等不到，后续帧直接返回。
     * 真实的一帧完整性由 lcd_wait_frame_done() 单独保证，不靠这里。 */
    static uint8_t s_idle_fail_run;
    static bool    s_idle_useless;

    uint32_t guard = 200000u;

    if (lcd_register_ptr == NULL) {
        return;                          /* 还没 init，谈不上等 */
    }
    if (s_idle_useless) {
        return;                          /* 已经确认等不到，别再烧了 */
    }

    while (LCD_IS_RUNNING && guard--) {
        /* 自旋等待 */
    }

    if (guard == 0u) {                   /* 跑满上限 = 没等到 */
        if (s_idle_fail_run < 0xFFu) {
            s_idle_fail_run++;
        }
        if (s_idle_fail_run >= 3u) {
            s_idle_useless = true;
        }
    } else {
        s_idle_fail_run = 0u;            /* 等到过，重新计数 */
    }
}

/* ------------------------------------------------------------------ */
/* 等这一帧真的送完（FRAME_DONE）                                     */
/*                                                                    */
/* 为什么必须有这一步：LVGL 用的是**单缓冲**（disp_drv.full_refresh=1， */
/* 只有一块 g_buf）。函数返回后 LVGL 立刻把这块缓冲当成"已经显示出去"，  */
/* 下一秒就可能开始往里写新内容。如果 DSI 还在搬运，屏上就会出现上半屏  */
/* 新、下半屏旧的撕裂。                                                    */
/*                                                                    */
/* 为什么以前没有：真正的等待被 #ifdef W2_LCD_POWER_CYCLE 包着，而那个  */
/* 宏默认不定义（它内部 display_dsi_deinit() 有无超时死等，不能开）。      */
/* 结果是发完 0x2C 就 return，完全没有同步。                              */
/*                                                                    */
/* 为什么不能死等：面板在某些边界状态下（没出 TE、CMD 模式没收尾）永远   */
/* 不置 FRAME_DONE，死等会让整个主循环停摆 —— 那比撕裂严重得多。          */
/* 所以这里用 1MHz 自由计数器做**时间**上限（而不是循环次数），超时直接  */
/* 返回：宁可下帧覆盖时慢一点，也不能卡死。                              */
/*                                                                    */
/* 【三重防御：这里有一条真实的"静默挂死"路径，必须代码级堵住】         */
/*   SDK hal_gpt.c 的 hal_gpt_get_free_run_count() 只判 running_status  */
/*   就顺手启表，**不检查启动是否成功**。也就是说它可能返回 OK，而计数   */
/*   器根本不前进。此时 `now - t0` 恒为 0，下面那个基于时间的上限永远   */
/*   到不了 → for(;;) 变成裸死循环 → 主循环停摆 → 看门狗复位 →          */
/*   表现成"周期性重启"，而屏幕上看不出任何异常，极难定位。              */
/*   所以加三道闸（外加一条自愈通道）：                                  */
/*     ① 计数不前进：记录"计数上一次变化发生在第几轮"，若连续            */
/*        STUCK_ITER 轮（4096）计数一次都没动，判定时基死了，立刻返回    */
/*        并降级（原因 1）。                                             */
/*     ② 降级后默认跳过等待、不烧 CPU，但**不是永久**：每 RETRY_FRAMES   */
/*        帧（300）放行一次完整等待做探针，等到 FRAME_DONE 就自动恢复     */
/*        OK（自愈）。这样"开机头几帧面板 TE 还没稳"导致的误判不会让整个   */
/*        会话都丢掉防撕裂。                                              */
/*     ③ 连续超时：计数器在走但 FRAME_DONE 一直不置位，累计 TIMEOUT_MAX   */
/*        （30）帧后降级（原因 2）。30 帧的宽限 ≈ 0.9~2.4s，足以跨过开机  */
/*        阶段面板尚未稳定的窗口；同时它仍然解决"每帧白等 50ms 把刷新率    */
/*        锁在 ~12fps"这个性能问题。                                      */
/*   降级原因由 w2_lcd_frame_sync_status() 读出（报告 word51），累计降级    */
/*   次数由 w2_lcd_fsync_degrade_count() 读出（报告 word52，用来判断"是不是 */
/*   在 OK/降级 之间反复抖")。                                            */
/*                                                                    */
/* ---- 关于 STUCK_ITER 的实数（不要再凭直觉写"几十纳秒"）----           */
/*   实测/数指令：一轮循环 ≈ **125 个周期**——稳态 22 条内联指令，加上一次 */
/*   真函数调用 hal_gpt_get_free_run_count()（走 veneer，函数体 40+ 条，  */
/*   内部还有一次 GPT_COUNT 外设读），后者约占 80 周期。折算成时间：       */
/*       208MHz（DVFS 升频后） : 0.60 µs / 轮                            */
/*       104MHz（system_mt2523.c 默认档）: 1.20 µs / 轮                  */
/*        26MHz（未升频）       : 4.81 µs / 轮                           */
/*   所以 4096 轮 = **2.46 ms（208MHz）～4.92 ms（104MHz）～19.7 ms（26MHz）**，*/
/*   跨越 2460~19700 个 1µs 刻度。判定"计数器还活着"只需要 N≥2~3 就够，    */
/*   4096 的安全余量在 1600 倍以上；代价只是"时基真的死了"时一次性烧掉      */
/*   几毫秒，可以接受。                                                  */
/*   （注：按这个实数，最初设想的 N=8 其实也是安全的——8×0.6µs=4.8µs 已跨    */
/*   4~5 个刻度。保留 4096 的理由不是"8 不安全"，而是 4096 对"主频更低/     */
/*   校准路径更慢"这些没量过的情形仍有巨大余量，且失败代价只有几毫秒。）    */
/* ------------------------------------------------------------------ */
#define W2_FRAME_DONE_WAIT_MS       50u    /* 单帧等待上限 */
/* 计数连续多少轮不变化就判"时基死了"（≈2.5~4.9ms，见上面的实数表） */
#define W2_FRAME_DONE_STUCK_ITER    4096u
/* 连续多少帧超时才降级：30 帧 × ≤50ms ≈ 0.9~2.4s 的起始宽限 */
#define W2_FRAME_DONE_TIMEOUT_MAX   30u
/* 降级后每多少帧放行一次探针（按 30fps 约 10s；按 12fps 约 25s） */
#define W2_FRAME_DONE_RETRY_FRAMES  300u

/* 同步状态：0=OK，非 0=当前处于降级（取值见 w2_lcd.h 的 W2_LCD_FSYNC_*） */
static uint8_t  s_fsync_status;
/* 连续超时的帧数（成功等到一次就清零） */
static uint8_t  s_fsync_timeout_run;
/* 累计降级次数（含自愈后再次降级；报告 word52，用来发现"反复抖"） */
static uint16_t s_fsync_degrade_cnt;
/* 降级状态下已经跳过了多少帧（重试计时用，**独立计数器**，
 * 不复用 s_fsync_timeout_run —— 那个算的是"连续超时帧数"，语义不同） */
static uint16_t s_fsync_retry_cnt;

uint8_t w2_lcd_frame_sync_status(void)
{
    return s_fsync_status;
}

uint16_t w2_lcd_fsync_degrade_count(void)
{
    return s_fsync_degrade_cnt;
}

/* 进入降级态。同一原因重复进入不重复计数（探针失败会反复走这里）。 */
static void fsync_degrade(uint8_t reason)
{
    if (s_fsync_status == reason) {
        /* 已经是这个降级态：不重复计数，但重试计时照样从零开始 */
        s_fsync_retry_cnt = 0u;
        return;
    }
    s_fsync_status = reason;
    if (s_fsync_degrade_cnt < 0xFFFFu) {
        s_fsync_degrade_cnt++;
    }
    s_fsync_retry_cnt = 0u;
}

/* 返回类型是 void，不是 bool：这个函数只做"等一下"这件事，调用方
 * （w2_lcd_flush）也从不看结果。之前写成 bool 是个陷阱 —— 成功分支并不
 * 保证 r0=1（成功路径没给 r0 赋值），将来若有人写
 * `if (!lcd_wait_frame_done(...))` 就会得到"成功却返回 false"。
 * 要判结果请用 w2_lcd_frame_sync_status()。 */
static void lcd_wait_frame_done(uint32_t timeout_ms)
{
    uint32_t t0;
    uint32_t now;
    uint32_t last;            /* 上一次看到"计数发生变化"时的读数 */
    uint32_t iter;            /* 本轮循环的迭代序号 */
    uint32_t last_change;     /* 计数最近一次变化发生在第几轮 */

    if (lcd_dsi_register_ptr == NULL) {
        return;                          /* 还没 init，谈不上等 */
    }
    if (timeout_ms == 0u) {
        timeout_ms = W2_FRAME_DONE_WAIT_MS;
    }

    /* ② 降级态：默认直接返回（一个周期都不烧），
     *    每 RETRY_FRAMES 帧放行一次**完整**等待做探针，成功即自愈。 */
    if (s_fsync_status != W2_LCD_FSYNC_OK) {
        if (s_fsync_retry_cnt < 0xFFFFu) {
            s_fsync_retry_cnt++;
        }
        if (s_fsync_retry_cnt < W2_FRAME_DONE_RETRY_FRAMES) {
            return;
        }
        s_fsync_retry_cnt = 0u;          /* 本次探针开始，失败会由 fsync_degrade 重置 */
        /* 落到下面走完整流程：① 的判死闸对它同样生效，不会变成新的挂死点 */
    }

    t0 = 0u;
    if (hal_gpt_get_free_run_count(HAL_GPT_CLOCK_SOURCE_1M, &t0) != HAL_GPT_STATUS_OK) {
        fsync_degrade(W2_LCD_FSYNC_NO_TIMEBASE);     /* 连初始读数都拿不到 */
        return;
    }

    last        = t0;
    iter        = 0u;
    last_change = 0u;
    for (;;) {
        if (lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.FRAME_DONE_INT_FLAG != 0) {
            s_fd_seen = 1;               /* 自检报告用：真的等到了 */
            s_fsync_timeout_run = 0u;    /* 这一次是好的，连续超时计数归零 */
            /* 自愈：降级态下探针成功 → 恢复 OK，后面帧重新走完整同步 */
            s_fsync_status    = W2_LCD_FSYNC_OK;
            s_fsync_retry_cnt = 0u;
            return;
        }
        if (hal_gpt_get_free_run_count(HAL_GPT_CLOCK_SOURCE_1M, &now) != HAL_GPT_STATUS_OK) {
            fsync_degrade(W2_LCD_FSYNC_NO_TIMEBASE); /* 时基掉了，不再等 */
            return;
        }

        iter++;

        /* ① 计数不前进检测（迭代预算版：4096 轮 ≈ 2.5~4.9ms，见上面的实数表） */
        if (now != last) {
            last        = now;
            last_change = iter;
        } else if ((uint32_t)(iter - last_change) >= W2_FRAME_DONE_STUCK_ITER) {
            /* 跑了这么多轮，1MHz 计数器一次都没动 → 时基死了。
             * 这里必须返回：下面的时间上限在计数器不动时永远到不了。 */
            fsync_degrade(W2_LCD_FSYNC_NO_TIMEBASE);
            return;
        }

        if ((uint32_t)(now - t0) >= (timeout_ms * 1000u)) {
            /* ③ 连续超时判定：连续 TIMEOUT_MAX 帧等不到 FRAME_DONE，
             *    说明这块面板/这条链路根本不出这个标志位，再等也没意义 */
            if (s_fsync_timeout_run < 0xFFu) {
                s_fsync_timeout_run++;
            }
            if (s_fsync_timeout_run >= W2_FRAME_DONE_TIMEOUT_MAX) {
                fsync_degrade(W2_LCD_FSYNC_TIMEOUT);
            }
            return;                      /* 超时，交给下一帧覆盖 */
        }
    }
}

/* ------------------------------------------------------------------ */
/* 公开接口                                                           */
/* ------------------------------------------------------------------ */
bool w2_lcd_init(void)
{
    w2_dbg_mark(W2_ST_LCD_ENTER);

    /* ---- 第一步：给面板上模拟电源 ----
     *
     * 这一条是从原厂 LCD_CheckID_NT35350 (0x080C4944) 反汇编里挖出来的，
     * 原厂在读面板 ID **之前**先做了这四句：
     *
     *   80c496a  bl 0x8035bf0   hal_pinmux_set_function(44, 0)
     *   80c4972  bl 0x8035b84   hal_gpio_set_direction(44, OUTPUT)
     *   80c497a  bl 0x8035c70   hal_gpio_set_output(44, LOW)
     *   80c4982  bl 0x8035c70   hal_gpio_set_output(44, HIGH)   ← 拉高
     *   80c498c  bl 0x80450be   dsi_read_command(0x04, buf, 3)  ← 然后才读 ID
     *
     * 官方 mt25x3_hdk_backlight.c 里的 bsp_backlight_init_external_isink()
     * 是同样的四句，注释直接写着 "ISINK EN"。
     *
     * 结论：GPIO_44 是外部升压/背光芯片的使能脚，面板的 VSP/VSN 由它产生。
     * 我们移植时从来没有调用过 bsp_backlight_init()，这个脚一直停在复位
     * 默认状态 —— 面板没有任何模拟电源，于是：
     *   · 不响应 DCS（读 ID 全失败）
     *   · 不输出 TE（BTA 永远等不到）
     *   · 不显示任何内容
     *   · FRAME_DONE 永不置位
     * 而主机侧看到的是"命令都发出去了"。这解释了全部互相矛盾的观测。
     *
     * 必须先于 MTCMOS/DSI 做，且拉高后要留时间让电源建立。 */
    w2_dbg_mark(W2_ST_LCD_PWREN);

    /* TE 输入引脚：ATCI 实测官方 GPIO 配置表里 `43 = mode1`，而
     * hal_pinmux_define.h 明确 HAL_GPIO_43_LPTE = 1（LPTE = LCD/DSI TE）。
     * 必须把 GPIO_43 复用成 TE 输入，否则面板的 TE 脉冲进不到 DSI 控制器，
     * TE_RDY 永不置位 → display_dsi_start_bta_transfer 里那个
     * `while (TE_RDY_INT_FLAG == 0);` 只能超时 → 帧数据不发 →
     * FRAME_DONE 不来 → 黑屏。这正是此前 s_te_ok=0 / s_fd_seen=0 的来源。 */
    hal_pinmux_set_function(HAL_GPIO_43, HAL_GPIO_43_LPTE);

    hal_pinmux_set_function(HAL_GPIO_44, 0);
    hal_gpio_set_direction(HAL_GPIO_44, HAL_GPIO_DIRECTION_OUTPUT);
    /* 官方反汇编（0x080C4976..0x080C4982）是 LOW 后【立即】HIGH，两条相邻
     * 指令、微秒级；这里先前插了 5ms 低电平，等于让面板电源彻底断一次，
     * 面板会重新走完整上电流程，后面 20ms 根本不够。对齐官方：不插延时。 */
    hal_gpio_set_output(HAL_GPIO_44, HAL_GPIO_DATA_LOW);
    hal_gpio_set_output(HAL_GPIO_44, HAL_GPIO_DATA_HIGH);

    /* 【补齐官方 GPIO 基线】ATCI 实测官方运行时 45/46/47/48 都是
     * "mode0 / 输出 / 数据低"。我们此前从未配置这四个脚，它们停在复位
     * 默认的**输入悬空**态 —— 若其中任一是面板/背光的使能脚，悬空就等于
     * 没有使能，面板根本不工作（读 ID 零应答、TE 不来都由此而来）。
     * 这里严格对齐官方：全部配成 GPIO 输出低。 */
    {
        uint32_t pin;
        for (pin = 45u; pin <= 48u; pin++) {
            hal_pinmux_set_function(pin, 0);
            hal_gpio_set_direction(pin, HAL_GPIO_DIRECTION_OUTPUT);
            hal_gpio_set_output(pin, HAL_GPIO_DATA_LOW);
        }
    }
#ifndef W2_LCD_PWR_SETTLE_MS
#define W2_LCD_PWR_SETTLE_MS 20
#endif
    hal_gpt_delay_ms(W2_LCD_PWR_SETTLE_MS);   /* 等 VSP/VSN 建立 */

    w2_dbg_mark(W2_ST_LCD_MTCMOS);
    hal_display_lcd_turn_on_mtcmos();
    /* 原厂 bsp_lcd_power_on() 在 MTCMOS 之后紧接着恢复 DSI，
     * 少了这一步 DSI 控制器可能停在低功耗态，屏初始化命令发不出去。 */
    w2_dbg_mark(W2_ST_LCD_DSI_REST);
    hal_display_dsi_restore_callback();

    /* ---- 打开 DSI 时钟门控（HAL_CLOCK_CG_DSI0）----
     *
     * 全 SDK 只有 hal_display_dsi_power_on() 会做这件事，而它**没有任何
     * 调用者**。hal_display_lcd_turn_on_mtcmos() → display_lcd_power_on()
     * 只打开 HAL_CLOCK_CG_LCD 和 HAL_CLOCK_CG_LCD_APB。
     *
     * 也就是说：寄存器窗口是通的（APB 时钟在），但 DSI 内核时钟可能一直
     * 关着 —— 现象正好是我们实测到的那一组：
     *   · 写寄存器不报错，START 位也能置上
     *   · CMD_DONE 读出来是"已置位"（INTSTA 是写 1 清零，SDK 里写 0 并不会
     *     清标志，所以我们读到的是陈旧值）
     *   · FRAME_DONE 永远不来（15/15 超时）→ 引擎根本没在跑
     *   · 面板对 DCS 读完全不应答
     * 三条都指向"DSI 没在发波"。
     *
     * 这一句失败也不影响后续流程，加上是零风险的。 */
    w2_dbg_mark(W2_ST_LCD_DSI_PWR);
    (void)hal_display_dsi_power_on();
#ifdef W2_LCD_POWER_CYCLE
    s_lcd_powered = true;   /* init 手动上电完成，登记状态供结尾统一断电 */
#endif

    w2_dbg_mark(W2_ST_LCD_INIT);

    /* 这里**不再调用** hal_display_lcd_init() 这个外壳函数，而是把它的四步
     * 直接铺在本函数里。
     *
     * 原因：板上实测（v2/v3/v7 四个版本、六次复位）卡点始终紧贴在"外壳函数
     * 里最后一个标记之后"，也就是它的 return 上 —— 无论我在外壳内部加几个
     * 标记，卡点都跟着移动。把调用摊平后，如果仍卡在同一逻辑位置，就说明
     * 问题不在那一层；如果顺利通过，就说明外壳函数的栈帧/返回被破坏了。
     *
     * 被去掉的两步（中断注册与使能）本来就没用：PRIMASK 全程是 1，
     * 见 Makefile 里的 W2_LCD_NO_IRQ / W2_NO_SLEEP_MANAGER 注释。
     *
     * 另一个细节：官方 mt25x3_hdk_lcd.c 调用 hal_display_lcd_init() 时
     * **不检查返回值**，而 display_lcd_init() 结尾有一句"回读命令地址寄存器，
     * 非 0 就当失败"的检查（寄存器正常时回读必然非 0），所以这里同样不检查。 */
    w2_dbg_mark(60);
    /* 【必须走 hal_ 外壳】之前为了排查"外壳函数返回处卡死"把它摊平成
     *   display_lcd_init() + display_lcd_init_para() + hal_display_color_init()，
     * 结果漏掉了外壳里最关键的一步：
     *     lcd_config.main_lcd_output_format = main_lcd_output_format;
     * 而 hal_display_lcd_config_roi() 会拿这个全局去**覆盖**调用方传进来的格式，
     * 所以 ROM 里的 FORMAT 位段一直被写成 0（RGB332）
     * → display_lcd_apply_setting() 的 switch 落 default 直接 return
     * → DSI_PS_WC（每包像素数）永远不写 → 长包发不完、DSI_BUSY 死锁 → 黑屏。
     * W2_LCD_NO_IRQ 已定义，外壳里的 NVIC 使能不会执行，不存在之前那个卡死风险。 */
    if (hal_display_lcd_init(W2_LCD_CMD_ADDR, W2_LCD_DATA_ADDR, W2_LCD_OUTPUT_FMT) !=
        HAL_DISPLAY_LCD_STATUS_OK) {
        s_init_rc_fail = 1;
    }
    w2_dbg_mark(63);

    w2_dbg_mark(W2_ST_LCD_DSI_INIT);

    /* ---- DSI 初始化前的三道探针 ----
     *
     * display_dsi_init() 里有两个可能死等的地方，必须分开定位：
     *
     *   1) hal_gpt_delay_us(60) × 3 —— 走 GPT4 + 13MHz/13，和毫秒延时用的
     *      GPT5 + 32K 不是同一个端口，毫秒好用不代表微秒好用；
     *   2) display_dsi_exit_ulps() —— 里面有一句没有任何超时的
     *      while (SLEEPOUT_DONE_INT_FLAG == 0); 只要 PHY 停在 ULPS 态、
     *      或 DSI 时钟没起来，就是永久死循环。
     *
     * 探针 50→51 测微秒延时；51→52 清 ULPS 标志；52→24 才是真正的 dsi_init。
     */
    w2_dbg_mark(W2_ST_DSI_PRECHECK);
    hal_gpt_delay_us(600);               /* 比 SDK 里的 60us 长 10 倍，更容易暴露 */
    w2_dbg_mark(W2_ST_DSI_US_OK);

    /* 【关键回归】这里原来无条件清 L0_ULPM_EN / LC_ULPM_EN，是为了绕开
     * display_dsi_deinit() 里那个无超时死等。但那两个位是 **ULPS 请求位**，
     * 清掉之后 SDK 的 display_dsi_init() 判定"PHY 没在 ULPS"，就跳过了
     * display_dsi_exit_ulps()，PHY 实际上从未真正进入/退出 ULPS 的正常时序，
     * 整条 PHY 初始化路径都偏离了原厂。
     *
     * 现在改为：**完全按原厂路径走**（不清这两个位，不手工补 exit_ulps），
     * 而死等风险通过"根本不调用 deinit/power_off"来规避（见 Makefile 关掉
     * W2_LCD_POWER_CYCLE）。死等只发生在 deinit 里，不调用就不会卡。
     *
     * 如需回退旧行为，定义 W2_LCD_CLEAR_ULPM 即可。 */
#ifdef W2_LCD_CLEAR_ULPM
    lcd_dsi_register_ptr->LCD_DSI_PHY_LD0CON_REGISTER.field.L0_ULPM_EN = 0;
    lcd_dsi_register_ptr->LCD_DSI_PHY_LCCON_REGISTER.field.LC_ULPM_EN = 0;
#endif
    w2_dbg_mark(W2_ST_DSI_ULPS_CLR);

    hal_display_dsi_init(false);
    w2_diag_record(0);                   /* 阶段0：DSI 初始化后 */

#ifdef W2_LCD_MANUAL_EXIT_ULPS
    /* 关键修复：display_dsi_init() 只在 L0_ULPM_EN && LC_ULPM_EN 都为 1 时才
     * 调用 display_dsi_exit_ulps()。我们在上面为了绕开它的无超时死等把这两个
     * 请求位清了，结果 exit_ulps 被跳过 → PHY 一直停在 ULPS，DPHY_CTL_STATE_C
     * 永远不是 0x80、不发波（实测已确认：PLL_EN=1、频率字已写，但 PHY 不在
     * 正常态）。这里照 display_dsi_exit_ulps() 的步骤做一遍，SLEEPOUT_DONE
     * 改成限次轮询，避免死等。 */
    lcd_dsi_register_ptr->LCD_DSI_TXRX_CON_REGISTER.field.HSTX_CKLP_EN = 0;
    lcd_dsi_register_ptr->LCD_DSI_MODE_CON_REGISTER.field.SLEEP_MODE = 1;
    lcd_dsi_register_ptr->LCD_DSI_TXRX_CON_REGISTER.field.LANE_NUM = 1;
    lcd_dsi_register_ptr->LCD_DSI_START_REGISTER.field.SLEEPOUT_START = 1;
    {
        uint32_t ulps_guard = 4000000u;
        while (ulps_guard-- &&
               lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.SLEEPOUT_DONE_INT_FLAG == 0) {
            /* 自旋 */
        }
        s_ulps_ok = lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.SLEEPOUT_DONE_INT_FLAG
                    ? 1u : 0u;
    }
    lcd_dsi_register_ptr->LCD_DSI_MODE_CON_REGISTER.field.SLEEP_MODE = 0;
#endif

#ifdef W2_LCD_EXT_TE_EN
    /* 使能「外部 TE」输入。TXRX_CON.EXT_TE_EN（bit9）是 DSI 接收外部 TE
     * 脉冲的开关，全 SDK 从没有任何地方设置过它；若复位默认为 0，则即使
     * GPIO_43 已复用成 LPTE，TE 脉冲也进不了控制器，TE_RDY 永不置位。 */
    lcd_dsi_register_ptr->LCD_DSI_TXRX_CON_REGISTER.field.EXT_TE_EN = 1;
#endif

#ifdef W2_LCD_DP_OFFICIAL
    /* 官方 bootloader（0x0800B080）与 app 均明确把 0xA0480010 bit0 清 0：
     *   ldr r2,[r3]; bic r2,r2,#1; str r2,[r3]
     * ATCI 实测官方运行时此位=0。而 display_dsi_init() 第一行会把它置 1。
     * 这是两侧唯一确证不同的配置位 —— 对齐官方，清 0。 */
    *((volatile uint32_t *)(0xA0480010)) &= 0xFFFFFFFEu;
#endif

    w2_dbg_mark(W2_ST_LCD_DPHY);
    nt35350_dphy_timing();

    /* ---- 读面板 ID：位置严格照原厂 bsp_lcd_init ----
     *
     * 原厂顺序是
     *   bsp_lcd_power_on()            → MTCMOS + dsi_restore
     *   hal_display_lcd_init()        → 控制器
     *   hal_display_dsi_init()        → DSI/PLL
     *   MainLCD->Init_lcd_interface() → DPHY timing
     *   MainLCD->CheckID()            ← 读 ID 在这里，在命令序列之前
     *   MainLCD->Init(bgcolor)        → 复位 + 命令序列
     *   hal_display_lcd_init_te()
     *
     * 我们之前把读 ID 放在整条命令序列之后，读数全失败。位置不同，结果
     * 可能完全不同：如果面板应答了，说明链路是通的，问题就锁定在命令
     * 序列本身；如果这里也不应答，说明面板根本没上电或没在听。 */
    s_id_penalty = 0;
    {
        uint8_t id[3];

        if (w2_lcd_read_id(id)) {
            if (id[0] == 0x23u || id[0] == 0x30u) {
                s_id_penalty = (id[1] == 0x80u) ? 30u : 20u;
            } else {
                s_id_penalty = 10u;
            }
        }
    }

    nt35350_init_sequence();
    w2_diag_record(1);                   /* 阶段1：DCS 初始化序列后 */

    /* 官方 bsp_lcd 的顺序：LCM 命令序列 → init_te（时序发生器）→ 注册回调
     * → power_off。v5 曾把 init_te 提到序列之前（怀疑 HTT=0 导致开扫描锁死），
     * 后经 Linux 驱动源码确认真正原因是 DSI 缺少 RACK 应答，这里改回官方顺序。 */
    w2_dbg_mark(W2_ST_LCD_TE);
    hal_display_lcd_init_te(W2_LCD_FRAME_RATE, W2_LCD_BACK_PORCH,
                            W2_LCD_FRONT_PORCH, W2_LCD_WIDTH, W2_LCD_HEIGHT,
                            W2_LCD_OUTPUT_FMT);

    w2_dbg_mark(W2_ST_LCD_BACKLIGHT);
    w2_lcd_set_backlight(W2_LCD_BL_DEFAULT);

#ifdef W2_LCD_POWER_CYCLE
    /* 官方 bsp_lcd_init() 收尾 power_off，之后靠面板自刷新保持画面；
     * 下一次送显前（clear/flush）会再 power_on。 */
    w2_dbg_mark(W2_ST_LCD_PWROFF);
    w2_lcd_power_off();
#endif

    w2_dbg_mark(W2_ST_LCD_DONE);
    return true;
}

void w2_lcd_set_backlight(uint8_t level)
{
    uint32_t d[2];

    if (level == s_bl_level) {
        return;                          /* 原厂同样做了这层缓存 */
    }
    s_bl_level = level;

    /* DCS 0x51 Set Brightness：长写 2 字节，第二个字节是亮度 */
#ifdef W2_LCD_POWER_CYCLE
    w2_lcd_power_on();                   /* 独立调用时 DSI 可能已断电，先恢复 */
#endif
    d[0] = 0x00023902;
    d[1] = ((uint32_t)level << 8) | 0x51;
    nt35350_send_queue(d, 2);
#ifdef W2_LCD_POWER_CYCLE
    w2_lcd_power_off();
#endif
}

/* ------------------------------------------------------------------ */
/* 背光的另外两条硬件路径                                              */
/*                                                                    */
/* 依据（都是硬证据，不是猜）：                                        */
/*   1. 原厂 NVMD 里 backlightType = 0x01；而 SDK 的枚举是             */
/*        BACKLIGHT_TYPE_ISINK = 0                                     */
/*        BACKLIGHT_TYPE_DISPLAY_PWM = 1     ← 原厂就是这个            */
/*        BACKLIGHT_TYPE_LCM_BRIGHTNESS = 2                            */
/*      也就是说 DCS 0x51 那条路（我们一直在用的）**原厂根本没用**。   */
/*   2. GPIO_44 的复用号 2 = HAL_GPIO_44_DISP_PWM，和 backlightType=1  */
/*      完全对上：背光亮度是这块 DISP_PWM 硬件出波形调的。             */
/*   3. SDK 的 bsp_backlight_init_display_pwm() 就两句：                */
/*        hal_display_pwm_init(HAL_DISPLAY_PWM_CLOCK_26MHZ);           */
/*        hal_display_pwm_set_duty(80);                                */
/*      它自己不改 pinmux，所以复用要我们手动设。                      */
/*                                                                    */
/* 注意：GPIO_44 同时被我们当成"面板模拟电源使能"在用（拉高才读得到   */
/* ID）。切成 PWM 之后该脚由波形驱动，等于一直有高电平，理论上不影响   */
/* 面板供电；万一影响，现象会是**整屏变黑**，那也是一条有用的信息。    */
/* ------------------------------------------------------------------ */
/* 背光正常控制入口：ISINK 通道 0，level 0=关，1..255 分 6 档电流。
 * 2026-11-06 实测确认：真正点亮前光的就是这条路（通道 0），
 * DCS 0x51 和 GPIO44/DISP_PWM 都不是。 */
void w2_lcd_backlight_isink_level(uint8_t level)
{
    static bool on = false;
    uint8_t idx;

    if (level == 0u) {
        if (on) {
            (void)hal_isink_deinit(HAL_ISINK_CHANNEL_0);
            on = false;
        }
        return;
    }

    idx = (uint8_t)(level / 43u);           /* 0..5 → 4mA..24mA */
    if (idx > 5u) {
        idx = 5u;
    }

    if (!on) {
        hal_isink_init(HAL_ISINK_CHANNEL_0);
        hal_isink_set_clock_source(HAL_ISINK_CHANNEL_0, HAL_ISINK_CLOCK_SOURCE_2MHZ);
        hal_isink_set_mode(HAL_ISINK_CHANNEL_0, HAL_ISINK_MODE_REGISTER);
        on = true;
    }
    hal_isink_set_step_current(HAL_ISINK_CHANNEL_0, (hal_isink_current_t)idx);
}

void w2_lcd_backlight_pwm(bool enable, uint8_t percent)
{
    if (!enable) {
        (void)hal_display_pwm_deinit();
        /* 关键：关掉之后必须把 44 拉回 GPIO 高电平 —— 它是面板供电使能，
         * 停在低电平会让整块屏立刻黑掉（实测过，就是变黑的直接原因）。 */
        hal_pinmux_set_function(HAL_GPIO_44, HAL_GPIO_44_GPIO44);
        hal_gpio_set_direction(HAL_GPIO_44, HAL_GPIO_DIRECTION_OUTPUT);
        hal_gpio_set_output(HAL_GPIO_44, HAL_GPIO_DATA_HIGH);
        return;
    }

    hal_pinmux_set_function(HAL_GPIO_44, HAL_GPIO_44_DISP_PWM);
    if (HAL_DISPLAY_PWM_STATUS_OK !=
        hal_display_pwm_init(HAL_DISPLAY_PWM_CLOCK_26MHZ)) {
        w2_dbg_mark(W2_ST_LCD_DONE);     /* 失败也留痕，便于读报告 */
    }
    hal_display_pwm_set_duty(percent);
}

/* 把 GPIO_44 恒定拉高 = 面板供电恢复（也是背光芯片使能）。
 * 每次试探其它引脚之前都调一次，防止上一阶段把屏弄黑。 */
void w2_lcd_panel_power_restore(void)
{
    hal_pinmux_set_function(HAL_GPIO_44, HAL_GPIO_44_GPIO44);
    hal_gpio_set_direction(HAL_GPIO_44, HAL_GPIO_DIRECTION_OUTPUT);
    hal_gpio_set_output(HAL_GPIO_44, HAL_GPIO_DATA_HIGH);
}

/* 逐个试探 GPIO 45..48 里有没有背光使能脚。
 * 官方运行时这四个脚都是 "mode0 / 输出低"，但那份快照可能拍在息屏状态，
 * 不能据此排除；这里逐个拉高，谁亮就是谁。 */
void w2_lcd_gpio_probe(uint32_t pin, bool high)
{
    if (pin < 45u || pin > 48u) {
        return;
    }
    hal_pinmux_set_function(pin, 0);
    hal_gpio_set_direction(pin, HAL_GPIO_DIRECTION_OUTPUT);
    hal_gpio_set_output(pin, high ? HAL_GPIO_DATA_HIGH : HAL_GPIO_DATA_LOW);
}

/* PMU 内部 ISINK 电流沉。原厂配置没用这条路，但硬件上 LED 也可能挂在
 * 这里，作为兜底试一把：24mA 双路是 SDK 示例里给背光的典型值。 */
void w2_lcd_backlight_isink(bool enable)
{
    if (!enable) {
        (void)hal_isink_deinit(HAL_ISINK_CHANNEL_0);
        return;
    }

    hal_isink_init(HAL_ISINK_CHANNEL_0);
    hal_isink_set_clock_source(HAL_ISINK_CHANNEL_0, HAL_ISINK_CLOCK_SOURCE_2MHZ);
    hal_isink_set_mode(HAL_ISINK_CHANNEL_0, HAL_ISINK_MODE_REGISTER);
    hal_isink_set_step_current(HAL_ISINK_CHANNEL_0, HAL_ISINK_OUTPUT_CURRENT_24_MA);
}

/* ------------------------------------------------------------------ */
/* 颜色通道修正：R 与 G 互换                                           */
/*                                                                    */
/* 2026-11-06 由翻拍照片定量反推：把纯红 0xF800 送上屏，照片里那个标记  */
/* 是 **绿色**；纯绿 0x07E0 的圆环显示成 **品红**；青 0x07FF 显示成淡紫；*/
/* 黄 0xFFE0 和白色 0xFFFF 不变 —— 这四条同时成立，只有"R 与 G 互换"   */
/* 能解释（R↔B 会让青变黄、G↔B 会让黄变品红，都对不上）。              */
/*                                                                    */
/* 成因在控制器/面板的 6 位通道映射上：红(63,0,0) 出来是 (0,63,0)。     */
/* 这里就在送显前做一次 6 位精度的交换，代价是红通道少 1 位，肉眼无感。  */
/* 定义 W2_LCD_SWAP_RG 为 0 可以随时关掉。                             */
/* 现在它由 Makefile + 顶部【显示管线方案总开关】统一给出：新方案 0
 * （交换分支不编入）、回退 1。下面这三条 #ifndef 是早期就地兜底，
 * 保留不删；顶部一旦定义过 W2_LCD_SWAP_RG，这里就不会再把它改回 1。 */
/* ------------------------------------------------------------------ */
#ifndef W2_LCD_SWAP_RG
#define W2_LCD_SWAP_RG 1
#endif

/* 每行可见区间（屏幕全局 x 坐标），开机算一次。
 * 原来对 102400 个像素逐个算 dx*dx+dy*dy 判断是否在圆内，实测吃掉 359ms；
 * 而圆的边界对每一行只取决于 y，完全可以在开机时预算好。
 * s_clip_l > s_clip_r 表示该行整行不可见（圆外或超过底部截断线）。 */
static int16_t s_clip_l[W2_LCD_HEIGHT];
static int16_t s_clip_r[W2_LCD_HEIGHT];
static bool    s_clip_ready;

static void lcd_clip_precompute(void)
{
    int y;

    for (y = 0; y < W2_LCD_HEIGHT; y++) {
        int32_t dy  = (int32_t)y - W2_VISIBLE_CY;
        int32_t rem = (int32_t)W2_VISIBLE_R * W2_VISIBLE_R - dy * dy;
        int32_t dx  = 0;

        if (rem < 0 || y > W2_VISIBLE_BOTTOM) {
            s_clip_l[y] = 1;
            s_clip_r[y] = 0;                 /* 整行涂黑 */
            continue;
        }
        /* floor(sqrt(rem))：增量法，只在开机跑一次，代价可忽略。
         * 原判断是 dx*dx + dy*dy > R*R 才涂黑，即 |dx| <= floor(sqrt(rem))
         * 的闭区间内可见，边界行为与原实现逐像素比较完全一致。 */
        while ((dx + 1) * (dx + 1) <= rem) {
            dx++;
        }
        s_clip_l[y] = (int16_t)(W2_VISIBLE_CX - dx);
        s_clip_r[y] = (int16_t)(W2_VISIBLE_CX + dx);
    }
    s_clip_ready = true;
}

/* 与原来的 6 位精度 R/G 互换逐位等价，但用 4 次位运算代替
 * 5 次取值 + 3 次移位 + 2 次拼装。推导（v = RRRRR GGGGGG BBBBB）：
 *   (g6>>1)<<11 == (v<<5) & 0xF800
 *   r6<<5       == ((v>>5)&0x07C0) | ((v>>10)&0x0020)
 *   b5          == v & 0x001F
 * 已用穷举 65536 个 RGB565 值验证等价。 */
static inline uint16_t lcd_swap_rg16(uint16_t v)
{
    return (uint16_t)(((v << 5) & 0xF800u) |
                      ((v >> 5) & 0x07C0u) |
                      ((v >> 10) & 0x0020u) |
                      (v & 0x001Fu));
}

/* 默认构建里本函数不被调用（见 w2_lcd_flush 的 W2_LCD_CPU_PIXFIX 门控），
 * 加 unused 属性避免 -Wall/-Wextra 下的 -Wunused-function 警告。函数体
 * 完整保留，回退时定义 W2_LCD_CPU_PIXFIX=1 即可原样启用。 */
static void lcd_pixels_fix(uint16_t *p, uint16_t x0, uint16_t y0,
                           uint16_t w, uint16_t h) __attribute__((unused));
static void lcd_pixels_fix(uint16_t *p, uint16_t x0, uint16_t y0, uint16_t w, uint16_t h)
{
    uint32_t j;

    if (!s_clip_ready) {
        lcd_clip_precompute();
    }

    for (j = 0; j < h; j++) {
        uint16_t *row = p + (uint32_t)j * w;
        int32_t  gy  = (int32_t)y0 + (int32_t)j;
        int32_t  lo, hi;              /* i 只在下面的 SWAP_RG 分支里用，随分支一起声明 */
        uint32_t nbytes = (uint32_t)w * 2u;

        if (gy < 0 || gy >= W2_LCD_HEIGHT) {
            memset(row, 0, nbytes);
            continue;
        }

        /* 把屏幕全局 x 区间换算成这块局部缓冲的列区间 */
        lo = (int32_t)s_clip_l[gy] - (int32_t)x0;
        hi = (int32_t)s_clip_r[gy] - (int32_t)x0;
        if (lo < 0) { lo = 0; }
        if (hi > (int32_t)w - 1) { hi = (int32_t)w - 1; }

        if (lo > hi) {
            memset(row, 0, nbytes);
            continue;
        }
        /* 圆外整段涂黑：memset 走 32 位写，比逐像素赋值快一个数量级 */
        if (lo > 0) {
            memset(row, 0, (uint32_t)lo * 2u);
        }
        if (hi < (int32_t)w - 1) {
            memset(&row[hi + 1], 0,
                   (uint32_t)((int32_t)w - 1 - hi) * 2u);
        }

#if W2_LCD_SWAP_RG
        /* g_buf 在 .noncached_zidata，每次 16 位读/写都要走总线 ——
         * 实测这才是 430ms/帧 的真正瓶颈（不是运算）。
         * 改成一次 32 位读、一次 32 位写处理两个像素，显存访问次数减半。
         * 用 memcpy 而非指针强转，避开 strict-aliasing 优化下的未定义行为；
         * GCC 在 -Os 下会把它编成单条 ldr/str。 */
        {
            int32_t  first = lo;
            int32_t  i;              /* 只在 SWAP_RG=1 时才有意义，随分支编入 */
            uint32_t pairs;
            uint32_t rem;

            if (first & 1) {                 /* 奇数起点先单独处理一个 */
                row[first] = lcd_swap_rg16(row[first]);
                first++;
            }
            if (first <= hi) {
                pairs = (uint32_t)(hi - first + 1) / 2u;
                for (i = 0; (uint32_t)i < pairs; i++) {
                    uint32_t word, a, b;
                    uint16_t *pair = &row[first + 2 * i];

                    memcpy(&word, pair, 4u);
                    a = word & 0xFFFFu;
                    b = word >> 16;
                    word = (uint32_t)lcd_swap_rg16((uint16_t)a) |
                           ((uint32_t)lcd_swap_rg16((uint16_t)b) << 16);
                    memcpy(pair, &word, 4u);
                }
                rem = (uint32_t)(hi - first + 1) & 1u;
                if (rem) {                   /* 奇数长度，补最后一个 */
                    row[hi] = lcd_swap_rg16(row[hi]);
                }
            }
        }
#endif
    }
}

void w2_lcd_flush(const void *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    hal_display_lcd_layer_input_t layer;
    hal_display_lcd_roi_output_t  roi;
    uint32_t d[3];
    uint16_t x1, y1;
    uint32_t t0, t1, t2;

    if (buf == NULL || w == 0 || h == 0) {
        return;
    }
    if ((uint32_t)x + w > W2_LCD_WIDTH || (uint32_t)y + h > W2_LCD_HEIGHT) {
        return;
    }

    x1 = (uint16_t)(x + w - 1);
    y1 = (uint16_t)(y + h - 1);

    /* 【分段计时保留】t0/t1 之间这一段的耗时写进报告 word56。
     * 默认（W2_LCD_CPU_PIXFIX 未定义）整段为空，word56 应归零 —— 这正是
     * 验证"430ms 像素预处理真的被拿掉"的硬指标。t0/t1 与下面 t2 的计时
     * 代码一律保留，A/B 回退时不用动。
     * 理由：圆外区域物理上被钢圈遮住、roi.roi_background_color 已是 0x0000、
     * full_refresh=1 每帧整屏重画不会残留；R/G 反相改由 24bpp 输出格式与
     * 面板 DCS 0x3A 保持一致来解决，CPU 不该再碰像素。 */
    t0 = w2_hal_millis();
#if defined(W2_LCD_CPU_PIXFIX) && W2_LCD_CPU_PIXFIX
    /* R/G 通道修正 + 圆裁剪：就地改这块缓冲。调用方（LVGL full_refresh /
     * geom 自绘）每次都会把要显示的区域重新写一遍，所以就地改写不会累积。
     * 只在回退方案（Makefile 的 W2_LCD_OFFICIAL_24BPP=0）里才走到这里。 */
    lcd_pixels_fix((uint16_t *)(uintptr_t)buf, x, y, w, h);
#endif
    t1 = w2_hal_millis();

#ifdef W2_LCD_POWER_CYCLE
    w2_lcd_power_on();                   /* 官方 update_screen 模型：先上电 */
#endif

    /* 上一块还没搬完就改图层/ROI，会把那块的数据打乱 */
    lcd_wait_idle();

    /* 图层：告诉 LCD 引擎像素从哪来、什么格式 */
    /* 这一位不是"使能开关"，而是 **图层编号**：
     *   display_lcd_config_layer() 里是 memcpy(&layer_struct[layer_enable], ...)，
     * 直接拿它当下标；后面 apply 时再用 layer_struct[i].layer_enable == LAYERi 判断。
     * 传 1 会把配置写进 layer_struct[1]，真正参与送显的 layer 0 寄存器永远是 0，
     * 于是引擎没有像素源 → DSI 长包永远发不完（DSI_BUSY 卡死）→ 黑屏。
     * SDK 自己（gdi_layer.c / idp_scen）一律传 HAL_DISPLAY_LCD_LAYER0。 */
    layer.layer_enable      = HAL_DISPLAY_LCD_LAYER0;
    layer.alpha             = 0;
    layer.alpha_flag        = false;
    layer.rotate            = HAL_DISPLAY_LCD_LAYER_ROTATE_0;
    layer.source_key_flag   = false;
    layer.rgb_swap_flag     = false;
    layer.byte_swap_flag    = false;
    layer.dither_flag       = false;
    layer.color_format      = HAL_DISPLAY_LCD_LAYER_COLOR_RGB565;
    layer.destination_key_flag = false;
    layer.color_key         = 0;
    /* LWMOFS 是"窗口在**源缓冲**里的偏移"。LVGL 每次 flush 给的是一块
     * w×h 的**局部**缓冲，缓冲原点就是这个区域自己的 (0,0)，所以偏移必须是 0。
     * 之前填了屏幕坐标 x/y，等于让引擎去 w×h 的缓冲里读 (x,y) 处的像素，
     * 大于缓冲范围 → 读不到有效数据 → 画面不变。 */
    layer.window_x_offset   = 0;
    layer.window_y_offset   = 0;
    layer.buffer_address    = (uint32_t)buf;
    /* 字段对应关系（以官方 demo display_demo.c 为准，它做的就是 320×320 推图）：
     *     layer_para.row_size    = height;
     *     layer_para.column_size = width;
     *     layer_para.pitch       = width * 2;     <-- 单位是**字节**
     * apply_setting() 把它交给 SET_LCD_LAYER_WINDOW_SIZE(i, column_size, row_size)，
     * 宏写成 (height << 16) | width，而寄存器位域是 COLUMN[11:0]=宽、ROW[27:16]=高，
     * 所以 column_size 必须传宽、row_size 必须传高。
     *
     * pitch 是"源缓冲一行的字节数"，不是像素数。之前写成 w（320），
     * 引擎每行只取 160 个像素就跳到下一个 320 字节边界 —— 画面横向被压成一半、
     * 行与行错位，表现就是"显示不全 / 只出现一部分内容 / 颜色乱"。
     * 一整屏纯色看不出这个问题，这正是它躲了这么久的原因。 */
    layer.row_size    = h;
    layer.column_size = w;
    layer.pitch       = (uint32_t)w * 2u;    /* RGB565：每像素 2 字节 */
    hal_display_lcd_config_layer(&layer);

    /* ROI */
    roi.target_start_x        = x;
    roi.target_start_y        = y;
    roi.target_end_x          = x1;
    roi.target_end_y          = y1;
    roi.roi_offset_x          = 0;
    roi.roi_offset_y          = 0;
    /* 判别用：图层如果没盖住 ROI，就会露出这块背景色。
     *   看到红 → 图层根本没参与合成（使能/地址无效）
     *   看到缓冲内容 → 图层正常
     *   看到黑 → 图层参与合成了，但读回来的像素是 0（地址/几何/格式）
     *
     * 【2026-11-06 起改为黑色 0x0000】原来填的是诊断红 0xF800。诊断阶段已经
     * 结束，红底留在这里有两个害处：① 万一某帧图层没覆盖满，屏幕上会闪红；
     * ② 表盘是深色主题，红底和整体配色冲突。改黑后行为与"没有内容"一致。 */
    roi.roi_background_color  = 0x0000u;
    roi.main_lcd_output       = W2_LCD_OUTPUT_FMT;
    hal_display_lcd_config_roi(&roi);

    /* 官方 bsp_lcd_update_screen() 每次送显前都会算一次 TE 等待行数：
     *     hal_display_lcd_calculate_te(width, height);
     *     hal_display_lcd_apply_setting();
     * 移植时漏了第一句。它只写 SYNC_CNT.WAITLINE 一个字段（决定面板
     * 回扫到第几行后才允许主机开始搬数据），但缺了它 TE 同步就没有基准。 */
    hal_display_lcd_calculate_te(W2_LCD_WIDTH, W2_LCD_HEIGHT);
    s_apply_rc = (int32_t)hal_display_lcd_apply_setting();
    s_pscon_apply = lcd_dsi_register_ptr->LCD_DSI_PSCON_REGISTER.value;

    /* CASET：列地址 */
    d[0] = 0x00053902;
    d[1] = (((uint32_t)(x1 >> 8) & 0xFF) << 24) |
           (((uint32_t)(x  & 0xFF))      << 16) |
           (((uint32_t)((x >> 8) & 0xFF))<< 8)  | 0x2A;
    d[2] = (uint32_t)(x1 & 0xFF);
    nt35350_send_queue(d, 3);

    /* RASET：行地址 */
    d[0] = 0x00053902;
    d[1] = (((uint32_t)(y1 >> 8) & 0xFF) << 24) |
           (((uint32_t)(y  & 0xFF))      << 16) |
           (((uint32_t)((y >> 8) & 0xFF))<< 8)  | 0x2B;
    d[2] = (uint32_t)(y1 & 0xFF);
    nt35350_send_queue(d, 3);

    hal_display_dsi_set_transfer_mode(HAL_DISPLAY_DSI_TRANSFER_MODE_HS);
    /* 清掉上一帧遗留的 FRAME_DONE（W1C），让下面的等待只认**本帧**。
     * 不清的话标志一直是 1，等待会立刻"成功"，等于没同步。 */
    lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.FRAME_DONE_INT_FLAG = 0;
    hal_display_lcd_start_dma(false);

    /* 最后一条走官方 TE 分支（te_enable=1 → BTA 等 TE 再发）。
     * 面板不出 TE 时它会超时并退回普通发送，不会卡死。 */
    (void)nt35350_send_mem_write();

    /* 单缓冲必须等这一帧真的搬完再返回，否则 LVGL 立刻覆盖缓冲 → 撕裂。
     * 上限 50ms（约 3 个 60Hz 帧周期），超时也返回，绝不无超时死等。 */
    t2 = w2_hal_millis();
    lcd_wait_frame_done(W2_FRAME_DONE_WAIT_MS);
    /* 分段耗时：写进自检报告 word56/57/58，用来给"690ms 到底花在哪"定罪。
     * 用 32K 时基，1ms 分辨率；三段相加约等于 word55 的整帧耗时。 */
    g_flush_t_pixels = t1 - t0;
    g_flush_t_dsi    = t2 - t1;
    g_flush_t_wait   = w2_hal_millis() - t2;

#ifdef W2_LCD_DIAG_TL
    /* 送帧后的时间序列快照。
     * 【必须默认关掉】这一段内部有 hal_gpt_delay_ms(1) + (20) + (200)
     * 共 221ms 的**阻塞**延时，且在每帧 flush 里都被调用 —— 这就是
     * "表盘刷新率只有 4fps"的直接根因。诊断已完成，默认不编入；
     * 需要再看 DSI/PHY 时间序列时用 -DW2_LCD_DIAG_TL 打开。 */
    w2_diag_frame_timeline();
#endif

#ifdef W2_LCD_POWER_CYCLE
    /* 官方靠 FRAME_DONE 中断回调 power_off；这里没有中断，改为带超时
     * 轮询，等帧搬完再断电，否则断电会丢掉还没送出去的数据。 */
    {
        uint32_t guard = W2_FRAME_DONE_POLL_MAX;
        while (guard-- &&
               lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.FRAME_DONE_INT_FLAG == 0) {
            /* 自旋 */
        }
    }
    w2_lcd_power_off();
#endif
}

/*
 * 整屏推一帧纯色。
 *
 * 走的是官方 bsp_lcd_clear_screen() 的路子：**不传像素数据**，只把颜色写进
 * ROI 的背景色寄存器，由 LCD 引擎自己铺满整个 ROI。这样不依赖图层缓冲、
 * 也不依赖 LVGL，是验证"整条显示链路是否通"最小的一步。
 *
 * 和官方一字不差的部分：ROI 目标区 = 全屏、bg_color 的 RGB565→RGB888 展开、
 * apply_setting() → start_dma(0) → 0x2C3909。官方靠 FRAME_DONE 中断收尾，
 * 这里改成限次轮询（没有中断也没有调度器）。
 */
void w2_lcd_clear(uint16_t rgb565)
{
    hal_display_lcd_roi_output_t roi;
    uint32_t bg = (((uint32_t)rgb565 & 0xF800u) << 8) |
                  (((uint32_t)rgb565 & 0x07E0u) << 5) |
                  (((uint32_t)rgb565 & 0x001Fu) << 3);
    uint32_t guard;

    w2_dbg_mark(43);                     /* 开始推第一帧 */

#ifdef W2_LCD_POWER_CYCLE
    w2_lcd_power_on();                   /* 官方 clear_screen 模型：先上电 */
#endif

    lcd_wait_idle();

    roi.target_start_x       = 0;
    roi.target_start_y       = 0;
    roi.target_end_x         = W2_LCD_WIDTH - 1;
    roi.target_end_y         = W2_LCD_HEIGHT - 1;
    roi.roi_offset_x         = 0;
    roi.roi_offset_y         = 0;
    roi.roi_background_color = bg;
    roi.main_lcd_output      = W2_LCD_OUTPUT_FMT;

    hal_display_lcd_config_roi(&roi);
    hal_display_lcd_calculate_te(W2_LCD_WIDTH, W2_LCD_HEIGHT);
    s_apply_rc = (int32_t)hal_display_lcd_apply_setting();
    s_pscon_apply = lcd_dsi_register_ptr->LCD_DSI_PSCON_REGISTER.value;
    hal_display_lcd_start_dma(false);

    /* 关键采样 1：给引擎 2 ms 再读 RUN。
     * 不能紧接着写 START 就读 —— 那样即使引擎正常也可能还没把 RUN 置起来，
     * 得到假阴性。整屏 320x320 走 DSI 约 8 ms，2 ms 时必然还在 RUN。 */
    hal_gpt_delay_ms(2);
    s_run_seen = LCD_IS_RUNNING ? 1u : 0u;

    /* 关键采样 1b：回读 ROI 尺寸寄存器。apply_setting() 刚写过 320x320，
     * 块活着就一定读回 0x01400140；读回 0 说明这块寄存器根本没响应。 */
    if (lcd_register_ptr->lcd_wroisize_register.value == 0u) {
        s_roi_zero = 1;
    }

    (void)nt35350_send_mem_write();      /* 官方 TE 分支，带超时兜底 */

    /* 等这一帧搬完。200 万次约 100 ms 量级，整屏 320x320 远用不了这么久 */
    guard = 2000000u;
    while (guard-- &&
           lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.FRAME_DONE_INT_FLAG == 0) {
        /* 自旋 */
    }

    /* 关键采样 2：循环退出时若标志已置位，就是真的搬完了 */
    if (lcd_dsi_register_ptr->LCD_DSI_INTSTA_REGISTER.field.FRAME_DONE_INT_FLAG) {
        s_fd_seen = 1;
    }

    w2_dbg_mark(44);                     /* 第一帧推完（不管成没成） */

#ifdef W2_LCD_POWER_CYCLE
    /* 官方 clear_screen 收尾 power_off，靠面板自刷新保持画面。
     * W2_LCD_SELFTEST_KEEP_POWER：诊断用，保持 DSI 上电，便于 BROM 读
     * 运行态寄存器（START/INTSTA/STATE_DBG/MIPITX PLL）。 */
#ifndef W2_LCD_SELFTEST_KEEP_POWER
    w2_lcd_power_off();
#endif
#endif
}

void w2_lcd_fill(uint16_t rgb565)
{
    w2_lcd_clear(rgb565);
}

/* ------------------------------------------------------------------ */
/* 极简文本显示（诊断用）                                              */
/*                                                                    */
/* 目的不是做 UI，而是给"屏幕到底有没有收到画面"一个肉眼可判的判据：   */
/* 白底 + 黑字，背光即使全灭也能借环境光看出字形。                      */
/* 5x7 点阵，放大 6 倍，只带够拼 "W2 HELLO" 的字模。                    */
/* ------------------------------------------------------------------ */
#define W2_TXT_W       320
#define W2_TXT_H       72
#define W2_TXT_SCALE   6
#define W2_TXT_GAP     2                     /* 字间留空（单位：点阵列） */

static const uint8_t g_gl_W[7] = {0x11, 0x11, 0x11, 0x15, 0x15, 0x1B, 0x11};
static const uint8_t g_gl_2[7] = {0x0E, 0x01, 0x01, 0x06, 0x08, 0x10, 0x1F};
static const uint8_t g_gl_H[7] = {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11};
static const uint8_t g_gl_E[7] = {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F};
static const uint8_t g_gl_L[7] = {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F};
static const uint8_t g_gl_O[7] = {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E};
static const uint8_t g_gl_K[7] = {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11};

static const uint8_t *w2_glyph(char c)
{
    switch (c) {
    case 'W': return g_gl_W;
    case '2': return g_gl_2;
    case 'H': return g_gl_H;
    case 'E': return g_gl_E;
    case 'L': return g_gl_L;
    case 'O': return g_gl_O;
    case 'K': return g_gl_K;
    default:  return NULL;                   /* 空格等：不画 */
    }
}

void w2_lcd_show_text(const char *s)
{
    static uint16_t buf[W2_TXT_W * W2_TXT_H];
    uint32_t px, py;
    uint16_t cx;
    int      y0;

    if (s == NULL) {
        return;
    }

    /* 白底 */
    for (px = 0; px < (uint32_t)W2_TXT_W * W2_TXT_H; px++) {
        buf[px] = 0xFFFF;
    }

    /* 竖直居中 */
    y0 = (W2_TXT_H - 7 * W2_TXT_SCALE) / 2;
    if (y0 < 0) {
        y0 = 0;
    }

    cx = 0;
    while (*s != '\0' && cx < W2_TXT_W) {
        const uint8_t *g = w2_glyph(*s);
        if (g != NULL) {
            int row, col, sy, sx;
            for (row = 0; row < 7; row++) {
                for (col = 0; col < 5; col++) {
                    if ((g[row] >> (4 - col)) & 1u) {
                        for (sy = 0; sy < W2_TXT_SCALE; sy++) {
                            for (sx = 0; sx < W2_TXT_SCALE; sx++) {
                                uint32_t xx = (uint32_t)cx + col * W2_TXT_SCALE + sx;
                                uint32_t yy = (uint32_t)y0 + row * W2_TXT_SCALE + sy;
                                if (xx < W2_TXT_W && yy < W2_TXT_H) {
                                    buf[yy * W2_TXT_W + xx] = 0x0000;  /* 黑字 */
                                }
                            }
                        }
                    }
                }
            }
        }
        cx = (uint16_t)(cx + (5 + W2_TXT_GAP) * W2_TXT_SCALE);
        s++;
    }

    /* 送到屏幕中间 */
    w2_lcd_flush(buf, 0, (uint16_t)((W2_LCD_HEIGHT - W2_TXT_H) / 2),
                 W2_TXT_W, W2_TXT_H);
}


/* ================================================================== */
/* 屏幕诊断：只回答两个是非题，并把答案编码成复位间隔                   */
/*                                                                    */
/* 本机没有串口、没有日志、没有可用 RAM 回读通道，唯一能观测的是         */
/* "最后一次喂狗 → 看门狗复位" 这段间隔。所以把结论变成秒数：           */
/*                                                                    */
/*   A. DSI 命令到底有没有真的发出去？                                  */
/*      nt35350_send_queue() 每条命令都在等 CMD_DONE。8 条全等到 → 0 分，*/
/*      有任何一条超时 → +40 秒。非 0 说明连控制器的完成位都拿不到，     */
/*      问题在 DSI 时钟/引擎，不在面板。                                */
/*                                                                    */
/*   B. 面板应不应答？                                                 */
/*      读 DCS 0x04（Read DDB）3 字节：                                 */
/*        读失败                        → +0 秒（面板没应答）          */
/*        读到但 ID[0] 不是 0x23/0x30   → +10 秒                       */
/*        ID[0] 对、ID[1] 不是 0x80     → +20 秒                       */
/*        完全符合原厂判据              → +30 秒（面板活着！）          */
/*                                                                    */
/* 基线（不含任何编码）≈ 开机 2 秒 + 看门狗 15 秒 + 复位 1 秒 ≈ 19 秒，  */
/* 所以最终间隔落在：                                                   */
/*   19 / 29 / 39 / 49 秒  → DSI 命令全部成功，面板应答等级 0/1/2/3     */
/*   59 / 69 / 79 / 89 秒  → DSI 命令有超时，再叠加面板应答等级         */
/*                                                                    */
/* 注意：这一版**故意不推任何画面**。推屏要等 FRAME_DONE，而我们已实测  */
/* 它 15/15 全部超时，每次都要空转上百毫秒，只会把基线搅乱。            */
/* ================================================================== */
void w2_lcd_selftest(void)
{
    uint32_t penalty;
    uint32_t i;

    /* 背光拉满：反射屏本身不需要背光，但如果这版面板带 LED 补光，
     * 拉满能确保"黑屏"不是亮度设成 0 造成的。 */
    w2_lcd_set_backlight(255);

    /* 先推白底 */
    w2_lcd_clear(0xFFFF);

    /* 再在白底上画黑字。文字比纯色更容易判断"到底有没有送到屏上"：
     * 纯色如果只是背光没开，看起来就是"黑"；而白底黑字即使背光全灭，
     * 借着环境光也应该能看到字形轮廓。 */
    w2_lcd_show_text("W2 HELLO");
    w2_diag_record(2);                   /* 阶段2：送帧后 */

    /* ---- 这一版要回答的两个是非题 ----
     *
     * 加了 0x35（TE 使能）和 BTA 送显之后，整条链路上只剩两个未知：
     *
     *   TE 通不通？    BTA 请求发出后有没有等到 TE_RDY（s_te_ok）
     *   帧搬完没？     有没有等到 FRAME_DONE（s_fd_seen）
     *
     * 基线（不含编码）实测约 16.5 秒，所以：
     *   16.5 秒  两个都没 → 面板仍然不工作，且数据没发出去
     *   46.5 秒  帧搬完了，但 TE 没等到 → 面板在收数据，TE 这条路有问题
     *   76.5 秒  TE 通了，但帧没搬完 → 同步建立了，卡在搬运
     *  106.5 秒  两个都通 → 显示链路全通，屏幕这时应该是亮的
     */
    /* --- 本轮：把 PHY 状态码当数值编码（100ms/单位，9 bit）---
     *
     * 之前用 1 bit / 10 秒，一轮只能验一个猜想，效率太低。
     * 现在直接把 DPHY_CTL_STATE_C（bit0..8）的**整个数值**编码进复位间隔：
     *   复位间隔 = 基准 + 值 × 0.1 秒
     *
     * 判读依据（SDK 的 display_dsi_deinit 里写着）：
     *   while (DPHY_CTL_STATE_C != 0x80);   → 0x80 是 ULPS 态
     * 所以：
     *   值 = 0x80(128) → PHY 停在 ULPS，根本没在发波
     *   值 = 0（就没被驱动）→ 这块寄存器没响应
     *   其他值        → PHY 处于别的状态，说明它确实在跑
     */
#ifdef W2_DIAG_CALIB
    penalty = 0;                         /* 校准：测纯基准 */
#else
    penalty = 0;                         /* 改用 flash 日志，不再用时间编码 */
#endif

    /* 边喂狗边延时，把结论写进时间轴（100ms/单位） */
    for (i = 0; i < penalty; i++) {
        w2_dbg_feed();
        hal_gpt_delay_ms(100);
    }

    /* 把 4 个阶段的快照落到 flash：复位后 BROM 直接读回，一次拿到全部寄存器。 */
    w2_diag_record(3);
    w2_diag_flush_to_flash();

    /* flash 写不进去时，把两个返回码编码进复位间隔（1s/单位）：
     *     units = (-erase_rc)*10 + (-write_rc)
     * 基准约 32.9s（BROM 停留 13s + 初始化 + 15s 看门狗）。
     *     0 → 擦写都成功，直接去看 flash 里的快照
     *    30 → erase=-3 地址错   50 → erase=-5 未初始化   70 → erase=-7 擦除失败
     *    个位对应 write 的错误码，含义相同。 */
    {
        uint32_t units = (((uint32_t)(-g_flash_rc[0])) & 0xFu) * 10u
                       + (((uint32_t)(-g_flash_rc[1])) & 0xFu);

        for (i = 0; i < units; i++) {
            w2_dbg_feed();
            hal_gpt_delay_ms(1000);
        }
    }

    /* 停止喂狗。15 秒后看门狗复位 → BROM 重新出现 → 时间线闭合。 */
    for (;;) {
        hal_gpt_delay_ms(100);
    }
}

/* ------------------------------------------------------------------ */
/* 读面板 ID（DCS 0x04 Read DDB Start）                                */
/*                                                                    */
/* 这是唯一能区分「面板没上电」和「面板上电了但没收到像素」的手段：      */
/*   - 读成功且 ID 对 → 面板模拟电源、DSI 收发、复位都正常，问题只在送显 */
/*   - 读失败         → 面板根本没应答（没供电 / 没退出复位 / DSI 没真发）*/
/*                                                                    */
/* SDK 的实现带 5 次重试、每次 1 ms 超时，失败时会软件复位 DSI 引擎，    */
/* 不会死等，所以在初始化之后调用是安全的。                            */
/* ------------------------------------------------------------------ */
bool w2_lcd_read_id(uint8_t id[3])
{
    if (id == NULL) {
        return false;
    }
    id[0] = 0;
    id[1] = 0;
    id[2] = 0;

    return (hal_display_dsi_read_register(0x04u, id, 3u) == HAL_DISPLAY_DSI_STATUS_OK);
}

bool w2_lcd_check_id(void)
{
    /* 原厂 LCD_CheckID_NT35350（0x080C4944）读 3 字节，
     * 判定 byte[0] ∈ {0x23,0x30} 且 byte[1] == 0x80。
     * 见下方 w2_lcd_read_id()。 */
    uint8_t id[3] = { 0, 0, 0 };

    if (!w2_lcd_read_id(id)) {
        return false;
    }
    return (id[0] == 0x23u || id[0] == 0x30u) && id[1] == 0x80u;
}

/* ---- 诊断取值 ---- */
uint32_t w2_lcd_pscon(void)
{
    return s_pscon_apply;
}

uint32_t w2_lcd_roicon(void)
{
    return lcd_register_ptr->lcd_wroicon_register.value;
}

int32_t w2_lcd_apply_rc(void)
{
    return s_apply_rc;
}

#endif /* HAL_DISPLAY_LCD_MODULE_ENABLED */
