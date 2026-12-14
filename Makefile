# ============================================================================
# W2 移植固件 Makefile
#
# 三个目标：
#   make           交叉编译到 MT2523（需 arm-none-eabi-gcc + linkit_sdk + lvgl）
#   make sim       在 PC 上编译并可直接运行（仅需 gcc/clang/tcc，无需 SDK/LVGL）
#   make fetch     拉取依赖（linkit_sdk / lvgl / minimp3）到 third_party/
#
# 说明：ARM 真机构建只有在执行过 `make fetch`（或手动放置 SDK）后才完整；
#       PC 仿真构建完全自包含（用 port/sim 里的 mock LVGL/HAL），可立即验证
#       应用层、表盘、GNSS、音频管线的代码结构是否正确。
# ============================================================================

# ---- 工具链 ----
CROSS     ?= arm-none-eabi-
CC         = $(CROSS)gcc
OBJCOPY    = $(CROSS)objcopy
SIZE       = $(CROSS)size
CC_HOST   ?= gcc

# ---- 路径 ----
SDK_PATH   ?= third_party/linkit_sdk
LVGL_PATH  ?= third_party/lvgl
MINMEA_PATH = third_party/minmea
MINIMP3_PATH = third_party/minimp3
BUILD       = build
# 「验证版」用独立的构建目录：默认版的 .o 和它互不污染，
# 不然改一个宏不会触发重编（make 不看编译选项是否变化）。
BUILD_VERIFY = build_verify

TARGET      = w2_firmware

# Windows 下可执行文件加 .exe
# 用纯 make 判断（$(OS) 由 Windows 环境注入），避免 $(shell bash -c '...')
# 在原生 mingw32-make 下因引号/管道解析失败而污染后续规则行。
ifeq ($(OS),Windows_NT)
EXE := .exe
else
EXE :=
endif

# ---- 公共包含路径（与硬件无关的层） ----
INC  = -I. \
       -Iapps -Iapps/watchface -Iapps/widgets -Iapps/audio \
       -Ihal -Ihal/drivers -Ihal/gnss \
       -I$(MINMEA_PATH)

# ---- 公共源文件（应用层 + HAL 接口 + 传感器 + GNSS + 音频） ----
APP_SRC = main.c \
          apps/input/w2_button.c \
          apps/diag/w2_key_probe.c \
          apps/watchface/w2_watchface.c \
          apps/watchface/w2_panel_oem.c \
          apps/watchface/w2_face_loader.c \
          apps/watchface/w2_faces.c \
          apps/watchface/w2_hand_loader.c \
          apps/watchface/w2_hands.c \
          apps/watchface/watchface_analog.c \
          apps/watchface/watchface_digital.c \
          apps/watchface/watchface_sport.c \
          apps/widgets/w2_widgets.c \
          apps/audio/w2_audio.c \
          hal/drivers/w2_bmi160.c \
          hal/drivers/w2_yas533.c \
          hal/drivers/w2_mt2511.c \
          hal/drivers/w2_touch_it7258.c \
          hal/drivers/w2_dbg.c \
          hal/gnss/w2_gnss.c \
          $(MINMEA_PATH)/minmea.c

.PHONY: all sim fetch clean verify _verify_bin
# 显式指定默认目标：验证版规则也在本文件里，别让 "第一个目标" 的隐式规则
# 把 `make`（不带参数）变成 `make verify`。
.DEFAULT_GOAL := all

# ============================================================================
# 目标 1：交叉编译到 MT2523（真机）
# ============================================================================
ARM_CFLAGS = -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 \
             -Os -ffunction-sections -fdata-sections -Wall -Wextra -fno-common

# W2 本板必需的板级开关（真机实测得出，见 docs/系统审查.md）：
#   W2_LCD_NO_IRQ        —— 不把 LCD 中断挂到 NVIC（PRIMASK 一直是 1，本来也不会触发）
#   W2_NO_SLEEP_MANAGER  —— 不注册 SDK 的睡眠句柄。本工程没有调度器、没初始化睡眠管理，
#                           这一步调用来自预编译库，没有任何用处，却要额外依赖一套
#                           未初始化的状态。
ARM_CFLAGS += -DW2_LCD_NO_IRQ -DW2_NO_SLEEP_MANAGER

