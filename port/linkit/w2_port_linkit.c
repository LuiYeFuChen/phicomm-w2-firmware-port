/*
 * linkit_sdk 移植桥接层
 *
 * 这是整个工程里唯一 include linkit_sdk 头文件的地方。
 * 上层通过 hal/w2_hal.h 调用，这里把 SDK 的 hal_gpio/hal_i2c/hal_pmu
 * 等接口桥接成 W2 的统一接口。
 *
 * 注意：本文件需要真实的 linkit_sdk 源码才能编译，头文件路径由
 * Makefile 的 SDK_PATH 决定。当前作为移植对照骨架提供。
 */
#include "w2_hal.h"

/* linkit_sdk 头文件（需 SDK_PATH 提供） */
#include "hal_gpio.h"
#include "hal_i2c_master.h"
#include "hal_pmu.h"
#include "hal_rtc.h"          /* RTC：掉电走时 */
#include "hal_pmu_wrap_interface.h"     /* pmu_get_register_value */
#include "hal_mt2523_pmu_platform.h"    /* PMU_PWRKEY_VAL_ADDR/MASK/SHIFT */
#include "hal_display_dsi.h"
#include "hal_gpt.h"
#include "hal_gpt_internal.h"
#include "hal_charger.h"      /* hal_charger_meter_*：真电量（AUXADC 电压） */
#include "hal_keypad.h"       /* hal_keypad_powerkey_init：电源键（PMU PWRKEY） */
#include "hal_sleep_manager.h"/* hal_sleep_manager_init / enter_power_off_mode */
#include "hal_wdt.h"          /* hal_wdt_feed(HAL_WDT_FEED_MAGIC)：位 bang 扫描须周期喂狗 */
#include <stdio.h>            /* printf：开机 I2C 普查结果走 CDC 出来 */
#include "w2_lcd.h"
#include "w2_dbg.h"                   /* w2_dbg_feed：关机前后喂狗 */
#include "w2_pinmap.h"                /* 官方引脚表（tools/gen_pinmap.py 生成） */
#include "w2_touch_it7258.h"          /* IT7258 触摸：裸机 polling 驱动 */
#include "hal_display_pwm.h"          /* 背光 A/B 对照：DISP_PWM 占空比 */
/* 本 SDK 是 FreeRTOS 版，没有 mtk_os.h（那是旧版 LinkIt ONE/7687 的 OS 抽象）。
 * 系统节拍直接用 FreeRTOS 的 tick API。 */
#include "FreeRTOS.h"
#include "task.h"

#include <string.h>                   /* memcpy（I2C 组合写用） */
#include "lvgl/lvgl.h"                /* lv_color_t 等类型 */
#include "apps/audio/w2_audio.h"      /* w2_audio_sink_t / w2_audio_init */

/* 由同目录其它桥接文件提供 */
extern void w2_gnss_port_init(void);
extern const w2_audio_sink_t *w2_audio_port_sink(void);

/* ============ GPIO ============ */
static w2_gpio_isr_cb_t g_gpio_cb = NULL;
static uint32_t g_pin_applied = 0;

/*
 * 整板引脚初始化。
 *
 * 为什么要把 49 个脚全配一遍：官方固件 boot 时会跑 bsp_ept_gpio_setting_init()，
 * 那是 Easy Pinmux Tool 生成的一整张引脚表，上电后一次性把每个脚复位到板级
 * 需要的状态。这个函数从来没有被编进本固件，等于我们启动时所有引脚都停在
 * 芯片复位默认值（几乎全是"纯 GPIO、输入、无上下拉"）——外设的信号根本没
 * 接到焊盘上。I2C 扫不到任何器件就是这个原因：I2C0 的 SCL/SDA 在 pin36/37，
 * 官方把它们复用成 SCL0/SDA0(mode 1)，而我们一直是 mode 0。
 *
 * 表来自官方固件运行态的 AT+EGPIO=GPIO_GET 实测（见 docs/官方引脚表.md），
 * 由 tools/gen_pinmap.py 生成 hal/drivers/w2_pinmap.h。
 *
 * 配置顺序：复用功能 → 输出电平 → 上下拉 → 方向。
 * 先写电平再切输出，避免切换瞬间对外给一个错误电平（背光 EN、各路电源使能
 * 都在这张表里，顺序错了会闪一下甚至拉垮供电）。
 */
static const w2_pin_cfg_t *pin_lookup(uint8_t pin)
{
    uint32_t i;

    for (i = 0; i < W2_PIN_COUNT; i++) {
        if (w2_pinmap[i].pin == pin) {
            return &w2_pinmap[i];
        }
    }
    return NULL;
}

/*
 * 直接写 GPIO 的输入缓冲/施密特触发使能位。
 *
 * 为什么必须自己写：hal_gpio_get_input() 只读 DIN 寄存器，它不会帮你打开
 * 输入缓冲。IES=0 时 DIN 恒为 0——不管引脚上实际是高还是低。SDK 里只有
 * hal_gpio_clear_high_impedance() 会置这个位（顺带把上下拉设成下拉，不能借用）。
 *
 * 寄存器偏移来自 mt2523.h 的 GPIO_REGISTER_T：
 *   IES: 0x900 + 0x10*(pin/32)，SET 在 +0x04，CLR 在 +0x08
 *   SMT: 0x600 同构
 * 这就是之前"读出来永远是低"的根因，也顺带说明按键/TE 这类输入一直读不准。
 */
static void gpio_pad_input_enable(uint8_t pin, bool en)
{
    volatile uint32_t *ies = (volatile uint32_t *)(0xA2020000u + 0x900u
                                                   + 0x10u * (uint32_t)(pin / 32u));
    volatile uint32_t *smt = (volatile uint32_t *)(0xA2020000u + 0x600u
                                                   + 0x10u * (uint32_t)(pin / 32u));
    uint32_t bit = 1u << (uint32_t)(pin % 32u);

    if (en) {
        ies[1] = bit;      /* SET */
        smt[1] = bit;      /* 施密特触发：数字输入抗噪，读电平更稳 */
    } else {
        ies[2] = bit;      /* CLR */
        smt[2] = bit;
    }
}

/* 把表里某个脚的配置真正写进芯片。 */
static void pin_apply(const w2_pin_cfg_t *p)
{
    hal_gpio_pin_t pin = (hal_gpio_pin_t)p->pin;

    if (hal_pinmux_set_function(pin, p->mode) != HAL_PINMUX_STATUS_OK) {
        return;
    }

    /* 先写电平再切输出，避免切换瞬间对外给一个错误电平（背光 EN、各路电源
     * 使能都在这张表里，顺序错了会闪一下甚至拉垮供电）。 */
    if (p->dir == 1u) {
        (void)hal_gpio_set_output(pin, p->out ? HAL_GPIO_DATA_HIGH
                                              : HAL_GPIO_DATA_LOW);
    }

    /* pin 0/1/2/3/10 只有一组上下拉电阻，走 PULLEN+PULLSEL；
     * 其余走 PUPD+R0+R1。SDK 里这两组 API 互斥，判断错会直接返回错误。 */
    if (p->pin == 0u || p->pin == 1u || p->pin == 2u ||
        p->pin == 3u || p->pin == 10u) {
        if (p->pupd == 0u) {
            (void)hal_gpio_disable_pull(pin);
        } else if (p->r0 != 0u) {
            (void)hal_gpio_pull_up(pin);
        } else {
            (void)hal_gpio_pull_down(pin);
        }
    } else {
        (void)hal_gpio_set_pupd_register(pin, p->pupd, p->r0, p->r1);
    }

    (void)hal_gpio_set_direction(pin, p->dir ? HAL_GPIO_DIRECTION_OUTPUT
                                             : HAL_GPIO_DIRECTION_INPUT);

    /* 输入缓冲：纯 GPIO 输出脚关掉（省电、也避免多余漏电），
     * 其余一律打开——包括复用成外设的脚（I2C/SPI/UART 的输入通路同样要过
     * 这个缓冲，关着的话控制器收到的一直是 0）。 */
    gpio_pad_input_enable(p->pin, !(p->mode == 0u && p->dir == 1u));
}

void w2_gpio_init(void)
{
    uint32_t i;
    uint32_t n = 0;

    for (i = 0; i < W2_PIN_COUNT; i++) {
        pin_apply(&w2_pinmap[i]);
        n++;
    }
    g_pin_applied = n;
}

uint32_t w2_gpio_applied_count(void)
{
    return g_pin_applied;
}

void w2_gpio_write(w2_gpio_id_t id, bool high)
{
    (void)id;
    hal_gpio_set_output(HAL_GPIO_0, high ? HAL_GPIO_DATA_HIGH : HAL_GPIO_DATA_LOW);
}

bool w2_gpio_read(w2_gpio_id_t id)
{
    hal_gpio_data_t data = HAL_GPIO_DATA_LOW;
    (void)id;
    /* SDK 版：hal_gpio_get_input() 是 (pin, &data) 两参数、返回状态码 */
    if (hal_gpio_get_input(HAL_GPIO_0, &data) != HAL_GPIO_STATUS_OK)
        return false;
    return data == HAL_GPIO_DATA_HIGH;
}

bool w2_gpio_pin_read(uint8_t pin, bool *ok)
{
    hal_gpio_data_t data = HAL_GPIO_DATA_LOW;

    if (pin >= (uint8_t)HAL_GPIO_MAX ||
        hal_gpio_get_input((hal_gpio_pin_t)pin, &data) != HAL_GPIO_STATUS_OK) {
        if (ok) {
            *ok = false;
        }
        return false;
    }
    if (ok) {
        *ok = true;
    }
    return data == HAL_GPIO_DATA_HIGH;
}

void w2_gpio_set_callback(w2_gpio_isr_cb_t cb)
{
    g_gpio_cb = cb;
}

