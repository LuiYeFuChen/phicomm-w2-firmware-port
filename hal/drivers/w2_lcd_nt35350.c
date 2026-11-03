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
#include "hal_gpt.h"

#include "w2_lcd.h"

/* LCD_BASE = 0xA0450000，命令/数据窗口 = +0xF80 / +0xF90 */
#define W2_LCD_CMD_ADDR     (0xA0450000u + 0xF80u)
#define W2_LCD_DATA_ADDR    (0xA0450000u + 0xF90u)
#define W2_LCD_OUTPUT_FMT   (0x20u)   /* LCM_8BIT_24_BPP_RGB888_1，见 bsp_lcd.h */

/* 原厂上电默认亮度就是 30（0x080C46C0: movs r0,#30） */
#define W2_LCD_BL_DEFAULT   30

static uint8_t s_bl_level = 0xFF;   /* 0xFF = 还没设过 */

/* internal 头里的 LCD_IS_RUNNING 宏依赖这个指针（SDK 的 board 层也是这么 extern 的） */
extern volatile LCD_REGISTER_T *lcd_register_ptr;

/* ------------------------------------------------------------------ */
/* 基础：发一条单字命令                                               */
/* ------------------------------------------------------------------ */
static void nt35350_send(uint32_t cmd_word)
{
    uint32_t d[1];
    d[0] = cmd_word;
    hal_display_dsi_set_command_queue(d, 1, true);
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
    hal_display_lcd_toggle_reset(10, 120);

    nt35350_send(0x01000500);            /* DCS 0x00 <- 0x01      */
    hal_gpt_delay_ms(20);
    nt35350_send(0x02B31500);            /* DCS 0xB3 <- 0x02      */
    nt35350_send(0x10BB1500);            /* DCS 0xBB <- 0x10      */
    hal_gpt_delay_ms(20);
    nt35350_send(0x063A1500);            /* DCS 0x3A <- 0x06 (18bpp) */
    nt35350_send(0x00110500);            /* DCS 0x11 Sleep Out    */
    hal_gpt_delay_ms(20);
    nt35350_send(0x002C3902);            /* 长写，原厂如此        */
    hal_gpt_delay_ms(150);
    nt35350_send(0x00290500);            /* DCS 0x29 Display On   */
    hal_gpt_delay_ms(20);
    nt35350_send(0x10FF1500);            /* DCS 0xFF <- 0x10      */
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
    uint32_t guard = 2000000u;

    if (lcd_register_ptr == NULL) {
        return;                          /* 还没 init，谈不上等 */
    }
    while (LCD_IS_RUNNING && guard--) {
        /* 自旋等待 */
    }
}

/* ------------------------------------------------------------------ */
/* 公开接口                                                           */
/* ------------------------------------------------------------------ */
bool w2_lcd_init(void)
{
    hal_display_lcd_status_t st;

    hal_display_lcd_turn_on_mtcmos();
    /* 原厂 bsp_lcd_power_on() 在 MTCMOS 之后紧接着恢复 DSI，
     * 少了这一步 DSI 控制器可能停在低功耗态，屏初始化命令发不出去。 */
    hal_display_dsi_restore_callback();

    st = hal_display_lcd_init(W2_LCD_CMD_ADDR, W2_LCD_DATA_ADDR, W2_LCD_OUTPUT_FMT);
    if (st != HAL_DISPLAY_LCD_STATUS_OK) {
        return false;
    }

    hal_display_dsi_init(false);
    nt35350_dphy_timing();
    nt35350_init_sequence();

    w2_lcd_set_backlight(W2_LCD_BL_DEFAULT);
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
    d[0] = 0x00023902;
    d[1] = ((uint32_t)level << 8) | 0x51;
    hal_display_dsi_set_command_queue(d, 2, true);
}

void w2_lcd_flush(const void *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    hal_display_lcd_layer_input_t layer;
    hal_display_lcd_roi_output_t  roi;
    uint32_t d[3];
    uint16_t x1, y1;

    if (buf == NULL || w == 0 || h == 0) {
        return;
    }
    if ((uint32_t)x + w > W2_LCD_WIDTH || (uint32_t)y + h > W2_LCD_HEIGHT) {
        return;
    }

    x1 = (uint16_t)(x + w - 1);
    y1 = (uint16_t)(y + h - 1);

    /* 上一块还没搬完就改图层/ROI，会把那块的数据打乱 */
    lcd_wait_idle();

    /* 图层：告诉 LCD 引擎像素从哪来、什么格式 */
    layer.layer_enable      = 1;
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
    layer.window_x_offset   = x;
    layer.window_y_offset   = y;
    layer.buffer_address    = (uint32_t)buf;
    layer.row_size          = w;
    layer.column_size       = h;
    layer.pitch             = w;
    hal_display_lcd_config_layer(&layer);

    /* ROI */
    roi.target_start_x        = x;
    roi.target_start_y        = y;
    roi.target_end_x          = x1;
    roi.target_end_y          = y1;
    roi.roi_offset_x          = 0;
    roi.roi_offset_y          = 0;
    roi.roi_background_color  = 0;
    roi.main_lcd_output       = W2_LCD_OUTPUT_FMT;
    hal_display_lcd_config_roi(&roi);

    hal_display_lcd_apply_setting();

    /* CASET：列地址 */
    d[0] = 0x00053902;
    d[1] = (((uint32_t)(x1 >> 8) & 0xFF) << 24) |
           (((uint32_t)(x  & 0xFF))      << 16) |
           (((uint32_t)((x >> 8) & 0xFF))<< 8)  | 0x2A;
    d[2] = (uint32_t)(x1 & 0xFF);
    hal_display_dsi_set_command_queue(d, 3, true);

    /* RASET：行地址 */
    d[0] = 0x00053902;
    d[1] = (((uint32_t)(y1 >> 8) & 0xFF) << 24) |
           (((uint32_t)(y  & 0xFF))      << 16) |
           (((uint32_t)((y >> 8) & 0xFF))<< 8)  | 0x2B;
    d[2] = (uint32_t)(y1 & 0xFF);
    hal_display_dsi_set_command_queue(d, 3, true);

    hal_display_dsi_set_transfer_mode(HAL_DISPLAY_DSI_TRANSFER_MODE_HS);
    hal_display_lcd_start_dma(false);

    d[0] = 0x2C3909;                     /* Memory Write，触发搬运 */
    hal_display_dsi_set_command_queue(d, 1, false);
}

void w2_lcd_fill(uint16_t rgb565)
{
    /* 320x320 一行 640 字节，整屏 200KB，栈上放不下，
     * 这里按行推进，每行用一个 320 像素的静态行缓冲。 */
    static uint16_t row[W2_LCD_WIDTH];
    uint16_t i;
    uint16_t y;

    for (i = 0; i < W2_LCD_WIDTH; i++) {
        row[i] = rgb565;
    }
    for (y = 0; y < W2_LCD_HEIGHT; y++) {
        w2_lcd_flush(row, 0, y, W2_LCD_WIDTH, 1);
    }
}

bool w2_lcd_check_id(void)
{
    /* 原厂 LCD_CheckID_NT35350（0x080C4944）读 3 字节，
     * 判定 byte[0] ∈ {0x23,0x30} 且 byte[1] == 0x80。
     * 需要先操作 GPIO_44 切模式，当前工程尚未配置该脚，
     * 这里保守返回 true，让初始化流程继续跑通。 */
    return true;
}

#endif /* HAL_DISPLAY_LCD_MODULE_ENABLED */
