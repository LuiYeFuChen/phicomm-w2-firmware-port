/*
 * W2 表盘系统实现：状态管理 + 表盘注册/切换
 */
#include "w2_watchface.h"

/* 外部表盘实现（各表盘单独 .c 文件） */
extern const w2_watchface_t watchface_analog;
extern const w2_watchface_t watchface_digital;
extern const w2_watchface_t watchface_sport;

static w2_watch_state_t g_state = {
    .hour = 12, .minute = 0, .second = 0,
    .day = 1, .month = 1, .year = 2026, .weekday = 1,
    .steps = 0, .heart_rate = 0,
    /* 电量初值是"未知"，不是 100。
     * 原来写 100 会制造一条假象链：初值 100% → 首采失败 → 掉到 0%，
     * 看起来像"开机满电、一秒后没电"。未知就该显示 "--%"。 */
    .battery = 0, .battery_valid = false,
    .is_charging = false, .ble_connected = false,
};

static const w2_watchface_t *g_current = NULL;
static w2_watchface_id_t g_current_id = W2_WATCHFACE_ANALOG;

/* ---- 切换时的 LVGL 堆快照 ----
 * LVGL 的堆是固定的 64KB（lv_conf.h 的 LV_MEM_SIZE）。每个表盘 init() 会建
 * 一整张 320x320 位图 dsc + 若干 label，如果 deinit() 漏删了谁，堆只减不增，
 * 切几次就耗尽 → 后面 lv_obj_create 返回 NULL → 界面直接空白且没有任何报错。
 *
 * 每次切换都取一次 lv_mem_monitor()，把结果留在下面几个变量里：
 *   · 调试器直接看 s_heap_free / s_switch_cnt 即可；
 *   · 开机自检报告（W2_BOOT_REPORT）的 word49/word50 也会落盘。
 *
 * 【为什么不用 printf 打日志】
 * 本工程唯一的输出通道是屏，port/linkit/w2_syscalls.c 的 _write 还是空实现
 * （注释里写着"真机上要接到串口才能看到"），所以 printf 出来在真机上**一个字
 * 都看不到**。与其链一串 printf 进去，不如把值留在变量里、顺手落到自检报告，
 * 这两种读法都不需要额外的运行时代码。 */
static volatile uint32_t s_heap_free;      /* 最近一次切换后的 LVGL 空闲堆（字节） */
static volatile uint8_t  s_heap_used_pct;  /* 最近一次切换后的堆占用率（%） */
static volatile uint32_t s_switch_cnt;     /* 累计切换次数（含首次加载后的切换） */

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
        case W2_WATCHFACE_ANALOG:  return &watchface_analog;
        case W2_WATCHFACE_DIGITAL: return &watchface_digital;
        case W2_WATCHFACE_SPORT:   return &watchface_sport;
        default:                   return &watchface_analog;
    }
}

int w2_watchface_switch(w2_watchface_id_t id)
{
    const w2_watchface_t *prev;

    /* id 是枚举（底层无符号），id < 0 恒为假会被 -Wtype-limits 报出来，
     * 所以统一转成无符号再比上界。 */
    if ((unsigned)id >= (unsigned)W2_WATCHFACE_COUNT) return -1;
    if (id == g_current_id) return 0;          /* 同一张，不必重建 */

    prev = g_current;

    /* 【顺序至关重要 —— 2026-11-08 真机实测踩过】
     *
     * 原来的顺序是「先 deinit 旧表盘 → 再 init 新表盘」，现象是：短按之后
     * 指针表盘整个冻住、画面不刷新。原因是各表盘的 init() 内部都会自己
     * lv_scr_load(scr)，而 deinit() 里 lv_obj_del(scr) 删掉的正是**当前活动
     * 屏幕**。从删掉到新屏幕 load 之间，LVGL 的 disp->act_scr 是悬空指针，
     * 主循环下一次 lv_timer_handler() 去刷新它就访问已释放内存 ——
     * 轻则画面冻住，重则 HardFault。
     *
     * 现在改成「先建新并 load（act_scr 立刻指向新屏幕）→ 再删旧的」，
     * 任何时刻 act_scr 都指向有效对象。代价是切换瞬间两张表盘同时存在，
     * 堆峰值略高；三张表盘的对象都不多（1 屏幕 + 少量 img/label）。 */
    g_current_id = id;
    g_current    = w2_watchface_get(id);
    if (g_current == NULL) {                   /* 不该发生，防御 */
        g_current    = prev;
        g_current_id = prev ? g_current_id : 0;
        return -1;
    }

    /* ① 先挂载新表盘（init 内部 lv_scr_load） */
    if (g_current->init) g_current->init();

    /* ② 再释放旧表盘 */
    if (prev && prev != g_current && prev->deinit) {
        prev->deinit();
    }

    /* 挂载新表盘。
     * 注意：不要在这里 lv_scr_load(g_current->screen) —— g_current 指向
     * const w2_watchface_t，.screen 字段永远是 NULL（各表盘真正的根对象是
     * 文件内静态变量），lv_scr_load(NULL) 会直接让 LVGL 解引用空指针。
     * 根对象的加载由各表盘 init() 自己完成；这里只在它确实填了才兜底。 */
    if (g_current->init) g_current->init();
    if (g_current->screen) lv_scr_load(g_current->screen);

    /* 每次切换取一次 LVGL 堆快照（见文件头 s_heap_free 的说明）。
     * 判读：反复切换，free_size 应该基本回到同一个值；持续下降就是泄漏。
     *
     * 【为什么仿真构建里不取】port/sim/lvgl/lvgl.h 是给 PC 仿真用的 LVGL
     * stub，里面没有内存管理器（连 lv_mem_monitor_t / lv_mem_monitor() 都
     * 没有）。仿真构建只需要跑通应用逻辑，堆快照没有意义，所以这里不引入
     * 这个编译期依赖，免得让 sim 又多一处 build break。 */
#ifndef W2_SIM
    {
        lv_mem_monitor_t mon;

        lv_mem_monitor(&mon);
        s_heap_free     = mon.free_size;
        s_heap_used_pct = mon.used_pct;
    }
#endif
    s_switch_cnt++;

    return 0;
}

/* 短按电源键的动作：切到下一张表盘（循环）。
 * 用 (cur + 1) % COUNT 而不是取"下一个存在的表盘"，是因为三张表盘都编进了
 * 固件（analog / digital / sport），没有可选缺失的情况。 */
void w2_watchface_next(void)
{
    w2_watchface_id_t next =
        (w2_watchface_id_t)(((unsigned)g_current_id + 1u) %
                            (unsigned)W2_WATCHFACE_COUNT);

    (void)w2_watchface_switch(next);
}

w2_watchface_id_t w2_watchface_current(void)
{
    return g_current_id;
}

uint32_t w2_watchface_heap_free(void)
{
    return s_heap_free;
}

uint8_t w2_watchface_heap_used_pct(void)
{
    return s_heap_used_pct;
}

uint32_t w2_watchface_switch_count(void)
{
    return s_switch_cnt;
}

/* 每秒由系统 tick 调用 */
void w2_watchface_tick_1s(void)
{
    if (g_current && g_current->update) g_current->update();
}

/* 启动：加载默认表盘 */
void w2_watchface_init(void)
{
    g_current_id = W2_WATCHFACE_ANALOG;          /* 与下面取的默认表盘保持一致 */
    g_current = w2_watchface_get(W2_WATCHFACE_ANALOG);
    if (g_current->init) g_current->init();     /* init() 内部自己 lv_scr_load(scr) */
}