/*
 * PMU 硬件电源键
 *
 * 依据（都在 SDK 源码里，不是猜的）：
 *   hal_keypad.h            HAL_KEYPAD_KEY_PMU_LONG_PRESS = 4  "PMU hardware powerkey"
 *   hal_keypad_powerkey_internal.c  powerkey_get_pressed_state():
 *       current_state = pmu_get_register_value(PMU_PWRKEY_VAL_ADDR,
 *                                              PMU_PWRKEY_VAL_MASK,
 *                                              PMU_PWRKEY_VAL_SHIFT);
 *       return (current_state == 0);        // 0 = 按下，低有效
 *   hal_mt2523_pmu_platform.h
 *       PMU_PWRKEY_VAL_ADDR = PMU_PSSTS2 (PMU_REG_BASE + 0x34)，MASK 0x1，SHIFT 4
 *
 * 所以这个键不进 GPIO 引脚矩阵，扫 49 个脚永远扫不到它。
 */
/* ---- 电源键（PMU PWRKEY）中断状态 ----
 *
 * 2026-11-08 真机实测：只调 hal_keypad_powerkey_init(DEVICE_KEY_NONE) 不够。
 * 那样虽然让 PMU 不再吞长按（PKEY_LPEN=0、PWRHOLD=1 都生效了），但
 * PMU_PSSTS2 的 PWRKEY 位依然读不出按下状态，读回报告 word50(switch_cnt)=0
 * 证明 on_power_key() 一次都没被调用过。
 *
 * 所以改走 SDK 官方的中断通路：init 时传一个真实键值（不是 DEVICE_KEY_NONE，
 * 否则 has_initilized 保持 false，注册回调会直接返回 ERROR），
 * 再注册回调，在 ISR 里把事件取空并记录状态。
 * w2_key_power_pressed() 优先读这个状态，读不到再退回寄存器轮询。
 */
static bool              s_pwrkey_ok;        /* init + 注册回调都成功 */
static volatile uint8_t  s_pwrkey_down;      /* 1=按住 0=松开（瞬时状态） */
static volatile uint32_t s_pwrkey_events;    /* 累计事件数（诊断用） */

/* ---- 事件锁存 ----
 *
 * 【为什么必须锁存】真机实测：主循环一帧 993ms（flush 太慢），而一次按键
 * 的按下→松开只有 200~300ms。如果 w2_key_power_pressed() 只返回"当前瞬时
 * 状态"，那么按下和松开都发生在两次轮询之间，轮询时看到的永远是"已松开"
 * —— 事件被整个吞掉。读回报告可证：word53(事件数)=3 说明中断收到了 3 次
 * 按键，但 word50(切换次数)=0、word54(表盘id)=0，说明按钮层一次都没看到。
 *
 * 所以中断里把"按下""松开"各锁存一份；按钮层每 poll 一次消费一个，
 * 即使主循环再慢也不会丢事件，只是延迟变大。
 */
static volatile uint8_t  s_press_latched;    /* 有未消费的"按下" */
static volatile uint8_t  s_release_latched;  /* 有未消费的"松开" */
static uint8_t           s_reported_down;    /* 上次报告给按钮层的状态 */

/* ISR 上下文：只取事件、只写 volatile 变量，不做任何耗时操作。 */
static void w2_pwrkey_cb(void *user_data)
{
    hal_keypad_powerkey_event_t ev;

    (void)user_data;
    /* 把缓冲区取空，避免事件堆积（按住不放会不断产生 REPEAT） */
    while (hal_keypad_powerkey_get_key(&ev) == HAL_KEYPAD_STATUS_OK) {
        s_pwrkey_events++;
        if (ev.state == HAL_KEYPAD_KEY_PRESS) {
            s_pwrkey_down    = 1u;
            s_press_latched  = 1u;
            s_release_latched = 0u;   /* 新一轮按下，作废上轮未消费的松开 */
        } else if (ev.state == HAL_KEYPAD_KEY_RELEASE) {
            s_pwrkey_down    = 0u;
            s_release_latched = 1u;
        }
        /* REPEAT / LONG_PRESS / PMU_LONG_PRESS 不改锁存：
         * 松手时一定会来 RELEASE，由它收尾。 */
    }
}

bool w2_key_power_pressed(uint8_t *raw)
{
    /* ① 中断路径：按事件锁存消费，而不是读瞬时状态。
     *    返回语义保持"当前是否处于按下"（0=按下 的 raw 约定也不变）。 */
    if (s_pwrkey_ok) {
        /* 有待消费的"按下" → 报按下，并清锁存 */
        if (s_press_latched) {
            s_press_latched = 0u;
            s_reported_down = 1u;
        }
        /* 已经报过按下，且中断里看到了松开 → 报松开 */
        else if (s_reported_down && s_release_latched) {
            s_release_latched = 0u;
            s_reported_down   = 0u;
        }

        if (raw) {
            *raw = s_reported_down ? 0u : 1u;
        }
        return s_reported_down != 0u;
    }

    /* ② 兜底：原来的 PSSTS2 轮询（实测可能恒为"未按下"，但保留无害） */
    unsigned char v = pmu_get_register_value(PMU_PWRKEY_VAL_ADDR,
                                             PMU_PWRKEY_VAL_MASK,
                                             PMU_PWRKEY_VAL_SHIFT);

    if (raw) {
        *raw = (uint8_t)v;
    }
    return v == 0u;
}

/* 诊断用：按键事件累计数（写进自检报告，判断"事件到底有没有来"） */
uint32_t w2_pwrkey_event_count(void)
{
    return s_pwrkey_events;
}

/* ============ I2C ============ */
/* SDK 的 hal_i2c_master_init() 收的是 hal_i2c_config_t 结构体指针，
 * 速率枚举叫 HAL_I2C_FREQUENCY_400K（不是 HAL_I2C_SPEED_400K）。 */
static hal_i2c_config_t g_i2c_cfg = {
    .frequency = HAL_I2C_FREQUENCY_400K,
};

/* 官方引脚表里只有两条 I2C 被复用到焊盘上：
 *   I2C0 -> pin36(SCL0) / pin37(SDA0)
 *   I2C2 -> pin19(SCL2) / pin20(SDA2)
 * I2C1 的候选脚（36/37/38/39/41/43）在官方表里全被别的功能占了，
 * 也就是说 I2C1 根本没有引出——对它发命令等于对着空气打拍子。
 *
 * 更麻烦的是 SDK 的 hal_i2c_master_send_polling() 里那句
 *     while (0 == I2C_QUERY_TRANSACTION_FINISH_STATUS(port)) {}
 * 是**死循环**：总线上没有上拉、SCL 拉不起来时它会永远卡在那里
 * （I2C_ENABLE_POLLING_TIMEOUT 那套分支也只打印不断出）。
 * 所以探总线之前必须先确认两条线是"松着的高电平"，否则整个固件就停在这一步。
 */
#define W2_I2C_BUS_MAX   3u
#define W2_I2C_NO_PIN    0xFFu

typedef struct {
    uint8_t scl;
    uint8_t sda;
} w2_i2c_pins_t;

static const w2_i2c_pins_t g_i2c_pins[W2_I2C_BUS_MAX] = {
    { 36u, 37u },          /* I2C0 */
    { W2_I2C_NO_PIN, W2_I2C_NO_PIN },   /* I2C1：未引出 */
    { 19u, 20u },          /* I2C2 */
};

static hal_i2c_port_t g_i2c_bus    = HAL_I2C_MASTER_0;
static uint32_t       g_i2c_bus_ok = 0;   /* bit n = 总线 n init 成功 */
static uint32_t       g_i2c_bus_up = 0;   /* bit n = 总线 n 两条线都空闲为高 */

/* 传感器候选地址：BMI160(0x69) / YAS533(0x2E) / MT2511(0x36)
 * 外加几个常见地址，尽量把"这条总线到底有没有东西"问清楚。 */
static const uint8_t g_i2c_probe_addr[] = {
    0x69u, 0x68u, 0x2Eu, 0x36u, 0x38u, 0x3Cu, 0x1Du, 0x0Eu
};

static bool i2c_read_reg_bus(hal_i2c_port_t bus, uint8_t addr,
                             uint8_t reg, uint8_t *val)
{
    if (hal_i2c_master_send_polling(bus, addr, &reg, 1) != HAL_I2C_STATUS_OK) {
        return false;
    }
    return hal_i2c_master_receive_polling(bus, addr, val, 1) == HAL_I2C_STATUS_OK;
}

/*
 * 总线空闲检查：把 SCL/SDA 临时切成 GPIO 输入 + 内部上拉，读一次电平。
 * 两条都是高 = 有上拉、没有器件把线拉住 → 可以安全地发命令。
 * 任一条是低 = 没上拉或被拉住 → 一旦发命令就会卡死在 HAL 的死循环里。
 * 读完把这两个脚恢复成官方表里的状态（复用回 I2C）。
 */
static bool i2c_bus_lines_free(uint8_t bus)
{
    const w2_i2c_pins_t *p = &g_i2c_pins[bus];
    hal_gpio_data_t scl = HAL_GPIO_DATA_LOW;
    hal_gpio_data_t sda = HAL_GPIO_DATA_LOW;
    uint32_t i;

    if (p->scl == W2_I2C_NO_PIN) {
        return false;
    }

    hal_pinmux_set_function((hal_gpio_pin_t)p->scl, 0);
    hal_pinmux_set_function((hal_gpio_pin_t)p->sda, 0);
    hal_gpio_set_direction((hal_gpio_pin_t)p->scl, HAL_GPIO_DIRECTION_INPUT);
    hal_gpio_set_direction((hal_gpio_pin_t)p->sda, HAL_GPIO_DIRECTION_INPUT);
    gpio_pad_input_enable(p->scl, true);
    gpio_pad_input_enable(p->sda, true);
    /* 不开内部上下拉：靠板上外部上拉判断线是不是空闲高 */
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl, 0u, 0u, 0u);
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda, 0u, 0u, 0u);

    /* 内部上拉很弱（几十 kΩ），总线电容又大，切过去的那一瞬间两条线还是低。
     * 第一版没等就采样，结果两条线全判成"低"、把后面整段扫描都跳过了
     * ——实际总线上 0x2E/0x36 都能正常应答。所以这里给足建立时间并重复采样。 */
    for (i = 0; i < 8u; i++) {
        hal_gpt_delay_us(200);
        hal_gpio_get_input((hal_gpio_pin_t)p->scl, &scl);
        hal_gpio_get_input((hal_gpio_pin_t)p->sda, &sda);
        if (scl == HAL_GPIO_DATA_HIGH && sda == HAL_GPIO_DATA_HIGH) {
            break;
        }
    }

    /* 恢复成官方表里的状态 */
    {
        const w2_pin_cfg_t *c = pin_lookup(p->scl);
        if (c) { pin_apply(c); }
        c = pin_lookup(p->sda);
        if (c) { pin_apply(c); }
    }

    return (scl == HAL_GPIO_DATA_HIGH) && (sda == HAL_GPIO_DATA_HIGH);
}

