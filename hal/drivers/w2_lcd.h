/*
 * W2 屏幕驱动：Novatek NT35350，320x320 MIPI DSI
 *
 * 所有参数均从原厂 4MB flash 备份逆向提取，出处见 docs/屏幕参数.md。
 * 设计上刻意不依赖 SDK 的 bsp_lcd / lcm_list 探测机制：
 *   - bsp_lcd 的 lcm_list 里只有 ST7789H2 和 RM69032，都不适配这块屏；
 *   - 直接调用 hal_display_* 更少分支，出问题时也更容易定位。
 */
#ifndef W2_LCD_H
#define W2_LCD_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

#define W2_LCD_WIDTH    320
#define W2_LCD_HEIGHT   320

/*
 * 初始化整条显示链路：上电 → LCD 控制器 → DSI/DPHY → 硬复位 → NT35350 命令序列
 * → 背光。失败返回 false（不重试，由调用方决定）。
 */
bool w2_lcd_init(void);

/*
 * 把一块 RGB565 像素推上屏。
 *   buf  : 像素起始地址（物理地址，LVGL 的 draw buffer 可直接传入）
 *   x,y  : 目标区域左上角
 *   w,h  : 区域尺寸
 * 内部会做 CASET/RASET → 配置 DSI → 启动 DMA → KICK。
 * 采用阻塞式等 DMA 完成，便于和 LVGL 的单缓冲 flush 配合。
 */
void w2_lcd_flush(const void *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h);

/* 整屏填充（调试用）。 */
void w2_lcd_fill(uint16_t rgb565);

/* 背光，0~255。走 DCS 0x51，与原厂一致。 */
void w2_lcd_set_backlight(uint8_t level);

/* 读回 NT35350 的 ID，用于确认屏在位。 */
bool w2_lcd_check_id(void);

#ifdef __cplusplus
}
#endif

#endif /* W2_LCD_H */
