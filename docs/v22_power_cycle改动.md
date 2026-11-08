# v22：官方 power_on/off 模型移植（本轮核心改动）

> 2026-11-04。依据 `docs/ATCI第二轮_官方结构与断电模型.md` 的 §五/§六结论。

## 一句话

自研固件与官方**结构上最大**的差异是：官方每次送显都被
`power_on → 送一帧 → power_off` 包裹（`bsp_lcd_init()` 收尾就下电，
之后靠 NT35350 面板自刷新保持画面）；我们此前一直让 DSI 持续通电、
还死等 `FRAME_DONE`。本版把官方的 power_on/off 模型照搬进来。

## 改动内容（`hal/drivers/w2_lcd_nt35350.c`）

全部用宏 `W2_LCD_POWER_CYCLE` 包裹（Makefile 已开），去掉宏即回退。

1. 新增两个幂等 helper（`s_lcd_powered` 标志保证重复调用安全）：

   ```c
   w2_lcd_power_on()  = hal_display_lcd_turn_on_mtcmos()
                      + hal_display_dsi_restore_callback()   // = dsi_init + restore 时序快照
   w2_lcd_power_off() = hal_display_dsi_deinit()
                      + hal_display_lcd_turn_off_mtcmos()
   ```

2. `w2_lcd_init()`：
   - 手动上电完成后登记 `s_lcd_powered = true`；
   - **收尾新增 `w2_lcd_power_off()`**（`W2_ST_LCD_PWROFF=45` 标记），
     对齐官方 `bsp_lcd_init()` 末尾的 `power_off`。

3. `w2_lcd_set_backlight()`：发 `0x51` 前后包一层 `power_on/off`，
   独立调用（如 selftest）时 DSI 可能已断电，先恢复再发。

4. `w2_lcd_flush()` / `w2_lcd_clear()`：
   - 开头 `power_on`、结尾 `power_off`；
   - 结尾用带超时的 `FRAME_DONE` 轮询替代官方的中断回调收尾
     （本工程无中断、无调度器），等帧搬完再断电，否则断电会丢数据。

5. `w2_dbg.h` 加 `W2_ST_LCD_PWROFF 45`。

`Makefile`：`ARM_CFLAGS` 增加 `-DW2_LCD_POWER_CYCLE`。

## 编译结果

```
make  通过，零告警零错误
text = 287268 B（原 262 KB，新增 power 循环逻辑）
bin  = build/w2_firmware.bin  (289648 B)
md5  = 02d4ba7db7764abe36ce70e6b9611e96
```

反汇编抽查确认：`w2_lcd_power_on@0x0801A1D8` / `w2_lcd_power_off@0x0801A1F4`
均已编入，`init` 收尾（`0x0801A552` 调 `power_off` 后打 `42` 标记）、
`set_backlight`/`flush`/`clear` 的包裹调用都在。

刷机用镜像已更新：`_tools/IoT_Flash_Tool/win/w2_app.bin`（md5 同上）。

## 风险与回退

- **最大风险**：`hal_display_dsi_deinit()` → `display_dsi_deinit()` 里有两处
  进 ULPS 后的**无超时死等**（`while DPHY_CTL_STATE!=0x80` /
  `while DPHY_ESC_STATE!=0x20`）。若 DSI 从未真正起波会永久卡住 → 看门狗复位。
  - 现象：开机后停在固定短周期复位（区别于旧版的 14.6/21.1s 节奏）。
  - 对策：Makefile 打开 `-DW2_LCD_POWER_OFF_SKIP_ULPS`，让 power_off 只关
    MTCMOS、不进 ULPS（寄存器随断电复位，效果等价）。
- **回退**：去掉 Makefile 里的 `-DW2_LCD_POWER_CYCLE` 即回到 v21 行为；
  屏幕如果仍黑，还有上一轮 §六 的「`0xA0480010` 对照实验」和「COM6 抓
  开机日志」两条路。