/* ---- 软件 I2C：只为「这个地址到底有没有器件」服务 ----
 *
 * 为什么必须自己撸时序：SDK 的 hal_i2c_master.c 里**完全没有 ACK 检查**，
 * NACK 也返回 HAL_I2C_STATUS_OK。于是"读成功"根本不能证明器件存在——
 * 实测把 0x08..0x77 全扫一遍会报 112/112 全部命中，读回的全是 0x00。
 *
 * 这里用 GPIO 模拟开漏：拉低 = 输出低电平；释放 = 切成输入（靠上拉回高）。
 * 第 9 个时钟采样 SDA，低电平就是真 ACK。这个判据是独立于 HAL 的。
 */
static void bb_delay(void)
{
    /* 5us（100kHz）太快：弱上拉 + 总线电容下线还没爬到高电平就采样，
     * 会把没器件的总线误判出一串假 ACK（实测 0x08..0x1A 连续 19 个）。
     * 放慢到约 20kHz 换取可靠电平建立。 */
    hal_gpt_delay_us(25);
}

static void bb_low(uint8_t pin)
{
    hal_gpio_set_output((hal_gpio_pin_t)pin, HAL_GPIO_DATA_LOW);
    hal_gpio_set_direction((hal_gpio_pin_t)pin, HAL_GPIO_DIRECTION_OUTPUT);
}

static void bb_release(uint8_t pin)
{
    hal_gpio_set_direction((hal_gpio_pin_t)pin, HAL_GPIO_DIRECTION_INPUT);
}

static bool bb_read(uint8_t pin)
{
    hal_gpio_data_t d = HAL_GPIO_DATA_LOW;

    hal_gpio_get_input((hal_gpio_pin_t)pin, &d);
    return d == HAL_GPIO_DATA_HIGH;
}

static void bb_start(uint8_t scl, uint8_t sda)
{
    bb_release(sda);
    bb_release(scl);
    bb_delay();
    bb_low(sda);
    bb_delay();
    bb_low(scl);
    bb_delay();
}

static void bb_stop(uint8_t scl, uint8_t sda)
{
    bb_low(sda);
    bb_delay();
    bb_release(scl);
    bb_delay();
    bb_release(sda);
    bb_delay();
}

/* 发一个字节，返回从机是否 ACK（第 9 个时钟 SDA 被拉低） */
static bool bb_write_byte(uint8_t scl, uint8_t sda, uint8_t byte)
{
    int i;
    bool ack;

    for (i = 7; i >= 0; i--) {
        if (byte & (1u << i)) {
            bb_release(sda);
        } else {
            bb_low(sda);
        }
        bb_delay();
        bb_release(scl);
        bb_delay();
        bb_low(scl);
        bb_delay();
    }

    /* 第 9 个时钟：释放 SDA，由从机决定 */
    bb_release(sda);
    bb_delay();
    bb_release(scl);
    bb_delay();
    ack = !bb_read(sda);
    bb_low(scl);
    bb_delay();

    return ack;
}

/* 探测一个 7 位地址（写方向）。探完一定补 STOP，别把总线留在半截。 */
static bool bb_probe_addr(uint8_t scl, uint8_t sda, uint8_t addr7)
{
    bool ack;

    bb_start(scl, sda);
    ack = bb_write_byte(scl, sda, (uint8_t)(addr7 << 1));
    bb_stop(scl, sda);
    return ack;
}

/* 焊盘驱动测试：把 SCL/SDA 先后当推挽输出推高再读回。
 *   推得高（h=1）→ 线只是缺上拉/时序问题；
 *   推不高（h=0）→ 被器件或短路**硬钳死**（典型：传感器没供电，
 *   IO 口经 ESD 二极管把总线钳到 VDD+0.7V 以下）。
 * 测完恢复官方表状态。结果存 s_pad_str 供 SENS? 查询。 */
static char s_pad_str[W2_I2C_BUS_MAX][48];

const char *w2_i2c_pad_str(uint8_t bus)
{
    if (bus >= W2_I2C_BUS_MAX) return "";
    return s_pad_str[bus];
}

void w2_i2c_pad_drive_test(uint8_t bus)
{
    const w2_i2c_pins_t *p;
    const w2_pin_cfg_t *c;
    hal_gpio_data_t v = HAL_GPIO_DATA_LOW;
    int scl_h, sda_h;

    if (bus >= W2_I2C_BUS_MAX) {
        return;
    }
    p = &g_i2c_pins[bus];
    if (p->scl == W2_I2C_NO_PIN) {
        return;
    }

    /* SCL 推高 */
    hal_pinmux_set_function((hal_gpio_pin_t)p->scl, 0);
    gpio_pad_input_enable(p->scl, true);
    hal_gpio_set_direction((hal_gpio_pin_t)p->scl, HAL_GPIO_DIRECTION_OUTPUT);
    hal_gpio_set_output((hal_gpio_pin_t)p->scl, HAL_GPIO_DATA_HIGH);
    hal_gpt_delay_us(500);
    hal_gpio_get_input((hal_gpio_pin_t)p->scl, &v);
    scl_h = (v == HAL_GPIO_DATA_HIGH) ? 1 : 0;

    /* SDA 推高 */
    hal_pinmux_set_function((hal_gpio_pin_t)p->sda, 0);
    gpio_pad_input_enable(p->sda, true);
    hal_gpio_set_direction((hal_gpio_pin_t)p->sda, HAL_GPIO_DIRECTION_OUTPUT);
    hal_gpio_set_output((hal_gpio_pin_t)p->sda, HAL_GPIO_DATA_HIGH);
    hal_gpt_delay_us(500);
    hal_gpio_get_input((hal_gpio_pin_t)p->sda, &v);
    sda_h = (v == HAL_GPIO_DATA_HIGH) ? 1 : 0;

    printf("[i2c] pad bus%u scl_h=%d sda_h=%d\r\n", (unsigned)bus, scl_h, sda_h);
    snprintf(s_pad_str[bus], sizeof(s_pad_str[0]),
             " scl_h=%d sda_h=%d", scl_h, sda_h);

    c = pin_lookup(p->scl);
    if (c) { pin_apply(c); }
    c = pin_lookup(p->sda);
    if (c) { pin_apply(c); }
}

/* 进入/退出软件时序模式：把两个脚切成 GPIO + 内部上拉，退出时恢复官方表状态 */
static void bb_begin(uint8_t bus)
{
    const w2_i2c_pins_t *p = &g_i2c_pins[bus];

    hal_pinmux_set_function((hal_gpio_pin_t)p->scl, 0);
    hal_pinmux_set_function((hal_gpio_pin_t)p->sda, 0);
    /* 关键：不打开输入缓冲，读 SDA 永远是 0，会把所有地址都判成 "ACK" */
    gpio_pad_input_enable(p->scl, true);
    gpio_pad_input_enable(p->sda, true);
    /* 内部上下拉一律关掉（与官方表一致：36/37、19/20 的 pull 位都是 000）。
     * 【实验结论 2026-11-09】(1,1,1) 与 (0,0,0) 两种配置下位 bang 普查结果
     * 完全相同（两条总线都只命中 0x08..0x1A 一段假 ACK，之后全 NACK）——
     * 说明 GPIO 模式下的内部上拉帮不上忙，慢爬升来自板级上拉缺失/极弱，
     * 或者传感器电源根本没开。传感器探测下一步要走硬件 I2C 控制器路线
     * （官方就是 mode 4 控制器 + 控制器读），或者查 W2 原理图找传感器
     * LDO 使能脚。 */
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl, 0u, 0u, 0u);
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda, 0u, 0u, 0u);
    bb_release(p->scl);
    bb_release(p->sda);

    /* 总线恢复：先前任何一次半截事务可能把 SDA 卡在低电平（器件还在等
     * 时钟）。给 SCL 打 9 个脉冲 + STOP，让从机释放 SDA；之后等外部上拉
     * 把两条线真正拉高（内部上拉不可用，见上）。
     * 实测：bb_begin 只等 10us 就开扫，总线没建立起电平，
     * 头一串地址全是假 ACK——这就是普查结果 0x08..0x1A 的来源。 */
    {
        uint8_t i;
        for (i = 0; i < 9u; i++) {
            bb_low(p->scl);
            bb_delay();
            bb_release(p->scl);
            bb_delay();
            if (bb_read(p->sda)) {
                break;      /* SDA 释放了，不再需要恢复 */
            }
        }
        /* STOP：SDA 低时 SCL 拉高，再释放 SDA */
        bb_low(p->sda);
        bb_delay();
        bb_release(p->scl);
        bb_delay();
        bb_release(p->sda);
    }
    /* 电平建立：等足 1ms，避免采样到还没爬完的上升沿 */
    hal_gpt_delay_us(1000);
    hal_gpt_delay_us(1000);
}

static void bb_end(uint8_t bus)
{
    const w2_i2c_pins_t *p = &g_i2c_pins[bus];
    const w2_pin_cfg_t *c;

    c = pin_lookup(p->scl);
    if (c) { pin_apply(c); }
    c = pin_lookup(p->sda);
    if (c) { pin_apply(c); }
}

/* 用软件时序问一个地址：真的 ACK 才算在 */
bool w2_i2c_ping_on(uint8_t bus, uint8_t addr7)
{
    bool ack;

    if (bus >= W2_I2C_BUS_MAX || g_i2c_pins[bus].scl == W2_I2C_NO_PIN) {
        return false;
    }
    bb_begin(bus);
    ack = bb_probe_addr(g_i2c_pins[bus].scl, g_i2c_pins[bus].sda, addr7);
    bb_end(bus);
    return ack;
}

bool w2_i2c_ping(uint8_t addr7)
{
    return w2_i2c_ping_on((uint8_t)g_i2c_bus, addr7);
}

/*
 * 用软件时序扫一条总线。返回真 ACK 的地址个数，bitmap 里存位图。
 * 扫完把两个脚恢复成官方表里的状态（复用回 I2C 控制器）。
 */
