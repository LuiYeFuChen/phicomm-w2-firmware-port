/*
 * 官方指针资源（LVGL TRUE_COLOR_ALPHA）
 *
 * 原厂 sao 表盘的指针是**三张独立的竖直朝上图**，不是每角度一张切图：
 *     panel 2 (a1_1)：时针 20x96、分针 20x138、秒针 8x152
 *     panel 3 (a1)  ：时针 20x97、分针 20x130、秒针 8x137
 *     ...
 * 而 wpanel/<id>.txt 里 SimulationClock_HandHourLocation 之类给出的
 * 并不是"贴图坐标"，而是**图内的旋转轴心**（pivot）——把这几个数代进去
 * 正好落在指针尾部那个圆环中心上，实测三根针全部吻合。
 *
 * 所以渲染方式是：把图内 pivot 对齐屏幕中心，然后按角度旋转。
 */
#ifndef W2_HANDS_H
#define W2_HANDS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *         name;
    uint16_t             w;
    uint16_t             h;
    const unsigned char *px;   /* [color_lo][color_hi][alpha] 每像素 3 字节 */
} w2_hand_asset_t;

extern const w2_hand_asset_t w2_hands[];
extern const unsigned int    w2_hand_count;

/* 按名字取指针资源；找不到返回 NULL。 */
const w2_hand_asset_t *w2_hand_get(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* W2_HANDS_H */