# 屏幕自检模式（临时）：
#   W2_LCD_SELFTEST  —— 显示初始化后立刻整屏轮播 白/红/绿/蓝/黑，不再往下跑。
#   W2_DBG_STEP_MS=0 —— 关掉每阶段 1 秒的探针延时。探针任务已完成（LCD 全流程
#                       均已通过），留着它只会让开机多花 40 秒、把屏幕点亮推迟，
#                       白白增加观察难度。
#   W2_LCD_POWER_CYCLE —— 官方 power_on/off 模型（见 mt25x3_hdk_lcd.c 的
#                       bsp_lcd_init/update_screen）：init 收尾 power_off，每次
#                       送显前 power_on、送完 power_off，靠面板自刷新保持画面。
#                       这是 ATCI 实测「官方稳态显示组时钟全关/寄存器全 0」的
#                       根因，也是我们固件与官方结构上最大的差异。去掉即回退。
#   W2_LCD_POWER_OFF_SKIP_ULPS —— 可选：power_off 时只关 MTCMOS、不进 ULPS，
#                       绕开 display_dsi_deinit() 里两处无超时死等（DSI 未起波时
#                       会永久卡住）。默认不开，先按官方完整流程试。
# 注意：**不要**定义 W2_LCD_DP_OFFICIAL。
# 它会在 display_dsi_init() 之后把 0xA0480010 bit0 清 0，而这正是
# display_dsi_init() 第一行 `|= 0x1` 设置的"数据通路切到 DSI"位。
# 清掉它 = LCD 数据不走 DSI = 面板零响应（TE/FRAME_DONE/读ID 全部失败）。
# 当初清这一位的依据是"ATCI 实测官方运行时此位=0"，但后来证实那是在官方
# 显示模块断电状态下读的（该区寄存器本就全 0），是个假证据。
# 【2026-11-06】黑屏已解决，自检模式关闭，恢复真正的应用流程：
#   显示初始化 → 推一帧白（已验证可见）→ 自检报告 → 外设/传感器 → LVGL 表盘 → 主循环
# 当初打开 W2_LCD_SELFTEST 是因为"初始化全过但屏不亮"，需要一个不依赖 LVGL 的
# 最小可见画面来判断链路。现在链路已确认（白底 + 黑字 W2 HELLO 实测可见），
# 留着它只会让固件在自检结尾无限挂起、靠看门狗复位，永远进不了应用。
# 需要再回到诊断模式时，加回 -DW2_LCD_SELFTEST 即可。
# 【2026-11-08】真机确认电源键完全失效（长按被 PMU 硬件吞掉、短按收不到事件），
# 根因是 powerkey_pmu_init() 从未被调用 —— 它负责置 PWRHOLD 保持供电、并把
# PMU_RG_PKEY_LPEN 清零以关闭"长按硬件关机"。这两个 API 都在
# HAL_KEYPAD_FEATURE_POWERKEY 宏内，所以必须显式打开。
ARM_CFLAGS += -DW2_DBG_STEP_MS=0 -DW2_CLOCK_INIT -DW2_OFFICIAL_BOOT -DHAL_KEYPAD_FEATURE_POWERKEY

# 充电管理：hal_charger.c 的 charging_hw_init() 里 VBAT 过压阈值只有在
# 定义 HIGH_BATTERY_VOLTAGE_SUPPORT 时才是 4.4V 档（官方运行态 dump
# 0x8D=4.4V，对应 4.35V 高压电池）。不带这个宏会落到 4.3V 档，与官方
# 配置不一致。见 docs/官方充电配置逆向.md §1/§4。
ARM_CFLAGS += -DHIGH_BATTERY_VOLTAGE_SUPPORT

