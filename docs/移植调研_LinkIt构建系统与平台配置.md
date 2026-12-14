# LinkIt SDK 构建系统与平台配置整理（DeepWiki）

> 来源：DeepWiki 对 `robbie-cao/mt7687` 仓库（LinkIt SDK 公开镜像）的自动文档化，2026-11-24 抓取。
> 用途：补齐自研 Makefile 之外的官方构建体系知识，理解 `.config` / `build.sh` / `.rule.mk` / `board.mk` / `chip.mk`。
> URL：https://deepwiki.com/robbie-cao/mt7687

---

## 1. 构建系统三大件

| 组件 | 文件 | 职责 |
|---|---|---|
| 配置 | `.config` | 定义固件版本、工具链路径、链接脚本选择 |
| 构建脚本 | `build.sh` | CLI 入口，编排整个构建流程 |
| 编译规则 | `.rule.mk` | make 编译规则、归档静态库 |

### 1.1 `.config` 关键机制
- 用 `uname` 探测宿主 OS，选择 `CROSS_COMPILE` 并拼出 `BINPATH`：
  - Windows(MinGW/Cygwin)：`tools/gcc/win/gcc-arm-none-eabi/bin`
  - macOS：`tools/gcc/mac/gcc-arm-none-eabi/bin`
  - Linux：`tools/gcc/linux/gcc-arm-none-eabi/bin`
- `BUILD_TYPE` → 链接脚本映射：
  - `boot_loader` → bootloader ld
  - `rtos_wo_fota` → `flash.ld`
  - `rtos_full_fota` → `flash.ld`
  - `rtos_separate_fota` → `flash.ld` + `flash_mbin.ld` + `flash_ubin.ld`（`SEPARATE_BUILD=1`，多镜像）
  - `ram_debug` → `ram.ld`
- 日志：`ERR_LOG=$(OUTPATH)/err.log`、`BUILD_LOG=$(OUTPATH)/build.log`

### 1.2 `build.sh` CLI
```
./build.sh <board> <project>            # 标准构建
./build.sh <board> <project> bl         # 带 bootloader
./build.sh clean                        # 清整个 out/
./build.sh <board> clean                # 清某板
./build.sh list                         # 列出可用项目
-o=<option>   传给 make（如 -o=-j1）
-f=<file>     覆盖 feature.mk
```
- `target_check()` 校验 board/project 组合，导出 `TARGET_PATH` 和 `OUT=out/<board>/<project>`。
- feature makefile 变更检测：把当前 feature.mk 拷到 `$OUT/obj/.../tmp.mk`，下次 build diff，变了就清输出目录。
- 构建流程：校验 → feature 配置 → 建目录 → build_time.log → `make -C $TARGET_PATH BUILD_DIR=$OUT/obj OUTPATH=$OUT` → 归档 lib/ 和 log/ → 汇总状态。
- bootloader 流程：备份 `TARGET_PATH` 到 `CM4_TARGET_PATH_BAK`，用 `BL_MAIN_PROJECT` 参数先编 bootloader，再恢复路径编主 CM4 固件。

### 1.3 `.rule.mk`
- MinGW 下对 chip driver 和 mbedTLS 强制 `-j1`（`.rule.mk1-5`），避免并行编译问题。
- 静态库归档：`$(AR) -r $(OUTPATH)/$@ $(C_OBJS) $(S_OBJS)`，逐模块记录 `MODULE BUILD xxx PASS/FAIL`。

### 1.4 构建产物结构
```
out/<board>/<project>/
├── obj/          .o（按模块路径组织）
├── lib/          *.a
├── log/          build.log / err.log / build_time.log
├── autogen/
├── <project>.bin
├── <project>.elf   ← 带符号，逆向/调试用
└── <project>.map   ← 内存布局与符号地址
```

---

## 2. 平台配置：board.mk / chip.mk

两级层次：**先板级、后芯片级**。板级配置很薄，芯片级很重。

### 2.1 MT2523 HDK board.mk（`config/board/mt2523_hdk/board.mk`）
```make
CFLAGS += -DLXR_NVDM_SUP
CFLAGS += -I$(SOURCE_DIR)/middleware/MTK/nvdm/inc
CFLAGS += -I$(SOURCE_DIR)/driver/board/mt25x3_hdk/lcd
CFLAGS += -I$(SOURCE_DIR)/driver/board/component/common
CFLAGS += -I$(SOURCE_DIR)/driver/board/component/lcm/ST7789H2
CFLAGS += -I$(SOURCE_DIR)/driver/board/mt25x3_hdk/keypad/inc
```
> 对照 W2：官方 HDK 用的是 ST7789H2 LCM，而 W2 是 NT35350——这正是记忆里「板级配置与官方 HDK 不符」的来源。