uint32_t w2_i2c_bb_scan(uint8_t bus, uint32_t *bitmap, uint8_t bm_words)
{
    const w2_i2c_pins_t *p;
    uint32_t addr;
    uint32_t cnt = 0;
    uint32_t i;

    if (bus >= W2_I2C_BUS_MAX) {
        return 0;
    }
    for (i = 0; i < bm_words; i++) {
        bitmap[i] = 0;
    }
    p = &g_i2c_pins[bus];
    if (p->scl == W2_I2C_NO_PIN) {
        return 0;
    }

    bb_begin(bus);
    for (addr = 0x08u; addr <= 0x77u; addr++) {
        /* 每 8 个地址喂一次狗：112 个地址的位 bang 时序可能超过 15s
         * WDT 窗口（实测触发过复位），不喂会把整块板子拉去重启。 */
        if ((addr & 0x07u) == 0u) {
            hal_wdt_feed(HAL_WDT_FEED_MAGIC);
        }
        if (bb_probe_addr(p->scl, p->sda, (uint8_t)addr)) {
            uint32_t idx = addr - 0x08u;
            if (bitmap != NULL && (idx >> 5) < bm_words) {
                bitmap[idx >> 5] |= (1u << (idx & 31u));
            }
            cnt++;
        }
    }
    bb_end(bus);
    return cnt;
}

/* 扫一条总线并把命中地址 printf 出来（开机 I2C 普查用）。
 * 结果同时存进 s_scan_str[bus]，SENS? 随时可查（开机日志只在瞬态出现，
 * PC 端没接住就没了，查询口才是稳定的观测途径）。 */
static char s_scan_str[W2_I2C_BUS_MAX][64];

const char *w2_i2c_scan_str(uint8_t bus)
{
    if (bus >= W2_I2C_BUS_MAX) return "";
    return s_scan_str[bus];
}

/* 硬件控制器普查结果（权威）：send_polling 事务失败（含 NACK）返回 ERROR，
 * 假 ACK 不存在——与位 bang 结果对照用。 */
static char s_hwscan_str[W2_I2C_BUS_MAX][64];
/* 内部上拉实验的空闲电平记录（boot 打印会被枚举冲掉，REPORT 里要看） */
static char s_pull_str[W2_I2C_BUS_MAX][96];

const char *w2_i2c_hwscan_str(uint8_t bus)
{
    if (bus >= W2_I2C_BUS_MAX) return "";
    return s_hwscan_str[bus];
}

const char *w2_i2c_pull_str(uint8_t bus)
{
    if (bus >= W2_I2C_BUS_MAX) return "";
    return s_pull_str[bus];
}

/* ---- 传感器供电探针 ----
 * 背景：官方运行态 GPIO18/21/23 输出高、GPIO22 输出低，但 sensors 一律
 * 探测不到（总线浮低=板级上拉接在传感器轨上、轨没电）。逐个候选脚拉高/
 * 拉低，每变一次扫 bus0/bus2 记命中数——哪个脚让 n 变"正常"，哪个就是
 * 传感器 LDO 使能。结果存 s_pwr_str，REPORT 里可查（boot 打印会被枚举冲掉）。 */
static char s_pwr_str[160];

const char *w2_i2c_pwr_str(void)
{
    return s_pwr_str;
}

/* 传感器电源开关：GPIO22 拉高 = 传感器 LDO 使能（真机实验实证）。
 * 官方运行态 G22=0 是"运动功能未开时的省电态"，我们照抄官方引脚表导致
 * 传感器一直没电——总线浮低（板级上拉接在传感器轨上）、全地址假 ACK。
 * 开传感器后 bus0 从 n=112（死）变 n=0（活）。 */
void w2_sensor_power(uint8_t on)
{
    hal_pinmux_set_function(HAL_GPIO_22, 0);
    hal_gpio_set_direction(HAL_GPIO_22, HAL_GPIO_DIRECTION_OUTPUT);
    hal_gpio_set_output(HAL_GPIO_22, on ? HAL_GPIO_DATA_HIGH : HAL_GPIO_DATA_LOW);
}

static uint32_t hw_scan_count(uint8_t bus)
{
    uint32_t bm[4];
    return w2_i2c_scan_bus(bus, bm, 4u);
}

void w2_i2c_sensor_power_probe(void)
{
    /* {脚, 电平}：官方表 22=0 但也试 1；18/21/23 官方是 1，也试 0 */
    static const struct { uint8_t pin; uint8_t lvl; } cands[] = {
        { 18u, 1u }, { 21u, 1u }, { 22u, 1u }, { 23u, 1u },
        { 22u, 0u }, { 18u, 0u }, { 21u, 0u }, { 23u, 0u },
    };
    uint32_t i;
    uint32_t used = 0;
    const w2_pin_cfg_t *c;

    s_pwr_str[0] = '\0';
    for (i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        uint32_t n0, n2;
        hal_gpio_data_t v;

        /* 切 GPIO 输出、给电平（保持 20ms 让 LDO 起来） */
        hal_pinmux_set_function((hal_gpio_pin_t)cands[i].pin, 0);
        hal_gpio_set_direction((hal_gpio_pin_t)cands[i].pin, HAL_GPIO_DIRECTION_OUTPUT);
        hal_gpio_set_output((hal_gpio_pin_t)cands[i].pin,
                            cands[i].lvl ? HAL_GPIO_DATA_HIGH : HAL_GPIO_DATA_LOW);
        hal_gpt_delay_ms(20);

        n0 = hw_scan_count(0u);
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);
        n2 = hw_scan_count(2u);
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);

        printf("[i2c] pwr G%u=%u -> bus0 n=%u bus2 n=%u\r\n",
               cands[i].pin, cands[i].lvl, (unsigned)n0, (unsigned)n2);
        {
            char tmp[40];
            int tl = snprintf(tmp, sizeof(tmp), "G%u=%u:%u/%u ",
                              cands[i].pin, cands[i].lvl,
                              (unsigned)n0, (unsigned)n2);
            if (used < sizeof(s_pwr_str) - (uint32_t)tl - 1u) {
                snprintf(&s_pwr_str[used], (size_t)tl + 1u, "%s", tmp);
                used += (uint32_t)tl;
            }
        }
        /* 读回输入确认脚真的输出去了 */
        gpio_pad_input_enable(cands[i].pin, true);
        hal_gpio_get_input((hal_gpio_pin_t)cands[i].pin, &v);
        printf("[i2c] pwr G%u din=%d\r\n", cands[i].pin,
               (v == HAL_GPIO_DATA_HIGH) ? 1 : 0);

        /* 恢复官方表状态 */
        c = pin_lookup(cands[i].pin);
        if (c) { pin_apply(c); }
    }
}

uint32_t w2_i2c_hw_scan_print(uint8_t bus)
{
    uint32_t bm[4];
    uint32_t n = 0;
    uint32_t w, bit;
    uint32_t used = 0;
    /* 内部上拉候选：SDK clear_high_impedance 注释说 (1,1,1)=下拉，推测
     * R1 是上/下拉选择位（1=下拉），上拉 = (1,1,0) 或 (1,0,1) 二选一。
     * 背景：bus0 的上拉电阻疑似接在传感器电源轨上（轨关→整条总线浮低，
     * 硬件扫描 112 地址全 ACK），必须先挂上内部上拉才能扫出真结果。 */
    static const uint8_t combos[2][3] = { {1u,1u,0u}, {1u,0u,1u} };
    const w2_i2c_pins_t *p = &g_i2c_pins[bus];
    hal_gpio_data_t v;
    uint32_t cb;

    hal_wdt_feed(HAL_WDT_FEED_MAGIC);   /* 112 地址 x2 事务，防超时 */

    s_hwscan_str[bus][0] = '\0';
    s_pull_str[bus][0] = '\0';
    used = 0;
    if (p->scl == W2_I2C_NO_PIN) {
        return 0;
    }

    for (cb = 0; cb < 2u; cb++) {
        /* 切 GPIO 输入、开输入缓冲、挂候选上下拉，读回空闲电平 */
        hal_pinmux_set_function((hal_gpio_pin_t)p->scl, 0);
        hal_pinmux_set_function((hal_gpio_pin_t)p->sda, 0);
        gpio_pad_input_enable(p->scl, true);
        gpio_pad_input_enable(p->sda, true);
        hal_gpio_set_direction((hal_gpio_pin_t)p->scl, HAL_GPIO_DIRECTION_INPUT);
        hal_gpio_set_direction((hal_gpio_pin_t)p->sda, HAL_GPIO_DIRECTION_INPUT);
        hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl,
                                   combos[cb][0], combos[cb][1], combos[cb][2]);
        hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda,
                                   combos[cb][0], combos[cb][1], combos[cb][2]);
        hal_gpt_delay_ms(5);   /* 内部上拉 ~75k，给足建立时间 */
        hal_gpio_get_input((hal_gpio_pin_t)p->scl, &v);
        int scl_h = (v == HAL_GPIO_DATA_HIGH);
        hal_gpio_get_input((hal_gpio_pin_t)p->sda, &v);
        int sda_h = (v == HAL_GPIO_DATA_HIGH);
        printf("[i2c] pull bus%u (%u,%u,%u) scl=%d sda=%d\r\n",
               (unsigned)bus, combos[cb][0], combos[cb][1], combos[cb][2],
               scl_h, sda_h);
        /* 存档：boot 打印会被 USB 枚举冲掉，REPORT 里要看 */
        {
            char tmp[48];
            int tl = snprintf(tmp, sizeof(tmp), "p%u(%u%u%u):%d%d ",
                              (unsigned)bus, combos[cb][0], combos[cb][1],
                              combos[cb][2], scl_h, sda_h);
            if (used < sizeof(s_pull_str[bus]) - (uint32_t)tl - 1u) {
                snprintf(&s_pull_str[bus][used], (size_t)tl + 1u, "%s", tmp);
                used += (uint32_t)tl;
            }
        }
        hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl, 0u, 0u, 0u);
        hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda, 0u, 0u, 0u);
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);

        if (scl_h && sda_h) {
            /* 这个组合把总线浮到高了：带着它切回 I2C 复用模式做硬件扫描
             * （PUPD/RESEN 是焊盘级配置，切 pinmux 不丢）。 */
            hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl,
                                       combos[cb][0], combos[cb][1], combos[cb][2]);
            hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda,
                                       combos[cb][0], combos[cb][1], combos[cb][2]);
            bb_end(bus);
            n = w2_i2c_scan_bus(bus, bm, 4u);
            printf("[i2c] hw bus%u pull=(%u,%u,%u) n=%u a:", (unsigned)bus,
                   combos[cb][0], combos[cb][1], combos[cb][2],
                   (unsigned)n);
            used = (uint32_t)snprintf(s_hwscan_str[bus], sizeof(s_hwscan_str[0]),
                                      "p(%u%u%u)", combos[cb][0], combos[cb][1],
                                      combos[cb][2]);
            for (w = 0; w < 4u && used < sizeof(s_hwscan_str[0]) - 8u; w++) {
                for (bit = 0; bit < 32u && used < sizeof(s_hwscan_str[0]) - 8u; bit++) {
                    if (bm[w] & (1u << bit)) {
                        unsigned a = 0x08u + (w << 5) + bit;
                        printf(" %02X", a);
                        used += (uint32_t)snprintf(&s_hwscan_str[bus][used],
                                                   sizeof(s_hwscan_str[0]) - used,
                                                   " %02X", a);
                    }
                }
            }
            printf("\r\n");
            /* 恢复：撤掉内部上拉，回到官方表状态 */
            hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl, 0u, 0u, 0u);
            hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda, 0u, 0u, 0u);
            hal_wdt_feed(HAL_WDT_FEED_MAGIC);
            return n;
        }
    }

    /* 两个候选都拉不高：无上拉直接扫（结果作对照，全 ACK = 线浮低） */
    bb_begin(bus);
    bb_end(bus);
    n = w2_i2c_scan_bus(bus, bm, 4u);
    printf("[i2c] hw bus%u nopull n=%u\r\n", (unsigned)bus, (unsigned)n);
    snprintf(s_hwscan_str[bus], sizeof(s_hwscan_str[0]), "nopull n=%u", (unsigned)n);
    hal_wdt_feed(HAL_WDT_FEED_MAGIC);
    return n;
}