# ============================================================================
# 【显示管线方案总开关】W2_LCD_OFFICIAL_24BPP ?= 1
#
# 背景（真机实测 + 官方 SDK 例程对照）：
#   官方是「RGB565 图层输入 + 24bpp RGB888 输出」，565→888 由 LCD 硬件引擎
#   完成，CPU 不碰像素。见
#     third_party/linkit_sdk/project/mt2523_hdk/apps/display_drawing_image/src/display_demo.c
#     :100 roi.main_lcd_output = lcm_setting.main_lcd_output（24bpp）
#     :110 layer.color_format  = HAL_DISPLAY_LCD_LAYER_COLOR_RGB565
#   我们当年把面板设成 16bpp 导致 R/G 反相，才补了 lcd_pixels_fix() 逐像素
#   圆裁剪 + R/G 交换；g_buf 又在 .noncached_zidata，102400 个非缓存像素
#   读改写吃掉 430ms/帧（分段计时 word56），整帧 512ms ≈ 2fps。
#
# 这一组宏把四个量集中成一个开关，默认走官方新方案：
#   W2_LCD_OUTPUT_FMT   —— 0x20(24bpp RGB888) / 0x50(16bpp RGB565)
#   DCS 0x3A 命令字     —— 0x093A1500(0x09/24bpp) / 0x053A1500(0x05/16bpp)
#   W2_LCD_SWAP_RG      —— 0(CPU 不交换) / 1(CPU 逐像素 R/G 交换)
#   W2_LCD_CPU_PIXFIX   —— 不定义(flush 不调 lcd_pixels_fix) / =1(恢复调用)
#
#   =1（默认，本轮改法）：官方 24bpp
#       -DW2_LCD_OFFICIAL_24BPP=1 -DW2_LCD_SWAP_RG=0；不定义 W2_LCD_CPU_PIXFIX。
#   =0（回退到改之前可用的 16bpp + SWAP 版本）：
#       -DW2_LCD_OFFICIAL_24BPP=0 -DW2_LCD_SWAP_RG=1 -DW2_LCD_CPU_PIXFIX=1。
#
# 【一键回退命令】make 不跟踪编译选项变化，必须 clean 后重建：
#       make clean && make W2_LCD_OFFICIAL_24BPP=0
#       make verify W2_LCD_OFFICIAL_24BPP=0     # 验证版（命令行变量被子 make 继承）
#   一次跑完两个产物：
#       make clean && make W2_LCD_OFFICIAL_24BPP=0 && make verify W2_LCD_OFFICIAL_24BPP=0
#   回退产物仍落 build/w2_firmware.bin 与 build/w2_firmware_verify.bin。
#
# 注意：本组开关**不碰**五个板级宏（W2_LCD_NO_IRQ / W2_NO_SLEEP_MANAGER /
#       W2_DBG_STEP_MS=0 / W2_CLOCK_INIT / W2_OFFICIAL_BOOT），也不引入
#       W2_LCD_POWER_CYCLE（省电项 + 无超时死等风险，本轮不做）。
#       layer.color_format 始终为 RGB565，两种方案都不改。
# ============================================================================
W2_LCD_OFFICIAL_24BPP ?= 1

ifeq ($(W2_LCD_OFFICIAL_24BPP),1)
# 新方案：24bpp RGB888 输出 + RGB565 图层输入，硬件做 565→888。
# SWAP_RG=0 → lcd_pixels_fix() 里的交换分支不编入；
# 不定义 W2_LCD_CPU_PIXFIX → w2_lcd_flush() 里那句调用被 #if 剪掉，430ms 归零。
ARM_CFLAGS += -DW2_LCD_OFFICIAL_24BPP=1 -DW2_LCD_SWAP_RG=0
else
# 回退：旧的 16bpp RGB565 + CPU 逐像素圆裁剪/R-G 交换（改之前可用版本）。
ARM_CFLAGS += -DW2_LCD_OFFICIAL_24BPP=0 -DW2_LCD_SWAP_RG=1 -DW2_LCD_CPU_PIXFIX=1
endif

# ---- USB CDC-ACM 日志通道（2026-11-09 试开） ----
# W2_USB_LOG ?= 0 关闭（一条命令即可回退）：
#       make clean && make W2_USB_LOG=0 && make verify W2_USB_LOG=0
# 官方固件插线就枚举出 0E8D:0023 两个 COM 口；自研固件一直没编这段初始化。
# 打开后 main.c 在 w2_pmu_init() 之后强制 usb_init()（绕过 MT6385 读不到的
# is_vusb_ready），并在主循环持续调 usb_hisr() 维持枚举。
# 枚举结果落在自检报告 word65/66，不开串口也能从 BROM 读回判断。
W2_USB_LOG ?= 1
ifeq ($(W2_USB_LOG),1)
ARM_CFLAGS += -DW2_USB_LOG
endif

