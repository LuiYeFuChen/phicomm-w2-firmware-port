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
          apps/watchface/w2_watchface.c \
          apps/watchface/w2_panel_oem.c \
          apps/watchface/watchface_digital.c \
          apps/watchface/watchface_sport.c \
          apps/widgets/w2_widgets.c \
          apps/audio/w2_audio.c \
          hal/drivers/w2_bmi160.c \
          hal/drivers/w2_yas533.c \
          hal/drivers/w2_mt2511.c \
          hal/gnss/w2_gnss.c \
          $(MINMEA_PATH)/minmea.c

.PHONY: all sim fetch clean

# ============================================================================
# 目标 1：交叉编译到 MT2523（真机）
# ============================================================================
ARM_CFLAGS = -mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 \
             -Os -ffunction-sections -fdata-sections -Wall -Wextra -fno-common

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
          -DLOG_QUEUE_WAITING_TIME=20

# 上面三个 syslog 配置项：kernel/service/src/syslog.c 直接使用，但公开仓库里
# 没有任何地方定义它们（官方工程是每个 app 的 task_def.h 提供）。
# 这里按 mt2523 常见规模给出：128 个日志缓冲块 / 512 深度队列 / 20ms 等待。
# 若实际项目对 RAM 敏感，优先调小 LOG_POOL_ITEMS。

SDK_LDSCRIPT = $(SDK_PATH)/driver/CMSIS/Device/MTK/mt2523/linkerscript/gcc/default/flash.ld
SDK_LIBDIR   = $(SDK_PATH)/prebuilt/middleware/MTK/bluetooth/lib

ARM_PORT = port/linkit/w2_port_linkit.c \
           port/linkit/w2_gnss_port.c \
           port/linkit/w2_audio_port.c \
           port/linkit/w2_entry.c \
           port/linkit/w2_syscalls.c \
           port/linkit/w2_platform.c \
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

ARM_SRCS = $(APP_SRC) $(ARM_PORT) $(SDK_SYSTEM) $(RTOS_SRC) $(SDK_HAL_SRC) $(SDK_SERVICE_SRC) $(SDK_STARTUP) $(LVGL_SRC)
ARM_OBJS = $(patsubst %.s,$(BUILD)/arm_%.o,$(patsubst %.c,$(BUILD)/arm_%.o,$(ARM_SRCS)))

all: $(BUILD)/$(TARGET).bin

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
	rm -rf $(BUILD)