uint32_t w2_i2c_bb_scan_print(uint8_t bus)
{
    uint32_t bm[4];
    uint32_t n = w2_i2c_bb_scan(bus, bm, 4u);
    uint32_t w, bit;
    uint32_t used = 0;

    printf("[i2c] bus%u n=%u a:", (unsigned)bus, (unsigned)n);
    s_scan_str[bus][0] = '\0';
    for (w = 0; w < 4u && used < sizeof(s_scan_str[0]) - 8u; w++) {
        for (bit = 0; bit < 32u && used < sizeof(s_scan_str[0]) - 8u; bit++) {
            if (bm[w] & (1u << bit)) {
                unsigned a = 0x08u + (w << 5) + bit;
                printf(" %02X", a);
                used += (uint32_t)snprintf(&s_scan_str[bus][used],
                                           sizeof(s_scan_str[0]) - used,
                                           " %02X", a);
            }
        }
    }
    printf("\r\n");
    return n;
}

uint32_t w2_i2c_scan_bus(uint8_t bus, uint32_t *bitmap, uint8_t bm_words)
{
    uint32_t addr;
    uint32_t cnt = 0;
    uint32_t i;

    if (bus >= W2_I2C_BUS_MAX) {
        return 0;
    }
    for (i = 0; i < bm_words; i++) {
        bitmap[i] = 0;
    }
    if (!(g_i2c_bus_ok & (1u << bus))) {
        return 0;
    }

    for (addr = 0x08u; addr <= 0x77u; addr++) {
        uint8_t v = 0;
        bool ack = i2c_read_reg_bus((hal_i2c_port_t)bus, (uint8_t)addr, 0x00u, &v);

        if (!ack) {
            ack = i2c_read_reg_bus((hal_i2c_port_t)bus, (uint8_t)addr, 0x0Fu, &v);
        }
        if (ack) {
            uint32_t idx = addr - 0x08u;
            if (bitmap != NULL && (idx >> 5) < bm_words) {
                bitmap[idx >> 5] |= (1u << (idx & 31u));
            }
            cnt++;
        }
    }
    return cnt;
}

void w2_i2c_init(void)
{
    uint32_t bus;
    uint32_t i;
    uint32_t best_cnt = 0;

    g_i2c_bus_ok = 0;
    g_i2c_bus_up = 0;
    g_i2c_bus = HAL_I2C_MASTER_0;

    /* 1) 只开 I2C0 / I2C2（I2C1 没引脚，开了也没意义） */
    for (bus = 0; bus < W2_I2C_BUS_MAX; bus++) {
        if (g_i2c_pins[bus].scl == W2_I2C_NO_PIN) {
            continue;
        }
        if (hal_i2c_master_init((hal_i2c_port_t)bus, &g_i2c_cfg) == HAL_I2C_STATUS_OK) {
            g_i2c_bus_ok |= (1u << bus);
        }
    }

    /* 2) 按候选地址挑总线。
     *    这里刻意**不再**用 i2c_bus_lines_free() 当闸门：实测那条 GPIO 预检
     *    会误判成"线是低的"（内部上拉建立慢/读数时机太早），而总线上 0x2E、
     *    0x36 明明能正常应答——让它当闸门等于把能用的总线判死。
     *    线路自检结果只写进报告（word31）供参考，不再影响功能。 */
    for (bus = 0; bus < W2_I2C_BUS_MAX; bus++) {
        uint32_t hit = 0;
        uint8_t v = 0;

        if (!(g_i2c_bus_ok & (1u << bus))) {
            continue;
        }
        if (i2c_bus_lines_free(bus)) {
            g_i2c_bus_up |= (1u << bus);
        }

        for (i = 0; i < sizeof(g_i2c_probe_addr); i++) {
            if (i2c_read_reg_bus((hal_i2c_port_t)bus, g_i2c_probe_addr[i], 0x00u, &v) ||
                i2c_read_reg_bus((hal_i2c_port_t)bus, g_i2c_probe_addr[i], 0x0Fu, &v)) {
                hit++;
            }
        }
        if (hit > best_cnt) {
            best_cnt = hit;
            g_i2c_bus = (hal_i2c_port_t)bus;
        }
    }
}

/* 把引脚驱动成高/低，再读 DIN，看是否跟随。
 * 这是对"读引脚"这个动作本身的校验：如果连自己驱动的电平都读不回来，
 * 那么所有基于 GPIO 读的结论（I2C 空闲电平、ACK 判定）全部无效。
 * 返回 1=通过 0=失败。 */
uint8_t w2_gpio_loopback_test(uint8_t pin)
{
    hal_gpio_data_t hi = HAL_GPIO_DATA_LOW;
    hal_gpio_data_t lo = HAL_GPIO_DATA_HIGH;
    const w2_pin_cfg_t *c;

    hal_pinmux_set_function((hal_gpio_pin_t)pin, 0);
    (void)hal_gpio_set_pupd_register((hal_gpio_pin_t)pin, 0u, 0u, 0u);
    /* 输出脚默认把输入缓冲关掉了，要读 DIN 必须先开 */
    gpio_pad_input_enable(pin, true);
    (void)hal_gpio_set_direction((hal_gpio_pin_t)pin, HAL_GPIO_DIRECTION_OUTPUT);

    (void)hal_gpio_set_output((hal_gpio_pin_t)pin, HAL_GPIO_DATA_HIGH);
    hal_gpt_delay_us(200);
    (void)hal_gpio_get_input((hal_gpio_pin_t)pin, &hi);

    (void)hal_gpio_set_output((hal_gpio_pin_t)pin, HAL_GPIO_DATA_LOW);
    hal_gpt_delay_us(200);
    (void)hal_gpio_get_input((hal_gpio_pin_t)pin, &lo);

    c = pin_lookup(pin);
    if (c) { pin_apply(c); }

    return (hi == HAL_GPIO_DATA_HIGH && lo == HAL_GPIO_DATA_LOW) ? 1u : 0u;
}

/*
 * 马达探测用：把一个脚当普通 GPIO 输出，拉高 hold_ms 再放低。
 * 官方固件里马达驱动脚没有资料（AT+EVIB 的实现不在我们手上），
 * 只能对"官方表里是输出、且空闲为低"的几个脚逐个试点。
 * 脉冲做短（几百毫秒），即便点到的不是马达也不至于有后果。
 */
void w2_motor_pulse(uint8_t pin, uint16_t hold_ms)
{
    hal_gpio_pin_t p = (hal_gpio_pin_t)pin;
    const w2_pin_cfg_t *c;

    if (pin >= W2_PIN_COUNT + 1u) {
        return;
    }

    (void)hal_pinmux_set_function(p, 0);                 /* 0 = 纯 GPIO */
    (void)hal_gpio_set_direction(p, HAL_GPIO_DIRECTION_OUTPUT);
    (void)hal_gpio_set_output(p, HAL_GPIO_DATA_HIGH);

    hal_gpt_delay_ms(hold_ms);

    (void)hal_gpio_set_output(p, HAL_GPIO_DATA_LOW);

    /* 恢复成官方表里的状态 */
    c = pin_lookup(pin);
    if (c) { pin_apply(c); }
}

uint32_t w2_i2c_live_bus_mask(void)
{
    return g_i2c_bus_ok;
}

uint32_t w2_i2c_up_bus_mask(void)
{
    return g_i2c_bus_up;
}

/*
 * 背光 A/B 对照。
 * GPIO_44 在 pinmux 表里有两个可用身份（见 hal_pinmux_define.h）：
 *   HAL_GPIO_44            = 0 → 普通 GPIO，官方 ATCI 抓到的运行态就是"输出高"
 *   HAL_GPIO_44_DISP_PWM   = 2 → 显示 PWM 输出，亮度由占空比决定
 * NVMD 里 backlightType=0x01 表示走 DISPLAY_PWM，但官方引脚表又是 mode 0，
 * 两者矛盾，只能用实机看亮度变化来判定。
 */