# 【熄屏/唤醒】W2_SLEEP_ENABLE ?= 1
# 无操作 10s 熄屏（背光 0 + 停 LVGL 定时器，面板自刷新保持画面），
# 任意按键唤醒（按键经 w2_btn_poll() 主循环轮询，熄屏时仍可触发）。
# STAT? 回读里的 slp= 字段可远程确认熄屏态。关掉：make W2_SLEEP_ENABLE=0
W2_SLEEP_ENABLE ?= 1
ifeq ($(W2_SLEEP_ENABLE),1)
ARM_CFLAGS += -DW2_SLEEP_ENABLE
endif

# ---- 低电静置充电门（W2_LOWBATT_GUARD）----
# 过放电池插 USB：全负载开机（208MHz 升频 + 背光 + 传感器轨常开）会把
# 充电电流拉穿硬件关机阈值 → 掉电 → BROM → 再开机 → 死循环，永远充不
# 进电（真机现象：USB 反复枚举几秒消失）。门在 w2_app_main() 最前面
# （板级初始化之前）：电压 <3500mV（或读不出）时进入极简充电循环
# （26MHz、屏不亮、仅 PMU+CDC+喂狗，STAT? 带 lowbatt=1），连续 3 秒
# ≥3500mV 软复位进全功能启动。门关闭时启动流程与旧版逐字节一致。
# 回退：make W2_LOWBATT_GUARD=0
W2_LOWBATT_GUARD ?= 1
ifeq ($(W2_LOWBATT_GUARD),1)
ARM_CFLAGS += -DW2_LOWBATT_GUARD
endif

# ---- 触摸（IT7258 裸机 polling 驱动）----
# 之前因为"刷入后设备反复回 BROM"被怀疑是它导致开机崩溃，加了宏门控默认关闭。
# 2026-11-25 复盘证明那是误判（PID 与 BROM 相同 + BROM 15s 超时 + 熄屏三者叠加），
# 触摸代码本身无罪。诊断口径：STAT? 的 tpbus/tpprobe/tprd/tpfl
#   tpbus=255   没探到 IT7258（未编译进来或器件不在位）
#   tpbus=0/2   探测到的 I2C 总线号
#   tpprobe     应答的器件数
#   tprd/tpfl   polling 读成功/失败次数
# 回退：make W2_TOUCH_ENABLE=0
W2_TOUCH_ENABLE ?= 0
ifeq ($(W2_TOUCH_ENABLE),1)
ARM_CFLAGS += -DW2_TOUCH_ENABLE
endif

# ---- Hub T3 邮箱数据链路轮询（W2_HUB_T3_ENABLE）----
# 2026-12-14：T3（hub 邮箱收发）已按官方反汇编实现到 w2_hub.c。
# 打开后 1Hz 主循环调 w2_hub_poll()：非阻塞，只读一次邮箱寄存器 0x180010C0，
# 无包立即返回；收包做 CRC 校验并记入 w2_hub_t3_stat() 快照（CDC HUBT3 看）。
# 主动下发 0x1090 查询/0x1091 配置由 CDC HUBT3 命令触发，不在这里做。
# 前置：hub 固件需先用 HUBDL 下发并启动；否则读回噪声，统计记 pkt_bad_hdr，
# 无副作用。回退：make W2_HUB_T3_ENABLE=0
W2_HUB_T3_ENABLE ?= 1
ifeq ($(W2_HUB_T3_ENABLE),1)
ARM_CFLAGS += -DW2_HUB_T3_ENABLE
endif

