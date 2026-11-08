/*
 * 数字表盘对外接口
 *
 * 表盘内部维护着 8 张原厂 .ob 表盘（见 w2_faces.c），这里只暴露一个
 * "切到下一张"，给按键/手势当动作目标用。
 */
#ifndef WATCHFACE_DIGITAL_H
#define WATCHFACE_DIGITAL_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 切换到下一张官方表盘（循环）。表盘未初始化时安全返回。 */
void w2_digital_face_next(void);

/* 当前是第几张（从 0 起），未初始化返回 -1 */
int  w2_digital_face_index(void);

#ifdef __cplusplus
}
#endif

#endif /* WATCHFACE_DIGITAL_H */
