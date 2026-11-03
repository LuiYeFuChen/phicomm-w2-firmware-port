/*
 * W2 表盘系统实现：状态管理 + 表盘注册/切换
 */
#include "w2_watchface.h"

/* 外部表盘实现（各表盘单独 .c 文件） */
extern const w2_watchface_t watchface_digital;
extern const w2_watchface_t watchface_sport;

static w2_watch_state_t g_state = {
    .hour = 12, .minute = 0, .second = 0,
    .day = 1, .month = 1, .year = 2026, .weekday = 1,
    .steps = 0, .heart_rate = 0, .battery = 100,
    .is_charging = false, .ble_connected = false,
};

static const w2_watchface_t *g_current = NULL;
static w2_watchface_id_t g_current_id = W2_WATCHFACE_DIGITAL;

const w2_watch_state_t *w2_watchface_get_state(void) { return &g_state; }

void w2_watchface_set_state(const w2_watch_state_t *s)
{
    if (s) g_state = *s;
    /* 状态变化时通知当前表盘刷新数据相关元素 */
    if (g_current && g_current->refresh) g_current->refresh();
}

const w2_watchface_t *w2_watchface_get(w2_watchface_id_t id)
{
    switch (id) {
        case W2_WATCHFACE_DIGITAL: return &watchface_digital;
        case W2_WATCHFACE_SPORT:   return &watchface_sport;
        default:                   return &watchface_digital;
    }
}

int w2_watchface_switch(w2_watchface_id_t id)
{
    /* id 是枚举（底层无符号），id < 0 恒为假会被 -Wtype-limits 报出来，
     * 所以统一转成无符号再比上界。 */
    if ((unsigned)id >= (unsigned)W2_WATCHFACE_COUNT) return -1;

    /* 卸载旧表盘 */
    if (g_current && g_current->deinit) g_current->deinit();

    g_current_id = id;
    g_current = w2_watchface_get(id);

    /* 挂载新表盘 */
    if (g_current->init) g_current->init();
    lv_scr_load(g_current->screen);

    return 0;
}

/* 每秒由系统 tick 调用 */
void w2_watchface_tick_1s(void)
{
    if (g_current && g_current->update) g_current->update();
}

/* 启动：加载默认表盘 */
void w2_watchface_init(void)
{
    g_current = w2_watchface_get(W2_WATCHFACE_DIGITAL);
    if (g_current->init) g_current->init();
    lv_scr_load(g_current->screen);
}