# ---- 充电动作隔离开关（W2_CHARGER_DISABLE）----
# 2026-11-25 真机定位结论：应用能完整启动到主循环，最后一次阶段号为 18
# （W2_ST_CHG_CFG_DONE），即 w2_charger_service_1hz() 第一次 apply_config
# 走完之后就复位。插着 USB（plugged=true）才走这条路，用电池不走 —— 与
# 41af217 记录的"满电 + USB 在位才复位循环"完全吻合。
#
# 打开本开关：service_1hz 直接返回，不探测、不配置、不 enable、不喂充电
# 看门狗。代价是充电完全不工作（电池靠硬件兜底小电流），但可以干净地验证
# "应用在没有充电动作时能否稳定运行 + USB 能否枚举"。
# 回退：make W2_CHARGER_DISABLE=0
W2_CHARGER_DISABLE ?= 0
ifeq ($(W2_CHARGER_DISABLE),1)
ARM_CFLAGS += -DW2_CHARGER_DISABLE
endif

# ---- 低电流启动实验（W2_LOW_CURRENT_BOOT）----
# 2026-11-25：原厂镜像能稳定启动、自研镜像在 BROM 循环，唯一变量是电池
# 供电状态（同一份代码 11-12 曾真机跑通）。开机背光 60% + 传感器轨 + 充电
# 动作叠加，弱电时会掉电复位。打开本开关后背光保持熄灭，配合
# W2_CHARGER_DISABLE=1 做启动电流二分。仅用于定位，不作发布配置。
W2_LOW_CURRENT_BOOT ?= 0
ifeq ($(W2_LOW_CURRENT_BOOT),1)
ARM_CFLAGS += -DW2_LOW_CURRENT_BOOT
endif

# ---- 诊断开关（默认全关，需要时再逐条打开） ----
# W2_BOOT_REPORT  —— 开机自检报告：写 flash（0x08380000 起）记录构建指纹、
#                    各外设 init 结果、I2C 扫描位图、PMU 快照、LVGL 单次 flush
#                    历史最大耗时（word46）、电池首次 mV/百分比（word47/48）。
#                    打开代价：开机多做 6~7 次 flash 擦写 + 全总线 GPIO 位翻转
#                    I2C 扫描 + 推一整屏白，肉眼可见地把"屏亮起来"推迟几秒。
#                    默认关闭的理由是 bring-up 已结束：这些数现在屏上直接能看。
#                    关闭时：不开机白屏（改推黑，避免白闪），其余功能完全一样。
# W2_LCD_DIAG_TL  —— 每次 flush 后在 flash 里记一组 DSI/PHY 时间序列
#                    （t=0/+1/+20/+200ms）。**内部有 221ms 阻塞延时**，
#                    打开后刷新率会被压到 4fps 左右，只在查 DSI 卡死时用。
# ARM_CFLAGS += -DW2_BOOT_REPORT
# ARM_CFLAGS += -DW2_LCD_DIAG_TL

# 供 `make verify` 追加定义用（默认空，不影响默认构建）
ARM_EXTRA_CFLAGS ?=
ARM_CFLAGS += $(ARM_EXTRA_CFLAGS)

# 按键链诊断：屏上左下角叠一小块字（PMU 原始电平 K / 事件数 E / 主循环 Hz）。
# 用来定位"按了没反应"到底卡在哪一环：读不到键、采样漏掉、还是下游没效果。
# 2026-11-06：已确认读取正常（K 会随按键变化），但事件数不增 ——
# 根因是主循环一轮比一次按键还长。改用边沿即认后代码已修，
# 但整屏刷新速度这个问题还留着，诊断角标暂时关掉以免挡住表盘。
# ARM_CFLAGS += -DW2_BTN_DIAG

# 电源键引脚探测版：屏幕画成 PMU 电源键状态表。
# 2026-11-06 已确认按键是 PMU 硬件电源键（不是 GPIO），结论已落到
# hal/w2_hal.h 的 w2_key_power_pressed()，所以这个宏平时关掉；
# 以后要复查按键读数，再加回来即可。
# ARM_CFLAGS += -DW2_KEY_PROBE

# 源码里统一写 #include "lvgl/lvgl.h"（与 PC 仿真的 port/sim/lvgl/lvgl.h 同构），
# 所以头文件搜索路径要放 LVGL 仓库的【父目录】，即 third_party/，
# 而不是 LVGL 仓库自身（-Ithird_party/lvgl 会让 "lvgl/lvgl.h" 找不到）。
#
# 注意 $(dir) 的坑：$(dir third_party/lvgl/) 返回的仍是 "third_party/lvgl/"
# （末尾斜杠本身就算作最后一级目录），必须先去尾斜杠再取 dir。
LVGL_PATH_NOSLASH = $(patsubst %/,%,$(LVGL_PATH))
LVGL_INC_ROOT     = $(patsubst %/,%,$(dir $(LVGL_PATH_NOSLASH)))

