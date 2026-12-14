#ifndef W2_TOUCH_IT7258_H
#define W2_TOUCH_IT7258_H

#include <stdint.h>
#include <stdbool.h>
#include "w2_hal.h"   /* w2_touch_point_t */

/* 探测两条 I2C 总线上是否有 IT7258(0x46)。返回 true=至少一条应答。 */
bool     w2_touch_it7258_init(void);

/* polling 取一帧坐标（同步 I2C，不依赖 EINT/任务）。
 * 返回 true=有触点，false=无触点或读失败。 */
bool     w2_touch_it7258_poll(w2_touch_point_t *pt);

/* 取主循环刷新后的缓存点（供 LVGL read_cb 用，避免回调里做 I2C）。 */
bool     w2_touch_it7258_cached(w2_touch_point_t *pt);

/* 诊断：探测到的总线号（0/2；0xFF=未找到）、探测/读成功/失败计数 */
uint8_t  w2_touch_it7258_bus(void);
uint32_t w2_touch_it7258_probe_count(void);
uint32_t w2_touch_it7258_read_count(void);
uint32_t w2_touch_it7258_fail_count(void);

#endif /* W2_TOUCH_IT7258_H */