void w2_backlight_variant(uint8_t variant)
{
    if (variant == 0u) {
        /* A：普通 GPIO 输出高，PWM 占空比给 0（避免互相干扰） */
        hal_display_pwm_set_duty(0);
        (void)hal_pinmux_set_function(HAL_GPIO_44, 0);
        (void)hal_gpio_set_direction(HAL_GPIO_44, HAL_GPIO_DIRECTION_OUTPUT);
        (void)hal_gpio_set_output(HAL_GPIO_44, HAL_GPIO_DATA_HIGH);
    } else {
        /* B：复用成 DISP_PWM，给 80% 占空比 */
        (void)hal_pinmux_set_function(HAL_GPIO_44, HAL_GPIO_44_DISP_PWM);
        hal_display_pwm_set_duty(80);
    }
}

/*
 * 按指定的上下拉配置读一次两条线的电平，读完恢复。
 * 用来区分三件事：
 *   - 什么都不开就是高  → 外部上拉正常，总线健康
 *   - 内部上拉才变高    → 外部上拉没供电（多半是传感器那路电源没开）
 *   - 怎么都拉不高      → 有东西把线按住了（器件夹住/短路），需要总线恢复
 * 关于 pupd/r0/r1 的含义：SDK 的 hal_gpio_clear_high_impedance() 用
 * (1,1,1) 开**下拉**，所以 "11" 是下拉；(1,0,1) 是官方引脚表里出现过的
 * 上拉档位（如 pin14/24/29/43）。
 */
uint8_t w2_i2c_line_test(uint8_t bus, uint8_t pupd, uint8_t r0, uint8_t r1)
{
    const w2_i2c_pins_t *p;
    hal_gpio_data_t scl = HAL_GPIO_DATA_LOW;
    hal_gpio_data_t sda = HAL_GPIO_DATA_LOW;
    uint8_t lv;

    if (bus >= W2_I2C_BUS_MAX || g_i2c_pins[bus].scl == W2_I2C_NO_PIN) {
        return 0xFFu;
    }
    p = &g_i2c_pins[bus];

    hal_pinmux_set_function((hal_gpio_pin_t)p->scl, 0);
    hal_pinmux_set_function((hal_gpio_pin_t)p->sda, 0);
    hal_gpio_set_direction((hal_gpio_pin_t)p->scl, HAL_GPIO_DIRECTION_INPUT);
    hal_gpio_set_direction((hal_gpio_pin_t)p->sda, HAL_GPIO_DIRECTION_INPUT);
    gpio_pad_input_enable(p->scl, true);
    gpio_pad_input_enable(p->sda, true);
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl, pupd, r0, r1);
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda, pupd, r0, r1);
    hal_gpt_delay_us(500);
    hal_gpio_get_input((hal_gpio_pin_t)p->scl, &scl);
    hal_gpio_get_input((hal_gpio_pin_t)p->sda, &sda);

    {
        const w2_pin_cfg_t *c = pin_lookup(p->scl);
        if (c) { pin_apply(c); }
        c = pin_lookup(p->sda);
        if (c) { pin_apply(c); }
    }

    lv = (uint8_t)((scl == HAL_GPIO_DATA_HIGH ? 2u : 0u) |
                   (sda == HAL_GPIO_DATA_HIGH ? 1u : 0u));
    return lv;
}

/* 空闲时两条线的实际电平：bit1=SCL, bit0=SDA（1=高）。
 * 这是判断"总线上有没有上拉、有没有器件把线拉住"最直接的证据。 */
uint8_t w2_i2c_idle_levels(uint8_t bus)
{
    const w2_i2c_pins_t *p;
    hal_gpio_data_t scl = HAL_GPIO_DATA_LOW;
    hal_gpio_data_t sda = HAL_GPIO_DATA_LOW;
    uint8_t lv;

    if (bus >= W2_I2C_BUS_MAX || g_i2c_pins[bus].scl == W2_I2C_NO_PIN) {
        return 0xFFu;   /* 该总线没有引出 */
    }
    p = &g_i2c_pins[bus];

    hal_pinmux_set_function((hal_gpio_pin_t)p->scl, 0);
    hal_pinmux_set_function((hal_gpio_pin_t)p->sda, 0);
    hal_gpio_set_direction((hal_gpio_pin_t)p->scl, HAL_GPIO_DIRECTION_INPUT);
    hal_gpio_set_direction((hal_gpio_pin_t)p->sda, HAL_GPIO_DIRECTION_INPUT);
    gpio_pad_input_enable(p->scl, true);
    gpio_pad_input_enable(p->sda, true);
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->scl, 0u, 0u, 0u);
    hal_gpio_set_pupd_register((hal_gpio_pin_t)p->sda, 0u, 0u, 0u);
    hal_gpt_delay_us(200);
    hal_gpio_get_input((hal_gpio_pin_t)p->scl, &scl);
    hal_gpio_get_input((hal_gpio_pin_t)p->sda, &sda);

    {
        const w2_pin_cfg_t *c = pin_lookup(p->scl);
        if (c) { pin_apply(c); }
        c = pin_lookup(p->sda);
        if (c) { pin_apply(c); }
    }

    lv = (uint8_t)((scl == HAL_GPIO_DATA_HIGH ? 2u : 0u) |
                   (sda == HAL_GPIO_DATA_HIGH ? 1u : 0u));
    return lv;
}

uint8_t w2_i2c_active_bus(void)
{
    return (uint8_t)g_i2c_bus;
}

bool w2_i2c_read_reg_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *val)
{
    if (bus >= W2_I2C_BUS_MAX || !(g_i2c_bus_ok & (1u << bus))) {
        return false;
    }
    return i2c_read_reg_bus((hal_i2c_port_t)bus, addr, reg, val);
}

bool w2_i2c_read_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len)
{
    if (bus >= W2_I2C_BUS_MAX || !(g_i2c_bus_ok & (1u << bus))) {
        return false;
    }
    if (hal_i2c_master_send_polling((hal_i2c_port_t)bus, addr, &reg, 1) != HAL_I2C_STATUS_OK) {
        return false;
    }
    return hal_i2c_master_receive_polling((hal_i2c_port_t)bus, addr, buf, len) == HAL_I2C_STATUS_OK;
}

/* 带总线号的写：与 read_on 对称。驱动按"器件在哪条总线就用哪条"读写，
 * 不依赖 g_i2c_bus 自动选路（两条总线都挂器件时选路可能不指向本器件）。 */
bool w2_i2c_write_on(uint8_t bus, uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len)
{
    uint8_t tmp[33];
    if (bus >= W2_I2C_BUS_MAX || !(g_i2c_bus_ok & (1u << bus))) {
        return false;
    }
    if (len > (uint16_t)(sizeof(tmp) - 1)) return false;
    tmp[0] = reg;
    memcpy(&tmp[1], buf, len);
    return hal_i2c_master_send_polling((hal_i2c_port_t)bus, addr, tmp, (uint32_t)len + 1)
           == HAL_I2C_STATUS_OK;
}

bool w2_i2c_write_reg_on(uint8_t bus, uint8_t addr, uint8_t reg, uint8_t val)
{
    return w2_i2c_write_on(bus, addr, reg, &val, 1);
}

bool w2_i2c_read(uint8_t addr, uint8_t reg, uint8_t *buf, uint16_t len)
{
    /* 标准 I2C"写寄存器指针 → 重复起始 → 读数据"时序。
     * SDK 没有一步到位的 receive(reg,...) 接口，需拆成 send_polling + receive_polling；
     * 若 HAL_I2C_MASTER_FEATURE_SEND_TO_RECEIVE 打开，也可换成
     * hal_i2c_master_send_to_receive_polling() 保证原子性。 */
    if (hal_i2c_master_send_polling(g_i2c_bus, addr, &reg, 1) != HAL_I2C_STATUS_OK)
        return false;
    return hal_i2c_master_receive_polling(g_i2c_bus, addr, buf, len) == HAL_I2C_STATUS_OK;
}

bool w2_i2c_write(uint8_t addr, uint8_t reg, const uint8_t *buf, uint16_t len)
{
    /* 组合写：寄存器地址 + 数据，拼成一帧发出（传感器寄存器写都是这个格式） */
    uint8_t tmp[33];
    if (len > (uint16_t)(sizeof(tmp) - 1)) return false;
    tmp[0] = reg;
    memcpy(&tmp[1], buf, len);
    return hal_i2c_master_send_polling(g_i2c_bus, addr, tmp, (uint32_t)len + 1)
           == HAL_I2C_STATUS_OK;
}

bool w2_i2c_read_reg(uint8_t addr, uint8_t reg, uint8_t *val)
{
    return w2_i2c_read(addr, reg, val, 1);
}

bool w2_i2c_write_reg(uint8_t addr, uint8_t reg, uint8_t val)
{
    return w2_i2c_write(addr, reg, &val, 1);
}

/* ============ PMU ============ */
/* 本 SDK 的 hal_pmu.h 只提供 MT6385 的底层寄存器 API，没有"电量百分比"这种
 * 语义接口。真正能读电池电压的是 hal_charger 的 meter 分支（AUXADC）：
 *     hal_charger_meter_init()
 *     hal_charger_meter_get_battery_voltage_sense(&mv)   ← 单位 mV
 *     hal_charger_get_charger_detect_status(&charging)
 * 实现在 driver/chip/mt2523/src/hal_charger.c，已被 Makefile 的
 * SDK_HAL_SRC 通配编进来，**不需要改 Makefile**。 */

/* 电量：电压 → 百分比的分段表。
 *
 * 用单节锂电的典型放电曲线（3.40V 空 / 4.20V 满）。之所以不是线性
 * 3.4~4.2 → 0~100%，是因为锂电中段（3.7~3.9V）非常平坦，线性映射会让
 * 电量长时间"卡在 50%"然后突然掉下来；分段插值至少让中段有分辨率。
 *
 * 表按电压升序，插值时找到所在区间做线性插值。 */
typedef struct {
    int32_t mv;
    uint8_t pct;
} w2_batt_point_t;

static const w2_batt_point_t s_batt_tbl[] = {
    { 3400,   0 },
    { 3550,  20 },
    { 3700,  50 },
    { 3850,  75 },
    { 4000,  90 },
    { 4200, 100 },
};

#define W2_BATT_TBL_LEN  ((uint32_t)(sizeof(s_batt_tbl) / sizeof(s_batt_tbl[0])))