# ---- linkit_sdk 的真实目录布局（已按 zhcg/linkit_sdk 实测核对）----
# 注意几个和历史假设不一样的地方：
#   * HAL 头在 driver/chip/inc（不是 driver/inc）
#   * hal_pmu.h 在 driver/chip/mt2523/inc
#   * 本 SDK 是 FreeRTOS 版，没有 mtk_os.h（kernel/rtos/include 也不存在）
#   * 蓝牙库在 prebuilt/middleware/MTK/bluetooth/lib
#   * 链接脚本叫 flash.ld，放在 CMSIS 的 linkerscript/gcc/default 下
SDK_INC_COMMON = $(SDK_PATH)/driver/chip/inc \
                 $(SDK_PATH)/driver/chip/mt2523/inc \
                 $(SDK_PATH)/driver/CMSIS/Device/MTK/mt2523/include \
                 $(SDK_PATH)/driver/CMSIS/Include

SDK_INC_RTOS   = $(SDK_PATH)/kernel/rtos/FreeRTOS/Source/include \
                 $(SDK_PATH)/kernel/rtos/FreeRTOS/Source/portable/GCC/ARM_CM4F \
                 $(SDK_PATH)/kernel/service/inc

SDK_INC_BT     = $(SDK_PATH)/middleware/MTK/bluetooth/inc \
                 $(SDK_PATH)/prebuilt/middleware/MTK/bluetooth/inc

# FreeRTOSConfig.h 是"每个 app 一份"的，SDK 里没有全局的。
# 默认借用 SDK 自带的 audio_mp3_play 示例（同为 2523 + 音频场景），可按需覆盖。
FREERTOS_CONF_INC ?= $(SDK_PATH)/project/mt2523_hdk/apps/audio_mp3_play/inc

ARM_INC = $(INC) \
          -I$(LVGL_INC_ROOT) \
          -DLV_CONF_INCLUDE_SIMPLE \
          $(addprefix -I,$(SDK_INC_COMMON)) \
          $(addprefix -I,$(SDK_INC_RTOS)) \
          $(addprefix -I,$(SDK_INC_BT)) \
          -I$(SDK_PATH)/middleware/MTK \
          -I$(FREERTOS_CONF_INC) \
          -I$(MINIMP3_PATH) \
          -DW2_AUDIO_USE_MINIMP3 \
          -DLOG_POOL_ITEMS=128 \
          -DSYSLOG_QUEUE_LENGTH=512 \
          -DLOG_QUEUE_WAITING_TIME=20 \
          -I$(USB_DEMO) -I$(USB_DEMO_INC) \
          -D__MTK_TARGET__

# ---- 官方 USB CDC-ACM 栈（可读日志通道）----
# 来自 SDK 自带例程 project/mt2523_hdk/hal_examples/usb_cdc_demo，
# 文档明确标注 "The project runs without FreeRTOS"，正好匹配本工程。
# 例程把整套 USB 栈自包含在 src/usb_demo/ 下，不依赖 middleware/MTK/usb。
USB_DEMO     = $(SDK_PATH)/project/mt2523_hdk/hal_examples/usb_cdc_demo/src/usb_demo
USB_DEMO_INC = $(SDK_PATH)/project/mt2523_hdk/hal_examples/usb_cdc_demo/inc
USB_SRC      = $(USB_DEMO)/usb.c \
               $(USB_DEMO)/usb_custom.c \
               $(USB_DEMO)/usb_main.c \
               $(USB_DEMO)/usb_resource.c \
               $(USB_DEMO)/usbacm_drv.c

# 上面三个 syslog 配置项：kernel/service/src/syslog.c 直接使用，但公开仓库里
# 没有任何地方定义它们（官方工程是每个 app 的 task_def.h 提供）。
# 这里按 mt2523 常见规模给出：128 个日志缓冲块 / 512 深度队列 / 20ms 等待。
# 若实际项目对 RAM 敏感，优先调小 LOG_POOL_ITEMS。