### 2.2 chip.mk 要点（`config/chip/mt2523/chip.mk`，508 行）
工具链变量：`AR/CC/CXX/OBJCOPY/SIZE/OBJDUMP = $(BINPATH)/arm-none-eabi-*`
```make
ALLFLAGS  = -mlittle-endian -mthumb -mcpu=cortex-m4
FPUFLAGS  = -fsingle-precision-constant -mfpu=fpv4-sp-d16 -mfloat-abi=hard
CFLAGS   += $(ALLFLAGS) $(FPUFLAGS) -ffunction-sections -fdata-sections -fno-builtin
CFLAGS   += -gdwarf-2 -Os -fno-strict-aliasing -fno-common
CFLAGS   += -Wimplicit-function-declaration -Wall \
            -Werror=uninitialized -Wno-error=maybe-uninitialized -Werror=return-type
CFLAGS   += -std=gnu99 -Wno-switch -DPCFG_OS=2 -D_REENT_SMALL
```

**MT2523 传感器 feature flags**（与 W2 传感器链直接相关）：

| Flag | 取值 | 驱动路径 |
|---|---|---|
| `MTK_SENSOR_ACCELEROMETER_USE` | `BMA255` / `BMI160` | `driver/board/component/mems` |
| `MTK_SENSOR_MAGNETIC_USE` | `YAS533` | `driver/board/component/mems` |
| `MTK_SENSOR_BAROMETER_USE` | `BMP280` | `driver/board/component/mems` |
| `MTK_SENSOR_PROXIMITY_USE` | `CM36672` | `driver/board/component/mems` |
| `MTK_SENSOR_BIO_USE` | `MT2511` | `driver/board/component/biosensor` |
| `FUSION_PEDOMETER_USE` | `M_INHOUSE_PEDOMETER` | `middleware/MTK/sensor_subsys/lib/fusion_algo` |
| `FUSION_HEART_RATE_MONITOR_USE` | `M_INHOUSE_HEART_RATE_MONITOR` | 同上 |
| `FUSION_SLEEP_TRACKER_USE` | `M_INHOUSE_SLEEP_TRACKER` | 同上 |

> 启示：官方 SDK 的计步/心率/睡眠算法本来就有闭源 lib（`fusion_algo`），走 sensor_subsys 中间件。自研路线目前是直接读 BMI160，没走这套——若传感器 hub 打通后想要算法，可从这里评估。

**调试 feature flags**：`MTK_DEBUG_LEVEL`（error/warning/info/none）、`MTK_HEAP_GUARD_ENABLE`、`MTK_HEAP_SIZE_GUARD_ENABLE`、`MTK_CODE_COVERAGE_ENABLE`（切 `arm-none-eabi-cov-*`）、`MTK_OS_CPU_UTILIZATION_ENABLE`（CLI `os 2`）。

---

## 3. 软件分层架构（directory-to-layer）

| 层 | 目录 | 说明 |
|---|---|---|
| Application | `project/<board>/apps/` | 示例工程、用户应用 |
| Middleware(MTK) | `middleware/MTK/` | nvdm / minicli / **fota** / minisupp / smtcn / iperf |
| Middleware(3rd) | `middleware/third_party/` | lwip / mbedtls / httpclient / mqtt / cjson / fatfs |
| HAL | `driver/inc/` | 公共 HAL 接口定义 |
| BSP | `driver/board/<board>/` | 板级实现：GPIO 配置、传感器驱动、WiFi 适配 |
| Chip Drivers | `driver/chip/<chip>/` | SoC 底层驱动、电源管理 |
| CMSIS | `driver/CMSIS/` | Cortex-M 标准接口、DSP |
| Kernel | `kernel/rtos/FreeRTOS/` | 调度、同步 |
| Kernel Services | `kernel/service/` | syslog、CPU 占用、tracing |

- HAL 接口在 `driver/inc/`，实现在 `driver/chip/<chip>/src/`，由工程里的 `hal_feature_config.h` 控制。
- `FreeRTOSConfig.h` 路径在构建时设为 `FREERTOS_CONFIG_PATH=$PWD/project/<board>/apps/<project>/inc`。
- 扩展点：自定义 HAL 驱动、板级代码覆盖 BSP、中间件 module.mk、传感器驱动 `driver/board/component/mems/`、融合算法库、FreeRTOS task。

---

## 4. 工具链版本陷阱（重要）

- 官方 SDK 文档指出 **MT2523 构建要求 GCC ARM 4.8**，因为 4.9+ 的 LTO 不兼容；MT7687/7697 可用 5.4。
- W2 自研 Makefile 用的是 `arm-none-eabi-gcc 13.3.0`（`/c/w2tc-arm/mingw64/bin`）+ 自写规则，**已绕开**官方 SDK 的 LTO 限制，2026-11-24 在新工作区验证编译通过且产物 hash 与旧环境一致。
- 若日后要引入官方 SDK 的模块（如 `fusion_algo` 闭源 lib），需先确认其与 13.3.0 的 ABI/LTO 兼容性。

---

## 参考链接
- https://deepwiki.com/robbie-cao/mt7687 （总览）
- https://deepwiki.com/robbie-cao/mt7687/2-getting-started
- https://deepwiki.com/robbie-cao/mt7687/3-build-system-architecture
- https://deepwiki.com/robbie-cao/mt7687/4-platform-configuration
- https://deepwiki.com/robbie-cao/mt7687/5-software-architecture