/* 3 点滑动窗口（电压抖动主要来自 AUXADC 量化和负载瞬时压降） */
static int32_t s_mv_hist[3];
static uint8_t s_mv_hist_n;
static uint8_t s_mv_hist_i;

/* 最近一次对外报告的状态 */
static bool    s_meter_ok;          /* hal_charger_meter_init() 是否成功 */
static int32_t s_batt_mv = -1;      /* 滤波后的电压，-1 = 还没采到 */
static uint8_t s_batt_pct;          /* 上一次输出的百分比 */
static bool    s_batt_pct_valid;    /* s_batt_pct 是否已经有过有效值 */

/* 有效性窗口。
 *
 * 原来是 2000..5000mV —— 这个窗口太宽了：分段表最低点是 3400，而单节锂电
 * 低于 3.0V 保护板就切断了，2100mV 这种读数不可能是真电压，只可能是 AUXADC
 * 通道串扰 / 转换没完成 / 读到了别的通道。而这种脏值一旦进入均值，会把
 * 3900 拉成 3300 → 电量直落 0%。
 * 所以：下界收到 3000mV（低于视为**无效样本，直接丢弃、不计入窗口**），
 * 上界收到 4400mV（留出充电时略高于 4.2V 的余量）。 */
#define W2_BATT_MV_MIN      3000
#define W2_BATT_MV_MAX      4400
/* 输出死区：变化不足这么多个百分点就不更新显示（防 49%↔50% 反复跳） */
#define W2_BATT_HYST_PCT    2

/* 滤波：3 点**中值**（不是平均）。
 *
 * 平均对单点毛刺的抑制只有 1/3（3900/3900/3100 → 3633，还是错），中值是 0
 * （排序后取中间那个，毛刺直接被丢掉）。窗口没攒满时退化成"已有样本的均值"，
 * 避免开机头 20 秒完全没有读数。 */
static int32_t batt_mv_filter(void)
{
    int32_t a, b, c, t;
    uint8_t i;
    int32_t sum;

    if (s_mv_hist_n == 0u) {
        return -1;
    }
    if (s_mv_hist_n < 3u) {
        sum = 0;
        for (i = 0; i < s_mv_hist_n; i++) {
            sum += s_mv_hist[i];
        }
        return sum / (int32_t)s_mv_hist_n;
    }

    a = s_mv_hist[0];
    b = s_mv_hist[1];
    c = s_mv_hist[2];
    if (a > b) { t = a; a = b; b = t; }
    if (b > c) { t = b; b = c; c = t; }
    if (a > b) { t = a; a = b; b = t; }
    return b;                            /* 中值 */
}

void w2_pmu_init(void)
{
    hal_charger_status_t rc;

    /* 不在这里调 pmu_init_mt6385()：该函数由 SDK 的 BSP 启动流程负责，
     * 应用层重复调用会与 bootloader 的 PMU 配置冲突。 */

    /* ① 睡眠管理：全工程此前从未初始化过。
     *    长按关机（hal_sleep_manager_enter_power_off_mode）依赖它的内部状态，
     *    不 init 直接进 power-off，行为是未定义的。失败也不影响其他功能，
     *    所以只记录、不中断。 */
    (void)hal_sleep_manager_init();
    w2_dbg_mark(W2_ST_PMU_SLEEPMGR);

    /* ③ 电源键 —— 2026-11-08 真机实测确认：不调用这里，按键完全失效。
     *
     * powerkey_pmu_init() 内部做两件缺一不可的事：
     *   · PMU_RG_PWRHOLD = 1   保持供电（不置位，松手后可能掉电）
     *   · PMU_RG_PKEY_LPEN = 0 关掉 PMU 的"长按硬件关机"
     *
     * 不关 LPEN 时，按住约 2 秒 PMU 自己就把电切了，CPU 连一个中断都收不到：
     * 实测现象是"长按屏幕立刻黑、中间没有任何闪动"，
     * 而 on_power_key() 里的三种判读（见 main.c）对应的是第 ① 种
     * —— 硬件动作了、软件没被调用。短按同理，永远等不到事件。
     *
     * 传 DEVICE_KEY_NONE(0xfe) 表示"只做 PMU 侧配置，不启用按键事件缓冲"：
     * 这样不会产生一个没人消费的事件队列，但仍会执行 powerkey_pmu_init()。
     * 返回值只记录、不中断启动（即使失败，屏和表盘也应正常跑）。 */
    s_pwrkey_ok = false;
    s_pwrkey_down = 0u;
    s_pwrkey_events = 0u;
    /* 传 0x01（任意非 DEVICE_KEY_NONE 的值）才会把 has_initilized 置真，
     * 否则后面的 register_callback 会因为"未初始化"直接返回 ERROR。 */
    if (hal_keypad_powerkey_init(0x01u) == HAL_KEYPAD_STATUS_OK) {
        s_pwrkey_ok = (hal_keypad_powerkey_register_callback(w2_pwrkey_cb, NULL)
                       == HAL_KEYPAD_STATUS_OK);
    }
    w2_dbg_mark(W2_ST_PMU_PWRKEY);

    /* ② 电量计：AUXADC 通道 + 分压比。失败时 w2_pmu_get_battery() 会退回
     *    "读不到就用上一次的值"，不会给出假数据。 */
    rc = hal_charger_meter_init();
    s_meter_ok = (rc == HAL_CHARGER_STATUS_OK);
    w2_dbg_mark(W2_ST_PMU_METER);

    /* 把电量状态整体复位，保证"二次 init"也不会出现
     * "百分比无效、但滤波窗口里还留着上一轮样本"的半新半旧状态：
     *   · s_batt_pct_valid / s_batt_pct —— 输出状态
     *   · s_mv_hist_n / s_mv_hist_i / s_mv_hist[] —— 3 点滤波窗口
     *   · s_batt_mv —— 上次电压
     * 现在只在开机调一次，属于防御性代码。 */
    s_batt_pct_valid = false;
    s_batt_pct       = 0u;
    s_mv_hist_n      = 0u;
    s_mv_hist_i      = 0u;
    s_mv_hist[0]     = 0;
    s_mv_hist[1]     = 0;
    s_mv_hist[2]     = 0;
    s_batt_mv        = -1;
}

/* 电压 → 百分比（分段线性插值） */
static uint8_t batt_mv_to_pct(int32_t mv)
{
    uint32_t i;

    if (mv <= s_batt_tbl[0].mv) {
        return s_batt_tbl[0].pct;
    }
    for (i = 1u; i < (uint32_t)W2_BATT_TBL_LEN; i++) {
        if (mv <= s_batt_tbl[i].mv) {
            int32_t v0 = s_batt_tbl[i - 1u].mv;
            int32_t v1 = s_batt_tbl[i].mv;
            int32_t p0 = (int32_t)s_batt_tbl[i - 1u].pct;
            int32_t p1 = (int32_t)s_batt_tbl[i].pct;
            int32_t span_v = v1 - v0;

            if (span_v <= 0) {
                return (uint8_t)p1;
            }
            return (uint8_t)(p0 + ((mv - v0) * (p1 - p0)) / span_v);
        }
    }
    return s_batt_tbl[W2_BATT_TBL_LEN - 1u].pct;
}

uint8_t w2_pmu_get_battery(void)
{
    int32_t mv = 0;
    uint8_t pct;
    int16_t diff;

    /* 三种失败（电量计没 init 成功 / 读失败 / 读到离谱值）统一处理：
     * 已经有过有效值就沿用它，**绝不把电量刷成 0**（那会让用户以为没电了）；
     * 从未采到过有效值时才返回 0，此时 s_batt_pct_valid 仍是 false，
     * 上层用 w2_pmu_battery_valid() 就能区分"0% = 没电"和"0% = 未知"。 */
    if (!s_meter_ok) {
        return s_batt_pct_valid ? s_batt_pct : 0u;
    }
    if (hal_charger_meter_get_battery_voltage_sense(&mv) != HAL_CHARGER_STATUS_OK) {
        return s_batt_pct_valid ? s_batt_pct : 0u;
    }
    /* 合理性窗口：无效样本**直接丢弃，不计入滤波窗口**（见 W2_BATT_MV_MIN 注释） */
    if (mv < W2_BATT_MV_MIN || mv > W2_BATT_MV_MAX) {
        return s_batt_pct_valid ? s_batt_pct : 0u;
    }

    /* 3 点窗口：环形写入 */
    s_mv_hist[s_mv_hist_i] = mv;
    s_mv_hist_i = (uint8_t)((s_mv_hist_i + 1u) % 3u);
    if (s_mv_hist_n < 3u) {
        s_mv_hist_n++;
    }
    s_batt_mv = batt_mv_filter();
    if (s_batt_mv < 0) {
        return s_batt_pct_valid ? s_batt_pct : 0u;   /* 理论上不会发生 */
    }

    pct = batt_mv_to_pct(s_batt_mv);

    /* 首次采集：直接采纳，建立基线 */
    if (!s_batt_pct_valid) {
        s_batt_pct = pct;
        s_batt_pct_valid = true;
        return s_batt_pct;
    }

    /* 死区：只有变化 **≥ 2 个百分点** 才更新。
     *
     * 之前的写法是 `if (pct != s_batt_pct)` —— 这个条件恒为真（两个数不等时
     * 差值必然 ≥1），整段等价于直接赋值，注释里说的"防 49%↔50% 跳动"其实
     * 根本没生效。现在是真的死区。 */
    diff = (int16_t)pct - (int16_t)s_batt_pct;
    if (diff >= (int16_t)W2_BATT_HYST_PCT ||
        diff <= -(int16_t)W2_BATT_HYST_PCT) {
        s_batt_pct = pct;
    }
    return s_batt_pct;
}

bool w2_pmu_battery_valid(void)
{
    return s_batt_pct_valid;
}

int32_t w2_pmu_get_battery_mv(void)
{
    return s_batt_mv;
}

bool w2_pmu_is_charging(void)
{
    bool charging = false;

    if (!s_meter_ok) {
        return false;
    }
    if (hal_charger_get_charger_detect_status(&charging) != HAL_CHARGER_STATUS_OK) {
        return false;
    }
    return charging;
}