SDK_LDSCRIPT = $(SDK_PATH)/driver/CMSIS/Device/MTK/mt2523/linkerscript/gcc/default/flash.ld
SDK_LIBDIR   = $(SDK_PATH)/prebuilt/middleware/MTK/bluetooth/lib

ARM_PORT = port/linkit/w2_port_linkit.c \
           port/linkit/w2_cache.c \
           port/linkit/w2_usb_cmd.c \
           port/linkit/w2_gnss_port.c \
           port/linkit/w2_audio_port.c \
           port/linkit/w2_entry.c \
           port/linkit/w2_syscalls.c \
           port/linkit/w2_platform.c \
           hal/drivers/w2_hub.c \
           hal/drivers/w2_charger.c \
           hal/drivers/w2_wifi_probe.c \
           hal/drivers/w2_lcd_nt35350.c

# 启动代码 + 系统初始化（缺了它们链接会因为找不到 Reset_Handler 入口，
# 把 --gc-sections 打开后整个应用都会被当垃圾回收，产出一个几百字节的假镜像）
SDK_STARTUP = $(SDK_PATH)/driver/CMSIS/Device/MTK/mt2523/Source/GCC/startup_mt2523.s
SDK_SYSTEM  = $(SDK_PATH)/driver/CMSIS/Device/MTK/mt2523/Source/system_mt2523.c

# LVGL 8.x 源码用 find 收集，避免漏列
LVGL_SRC := $(shell find $(LVGL_PATH)/src -name '*.c' 2>/dev/null)

