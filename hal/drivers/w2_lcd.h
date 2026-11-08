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

#define W2_LCD_WIDTH        320
#define W2_LCD_HEIGHT       320

/* LCD 时序发生器的四个参数，取自原厂 IOCTRL 的 tbb 跳转表
 * （0x080C49DC 起）：帧率 60、back porch 50、front porch 0、宽 320。
 * 少了这几个值，hal_display_lcd_init_te() 会把时序配成 0。 */
#define W2_LCD_FRAME_RATE   60
#define W2_LCD_BACK_PORCH   50
#define W2_LCD_FRONT_PORCH  0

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

/* 诊断用：白底黑字显示一行文本（只带 "W2 HELLO" 需要的字模） */
void w2_lcd_show_text(const char *s);

/* 阶段快照：写 RAM，供 BROM 复位后读回 */
void w2_diag_record(uint32_t stage);
void w2_diag_frame_timeline(void);

/* ---- 帧同步状态（w2_lcd_flush 结尾那次 FRAME_DONE 等待的结果）----
 *
 * 这条链路上有一条真实的"静默挂死"路径：SDK 的 hal_gpt_get_free_run_count()
 * 只判 running_status 就顺手启表、**不检查是否启动成功**，所以它可能返回 OK
 * 而计数器不前进。基于时间差写的超时在这种情况下永远到不了，就成了死循环。
 *
 * 因此 w2_lcd_flush() 里的等待自带三重防御（计数不前进检测 / 降级 /
 * 连续超时降级）**并且带自愈**：降级后每 300 帧放行一次探针，探针成功就
 * 恢复 OK。降级期间每帧直接返回、不消耗 CPU。开机自检报告把它写进
 * word51（状态）与 word52（累计降级次数）。 */
#define W2_LCD_FSYNC_OK          0u   /* 同步正常 */
#define W2_LCD_FSYNC_NO_TIMEBASE 1u   /* 拿不到时基 / 计数不前进 → 降级中 */
#define W2_LCD_FSYNC_TIMEOUT     2u   /* 连续多帧等不到 FRAME_DONE → 降级中 */
uint8_t  w2_lcd_frame_sync_status(void);
/* 累计降级次数（自愈后再次降级也累加）。判读：
 *   0 或 1 且随后状态回到 0 → 开机阶段面板未稳，已自愈，不用管；
 *   持续增长               → 链路真的不稳（或时基真的不行），要处理。 */
uint16_t w2_lcd_fsync_degrade_count(void);

/* 只写 ROI 背景色、不传像素，由 LCD 引擎铺满全屏。
 * 对应官方 bsp_lcd_clear_screen()，用于验证显示链路是否打通。 */
void w2_lcd_clear(uint16_t rgb565);

/* 判断实验：用我们自己填的、内容已知的缓冲推一条 16 行带子（不经过 LVGL）。
 *   mode 0 = 竖彩条，按当前行/列填法
 *   mode 1 = 竖彩条，行/列交换填（验证是不是宽高填反）
 *   mode 2 = 纯白（内容与几何无关 → 验证引擎到底有没有读到这块缓冲）
 * 三条带子放在屏幕底部不同 y，一次刷机就能同时看到三种结果。 */

/* 尺寸对照：同一块缓冲，只改"一次推几行"。
 *   color != 0 → 填这块纯色（颜色与几何无关，最干净的对照）
 *   color == 0 → 填竖彩条 */

/* 背光，0~255。走 DCS 0x51，与原厂一致。 */
void w2_lcd_set_backlight(uint8_t level);

/* ------------------------------------------------------------------ */
/* 可见区（2026-11-06 照片实测标定）                                   */
/*                                                                    */
/* 钢圈开口 = 面板 320 的内切圆，只是**底部被壳体切掉一截**：          */
/*   上   y = 0     可见（白框第 0 行拍得到）                          */
/*   下   y ≈ 297   起被壳体压住（底部红条只看到 280..294）            */
/*   左   x ≈ 2     可见                                              */
/*   右   x ≈ 319   可见                                              */
/* 由左右两个边界反推：圆心 x=160、半径≈158.5；再取圆心 y=158，       */
/* 让顶部正好落在 y=0 —— 与"整圆 + 底部截断"完全吻合。                 */
/* UI 内容请控制在半径 150 以内、y ≤ 296。                            */
/* ------------------------------------------------------------------ */
#define W2_VISIBLE_CX      160
#define W2_VISIBLE_CY      158
#define W2_VISIBLE_R       158
#define W2_VISIBLE_BOTTOM  296
#define W2_SAFE_R          150

/* 背光的另外两条硬件通路（原厂 backlightType=1 = DISPLAY_PWM）。
 * pwm：把 GPIO_44 复用成 DISP_PWM 并输出 percent% 占空比；
 *      这是原厂真正在用的那条路，DCS 0x51 反倒不是。
 * isink：PMU 内部电流沉，兜底试探，enable=false 关闭。 */
void w2_lcd_backlight_pwm(bool enable, uint8_t percent);
void w2_lcd_backlight_isink(bool enable);
/* 正式背光接口：0=关，1..255 分 6 档（4~24mA）。实测确认这一条才管用。 */
void w2_lcd_backlight_isink_level(uint8_t level);
void w2_lcd_panel_power_restore(void);
void w2_lcd_gpio_probe(uint32_t pin, bool high);

/* 读回 NT35350 的 ID（DCS 0x04，3 字节），用于确认屏在位。 */
bool w2_lcd_read_id(uint8_t id[3]);

/* 诊断取值：送显后 DSI 包大小寄存器（PSCON）与 ROI 输出寄存器（WROICON）。
 * PSCON 里 bit0..13 = DSI_PS_WC（每包字节数）、bit15..16 = DSI_PS_SEL。
 * 若 DSI_PS_WC 为 0，说明 apply_setting 的格式判断又被 default 分支挡掉了，
 * 长包会永远发不完（DSI_BUSY 死锁）——这就是黑屏的判据。 */
uint32_t w2_lcd_pscon(void);
uint32_t w2_lcd_roicon(void);
/* apply_setting 的实际返回值：0=OK，非 0 说明格式没被识别（包大小不会写） */
int32_t  w2_lcd_apply_rc(void);

/* 按原厂判据检查 ID：id[0] ∈ {0x23,0x30} 且 id[1] == 0x80。 */
bool w2_lcd_check_id(void);

/*
 * 屏幕自检：整屏轮播 白/红/绿/蓝/黑，并故意不返回。
 * 只在定义了 W2_LCD_SELFTEST 时被调用，用来把"初始化是否变成像素"
 * 变成人眼可判读的彩色轮播。
 */
void w2_lcd_selftest(void);

#ifdef __cplusplus
}
#endif

#endif /* W2_LCD_H */