/* 关机：进 PMU power-off。
 * hal_sleep_manager_enter_power_off_mode() 在 SDK 里的实现会依次关掉各路
 * LDO / 时钟并让 PMU 断电，正常情况下不返回。这里在调用前后各喂一次狗，
 * 避免"关机瞬间被 WDT 打断"这种极难复现的现象。 */
void w2_power_off(void)
{
    w2_dbg_feed();

    /* 先给一个"正在关机"的可见反馈：dsi 断电后屏会自然熄灭 */
    hal_sleep_manager_enter_power_off_mode();

    /* 正常情况下走不到这里。走到说明 power-off 被硬件拒绝（例如 USB 在位、
     * 或 PMU 认为还有别的唤醒源），那就继续跑主循环，不要死等。 */
    w2_dbg_feed();
}

/* ============ 显示 ============ */
/* 实际实现见 hal/drivers/w2_lcd_nt35350.c（NT35350 / 320x320 / MIPI DSI）。
 * 参数来自原厂固件逆向，详见 docs/屏幕参数.md。 */
void w2_display_init(void)
{
    /* 官方 bsp_lcd_init() 在初始化序列之后一定会推一帧纯色
     * （bsp_lcd_clear_screen(bgcolor)）。这一帧现在统一由 main.c 在
     * w2_display_init() 之后、写自检报告之前推，理由是报告里的显示诊断
     * （PSCON/WROICON/apply_setting 返回值）必须在真正送过一帧之后采。
     * 放在这里会推两帧，没有必要。 */
    (void)w2_lcd_init();
}

void w2_display_flush(lv_color_t *buf, uint16_t x, uint16_t y, uint16_t w, uint16_t h)
{
    /* LVGL 的 draw buffer 是 RGB565，与 NT35350 通道格式一致，直接提交即可 */
    w2_lcd_flush(buf, x, y, w, h);
}

void w2_display_set_brightness(uint8_t pct)
{
    /* 0-100 → 0-255，走 **PMU ISINK 通道 0**。
     * 2026-11-06 真机实测：DCS 0x51 点了不亮，GPIO_44 是面板供电
     * （切 DISP_PWM 会直接黑屏），真正点亮前光的是 ISINK。 */
    if (pct > 100) {
        pct = 100;
    }
    w2_lcd_backlight_isink_level((uint8_t)((uint32_t)pct * 255u / 100u));
}

/* ============ 触摸 ============ */
void w2_touch_init(void)
{
    /* 裸机 polling 版 IT7258：在 I2C0/I2C2 上探 0x46，不依赖 FreeRTOS。
     * 探测结果可由 w2_touch_it7258_bus()/probe_count() 在 REPORT 里读出。 */
    (void)w2_touch_it7258_init();
}

bool w2_touch_read(w2_touch_point_t *pt)
{
    /* 主循环负责调 w2_touch_it7258_poll() 刷新缓存；这里只取缓存，
     * 避免在 LVGL read_cb 上下文里做 I2C 读导致阻塞。 */
    return w2_touch_it7258_cached(pt);
}

uint8_t  w2_touch_bus(void)          { return w2_touch_it7258_bus(); }
uint32_t w2_touch_probe_count(void)  { return w2_touch_it7258_probe_count(); }
uint32_t w2_touch_read_count(void)   { return w2_touch_it7258_read_count(); }
uint32_t w2_touch_fail_count(void)   { return w2_touch_it7258_fail_count(); }

/* ============ 系统 ============ */
/*
 * 时间基准：硬件 GPT，不走 FreeRTOS。
 *
 * 为什么不能用 xTaskGetTickCount()/vTaskDelay()：本工程从不调用
 * vTaskStartScheduler()（应用是 main 里的裸 for(;;) 轮询，没有任务），
 * 此时 FreeRTOS 的 pxCurrentTCB 为 NULL，vTaskDelay() 会直接 HardFault，
 * 而 xTaskGetTickCount() 恒为 0、导致所有"每秒一次"的逻辑永不触发。
 * hal_gpt_* 是纯硬件计时，上面的问题都不存在。
 */
void w2_hal_time_init(void)
{
    uint32_t dummy;

    /* 打开 GPT 时钟源；重复 init 会返回 PORT_USED，忽略即可 */
    (void)hal_gpt_init(HAL_GPT_MS_PORT);
    (void)hal_gpt_init(HAL_GPT_US_PORT);

    /* 顺手把两个自由运行计数器踢起来，后续读取就不用再判状态 */
    (void)hal_gpt_get_free_run_count(HAL_GPT_CLOCK_SOURCE_32K, &dummy);
    (void)hal_gpt_get_free_run_count(HAL_GPT_CLOCK_SOURCE_1M, &dummy);
}

uint32_t w2_hal_millis(void)
{
    uint32_t cnt = 0;

    /* 32K 时钟源：32 位计数器回绕周期约 36 小时，比 1M 的 71 分钟稳得多 */
    if (hal_gpt_get_free_run_count(HAL_GPT_CLOCK_SOURCE_32K, &cnt) != HAL_GPT_STATUS_OK) {
        return 0;
    }
    return (uint32_t)(((uint64_t)cnt * 1000u) / 32768u);
}

void w2_hal_delay_ms(uint32_t ms)
{
    /* 硬件忙等，不需要调度器 */
    hal_gpt_delay_ms(ms);
}

/* 板级外设初始化：由 main.c 通过弱符号 w2_port_init() 调用（仅真机构建存在本函数）。
 * 负责把 GNSS（NMEA/UART）与音频（A2DP sink）接入系统。 */
void w2_port_init(void)
{
    w2_gnss_port_init();
    w2_audio_init(w2_audio_port_sink());
}

/* ============ RTC（掉电走时） ============
 * 芯片里的 RTC 年字段是相对 BASE_YEAR 的偏移（hal_platform.h: rtc_year 0..127），
 * 官方示例用 BASE_YEAR=2000，这里保持一致并在返回时换算成公历年。
 *
 * 注意 hal_rtc_init() 每次上电只需调一次；重复调用在部分 SDK 版本里会返回
 * 非 OK，所以用 tried/ok 两个静态标志把结果记下来，失败也不反复重试
 * （反复重试只会在主循环里白耗时间）。 */
#define W2_RTC_BASE_YEAR   2000u

static bool w2_rtc_ready(void)
{
    static bool tried;
    static bool ok;

    if (!tried) {
        tried = true;
        ok = (hal_rtc_init() == HAL_RTC_STATUS_OK);
    }
    return ok;
}

bool w2_rtc_get(uint8_t *hour, uint8_t *minute, uint8_t *second,
                uint8_t *day, uint8_t *month, uint8_t *week, uint16_t *year)
{
    hal_rtc_time_t t;

    if (!w2_rtc_ready()) {
        return false;
    }
    if (hal_rtc_get_time(&t) != HAL_RTC_STATUS_OK) {
        return false;
    }
    if (hour)   { *hour   = t.rtc_hour; }
    if (minute) { *minute = t.rtc_min;  }
    if (second) { *second = t.rtc_sec;  }
    if (day)    { *day    = t.rtc_day;  }
    if (month)  { *month  = t.rtc_mon;  }
    if (week)   { *week   = t.rtc_week; }
    if (year)   { *year   = (uint16_t)(W2_RTC_BASE_YEAR + t.rtc_year); }
    return true;
}

bool w2_rtc_set(uint16_t year, uint8_t month, uint8_t day,
                uint8_t hour, uint8_t minute, uint8_t second, uint8_t week)
{
    hal_rtc_time_t t;

    if (!w2_rtc_ready()) {
        return false;
    }
    if (year < W2_RTC_BASE_YEAR || year > (W2_RTC_BASE_YEAR + 127u)) {
        return false;
    }
    /* 星期：**不再做 %7**。
     * hal_rtc_set_time() 内部已经做 week+1 写寄存器、hal_rtc_get_time() 再 -1
     * 读回，SDK 这一层是 0..6 自洽的（0=周日 … 6=周六）。这里再 %7 属于
     * "多余的第二次映射"，配合 main.c 里那句 (wk % 7) + 1 正好把周五(5)
     * 显示成周六(6) —— 这就是"设 2026-11-06 却显示 SAT"的根源。
     * 现在越界直接拒绝，而不是悄悄取模：写错日期比写不进去更难查。 */
    if (week > 6u) {
        return false;
    }

    t.rtc_year = (uint8_t)(year - W2_RTC_BASE_YEAR);
    t.rtc_mon  = month;
    t.rtc_day  = day;
    t.rtc_hour = hour;
    t.rtc_min  = minute;
    t.rtc_sec  = second;
    t.rtc_week = week;

    return (hal_rtc_set_time(&t) == HAL_RTC_STATUS_OK);
}

/* ============ 时间（结构化封装） ============
 * 只是 w2_rtc_get/set 的薄封装，但集中了三件上层不该关心的事：
 *   ① 8 个 out 参数 → 一个结构体；
 *   ② BASE_YEAR 偏移已在 w2_rtc_get 里换算掉；
 *   ③ 取值范围校验（越界拒绝写，避免把 RTC 写成非法日期后再也算不对）。
 */
bool w2_time_get(w2_datetime_t *out)
{
    uint8_t  hh = 0, mm = 0, ss = 0, dd = 0, mo = 0, wk = 0;
    uint16_t yy = 0;

    if (out == NULL) {
        return false;
    }
    if (!w2_rtc_get(&hh, &mm, &ss, &dd, &mo, &wk, &yy)) {
        return false;
    }
    out->year    = yy;
    out->month   = mo;
    out->day     = dd;
    out->hour    = hh;
    out->minute  = mm;
    out->second  = ss;
    out->weekday = (uint8_t)(wk % 7u);  /* 防御：硬件异常值时归一到 0..6 */
    return true;
}

bool w2_time_set(const w2_datetime_t *in)
{
    if (in == NULL) {
        return false;
    }
    /* 只校验"能不能写进 RTC"，不做日历合法性推算（2 月 30 日这种由上层保证；
     * 硬件本身也不校验，写进去就是写进去了）。 */
    if (in->month < 1u || in->month > 12u ||
        in->day   < 1u || in->day   > 31u ||
        in->hour   > 23u ||
        in->minute > 59u ||
        in->second > 59u ||
        in->weekday > 6u) {
        return false;
    }
    return w2_rtc_set(in->year, in->month, in->day,
                      in->hour, in->minute, in->second, in->weekday);
}