# FreeRTOS 内核（只取 GCC/ARM_CM4F 这一套移植层，不能整个 portable/ 目录全收，
# 否则会把 IAR/Keil/RVDS 的移植文件一起编进来）
RTOS_SRC = $(wildcard $(SDK_PATH)/kernel/rtos/FreeRTOS/Source/*.c) \
           $(SDK_PATH)/kernel/rtos/FreeRTOS/Source/portable/GCC/ARM_CM4F/port.c \
           $(SDK_PATH)/kernel/rtos/FreeRTOS/Source/portable/MemMang/heap_4.c

# SDK 预编译库：HAL 核心 + 蓝牙栈（A2DP 依赖 libbt）
SDK_LIBDIRS = -L$(SDK_PATH)/prebuilt/driver/chip/mt2523/lib \
              -L$(SDK_PATH)/prebuilt/middleware/MTK/bluetooth/lib
SDK_LIBS    = -lhal_core_CM4_GCC -lbt_a2dp -lbt

# SDK 芯片级 HAL 源码（hal_gpio.c / hal_uart.c / hal_nvic.c(含 isrC_main) …）
# 预编译库 libhal_core 里只有一部分，其余必须从源码编。
SDK_HAL_SRC := $(wildcard $(SDK_PATH)/driver/chip/mt2523/src/*.c)

# SDK 内核服务（syslog / exception_handler……）：
# platform_assert、vprint_module_log、print_module_log 等都定义在这里，
# hal_log.c 与 FreeRTOS 的 tasks.c 都依赖它们。
SDK_SERVICE_SRC := $(wildcard $(SDK_PATH)/kernel/service/src/*.c)

ARM_SRCS = $(APP_SRC) $(ARM_PORT) $(SDK_SYSTEM) $(RTOS_SRC) $(SDK_HAL_SRC) $(SDK_SERVICE_SRC) $(SDK_STARTUP) $(LVGL_SRC) $(USB_SRC)
ARM_OBJS = $(patsubst %.s,$(BUILD)/arm_%.o,$(patsubst %.c,$(BUILD)/arm_%.o,$(ARM_SRCS)))

all: $(BUILD)/$(TARGET).bin

# ============================================================================
# 目标 1b：「验证版」构建 —— 与默认版**只差一个** -DW2_BOOT_REPORT
#
# 为什么要它：默认镜像把开机自检报告整段编掉了，上机后就没法回答
# "帧同步到底生效没有 / 电量读到多少 / LVGL 堆稳不稳"——而那恰恰是决定
# 下一步要不要推翻时基方案的依据，等于白刷一次机。
#
# 严格边界（改这里请三思）：
#   · 只加 -DW2_BOOT_REPORT；
#   · W2_LCD_NO_IRQ / W2_NO_SLEEP_MANAGER / W2_DBG_STEP_MS=0 /
#     W2_CLOCK_INIT / W2_OFFICIAL_BOOT 全部原样继承；
#   · **不打开 W2_LCD_DIAG_TL** —— 它每帧 221ms 阻塞，会把刷新率重新压回
#     4fps，验证版的目的一（看刷新率）当场作废；
#   · 产物落 build_verify/，复制成 build/w2_firmware_verify.bin，
#     **不覆盖** 默认版 build/w2_firmware.bin。
#
# 注意：两套配置用各自的 BUILD 目录，因为 make 不跟踪编译选项变化，
# 共用一个目录会出现"改了宏却不重编"的假成功。
# ============================================================================
VERIFY_CFLAGS = -DW2_BOOT_REPORT

verify:
	@$(MAKE) --no-print-directory BUILD=$(BUILD_VERIFY) \
	    ARM_EXTRA_CFLAGS="$(VERIFY_CFLAGS)" _verify_bin
	@mkdir -p $(BUILD)
	@cp $(BUILD_VERIFY)/$(TARGET).bin $(BUILD)/$(TARGET)_verify.bin
	@echo "[verify] output : $(BUILD)/$(TARGET)_verify.bin"
	@echo "[verify] defs   : $(VERIFY_CFLAGS)  (other macros same as default)"

# 内部目标：由上面的子 make 以 BUILD=build_verify 展开，产出 build_verify/*.bin
_verify_bin: $(BUILD)/$(TARGET).bin

$(BUILD)/arm_%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(ARM_CFLAGS) $(ARM_INC) -c $< -o $@

$(BUILD)/arm_%.o: %.s
	@mkdir -p $(dir $@)
	$(CC) $(ARM_CFLAGS) $(ARM_INC) -c $< -o $@

$(BUILD)/$(TARGET).elf: $(ARM_OBJS)
	$(CC) $(ARM_CFLAGS) -Wl,--gc-sections \
	    -Wl,--no-warn-rwx-segments \
	    -nostartfiles \
	    -T$(SDK_LDSCRIPT) $^ \
	    $(SDK_LIBDIRS) $(SDK_LIBS) -o $@
	$(SIZE) $@

$(BUILD)/$(TARGET).bin: $(BUILD)/$(TARGET).elf
	$(OBJCOPY) -O binary $< $@

# ============================================================================
# 目标 2：PC 仿真（自包含，立即能编译运行）
# ============================================================================
SIM_CFLAGS = -DW2_SIM -O0 -g -Wall

# MinGW/Windows 的 CRT 没有 POSIX 的 timegm()（minmea.c 用到），
# 对应函数是 _mkgmtime()。这里做宏映射，而不是改 third_party 里的
# minmea.c —— 否则 `make fetch` 重新拉取时补丁会被覆盖。
ifeq ($(OS),Windows_NT)
SIM_CFLAGS += -Dtimegm=_mkgmtime
endif

SIM_INC    = $(INC) -Iport/sim
SIM_PORT   = port/sim/mock_hal.c \
             port/sim/w2_gnss_sim.c \
             port/sim/w2_audio_sim.c \
             port/sim/sim_main.c
SIM_SRCS   = $(APP_SRC) $(SIM_PORT)
SIM_OBJS   = $(patsubst %.c,$(BUILD)/sim_%.o,$(SIM_SRCS))

sim: $(BUILD)/w2_sim$(EXE)

$(BUILD)/sim_%.o: %.c
	@mkdir -p $(dir $@)
	$(CC_HOST) $(SIM_CFLAGS) $(SIM_INC) -c $< -o $@

$(BUILD)/w2_sim$(EXE): $(SIM_OBJS)
	$(CC_HOST) $^ -o $@ -lm

# 运行仿真
run-sim: sim
	$(BUILD)/w2_sim$(EXE)

# ============================================================================
# 目标 3：拉取依赖
# ============================================================================
fetch:
	bash scripts/fetch_deps.sh

clean:
	rm -rf $(BUILD) $(BUILD_VERIFY)
