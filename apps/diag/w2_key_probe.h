/*
 * 电源键引脚探测（诊断界面）
 *
 * 为什么需要它：官方资料里没有"电源键接在哪个 GPIO"这一条，代码里
 * `w2_gpio_read()` 一直假设是 GPIO_0，但从未验证过。与其继续猜，不如
 * 把候选引脚的电平实时画到屏幕上——按一下键，哪个方块变色、哪个
 * 计数 +1，一眼就看出来。
 *
 * 候选来自官方引脚表里那 4 个纯输入脚：
 *   GPIO_0  EINT0  输入 上拉      ← 按键最典型的形态（上拉 + 按下拉低）
 *   GPIO_11 EINT9  输入 无上下拉
 *   GPIO_12 EINT10 输入 无上下拉
 *   GPIO_15 EINT13 输入 无上下拉
 *
 * 判读：
 *   按下时某个方块由绿变暗、计数 +1  → 该脚就是电源键（低有效）
 *   按下时由暗变绿、计数 +1          → 该脚是电源键（高有效）
 *   四个都不动                       → 键不在 GPIO 上，走 PMU/键盘矩阵那条路
 */
#ifndef W2_KEY_PROBE_H
#define W2_KEY_PROBE_H

#ifdef __cplusplus
extern "C" {
#endif

void w2_key_probe_init(void);
void w2_key_probe_tick(void);

#ifdef __cplusplus
}
#endif

#endif /* W2_KEY_PROBE_H */
