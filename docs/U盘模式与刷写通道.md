# U盘模式 与 刷写通道

> 本文回答两个问题：**官方 U 盘模式有没有写进移植固件**、**刷进去的固件能不能让刷写端口一直开着**。
> 所有结论都标注了证据来源（SDK 源码行 / 实测编译结果 / datasheet 引用），未确认的地方明确写"未确认"。

---

## 一、先把三个"通道"分清楚

混在一起谈会得出错误结论。W2 上实际存在三条互不相干的路：

| 通道 | 谁在跑 | 进入条件 | 我们能不能控制 |
| --- | --- | --- | --- |
| **A. BootROM 下载模式**（MTKClient / DA / IoT Flash Tool） | 芯片内 BootROM，**固件之前** | 上电瞬间 `GPIO_B2` 为低，或 USB 插入自动检测 | ❌ 固件管不了，只能在重启前把引脚拉低 |
| **B. 官方 U 盘模式**（USB 大容量存储） | 主固件（FreeRTOS） | 隐藏手势：**点版本号 8 下** | ✅ 完全由固件决定，想常开就常开 |
| **C. 官方 FOTA 包更新** | bootloader（`bl_fota.c`） | 文件系统根目录出现 `FOTA.bin` + 校验通过 | ✅ 源码在公开 SDK 里 |

其中 **B 和 C 是配套的**：B 让你把 `FOTA.bin` 丢进去，C 在下次启动时把它刷进分区。
`<固件导出目录>/fota_watch_cof` 正是这条链的清单：

```
emmc_data.bin 23327c41a4295c5c928ac351906ef65c
fota_cfg      b692bbb171f362dd122a3938b46e83dc
gnss.bin      bfc681dc85ff71d7487413538e2d9bc0
FOTA.bin      ca8abec5ef4259591526a4040dc17b6e
```

同目录的 `update_bak` 内容只有 `RSOK`，是这条流程留下的标记文件。

---

## 二、问题一：官方 U 盘模式写进去了吗？

**没有。** 移植工程里 USB 相关代码为 **0 行**：

```
grep -rilE "usb|msc|mass.?storage" --include=*.c --include=*.h W2-firmware-port/（排除 third_party）
→ 无匹配
```

### 2.1 但 SDK 里是完整实现，不是"要自己写 SCSI"

这点容易误判。`linkit_sdk` 的 USB 中间件（`middleware/MTK/usb/`，6346 行）里有一套完整的大容量存储栈：

```
src/_common/usb.c usb_main.c usb_resource.c usb_custom.c     ← 协议栈核心 / EP0 / 描述符
src/msc/usbms_adap.c usbms_drv.c usbms_state.c usbms_msdc.c  ← BOT 协议 / SCSI 状态机 / 介质驱动
src/cdc/usbacm_drv.c usbacm_adap.c                            ← CDC-ACM（虚拟串口，备用通道）
```

介质驱动直接落到 eMMC 原始扇区，**不需要固件里有文件系统**：

```c
// middleware/MTK/usb/src/msc/usbms_msdc.c:48
static bool usbms_read_msdc(void *data, uint32_t LBA, uint16_t sec_len)
{
    status = hal_sd_read_blocks(USBMS_MSDC_PORT, data, LBA, sec_len);
```

`hal_sd.h` 明确写着支持 SD/eMMC 两种介质，而工程用的 `hal_feature_config.h` 里
`HAL_SD_MODULE_ENABLED` 已经是开着的。所以 FAT 是**电脑那边**解析的，固件只管搬扇区 ——
这跟"要在 MCU 里塞一个 FATFS"是两件难度完全不同的事。

### 2.2 实测：整套栈能编过（踩了一个坑）

**踩的坑**：第一遍按默认 flag 编译，10 个文件全部"零错误"。看体积才发现前 4 个是 **0 字节**：

```
   text    data     bss   filename
      0       0       0   usb.o
      0       0       0   usb_main.o        ← 整个文件被 #ifdef MTK_USB_DEMO_ENABLED 包住
```

"零错误"只是"什么都没编"。补上官方开关后才是真编译。

**官方配方**（来自 `middleware/MTK/usb/module.mk` + `config/chip/mt2523/chip.mk`）：

| 项 | 值 | 来源 |
| --- | --- | --- |
| `MTK_USB_DEMO_ENABLED` | 定义 | `chip.mk:77` |
| `MTK_USB_BOOT_MSC` | 定义 | `chip.mk:97` |
| `__USB_MASS_STORAGE_ENABLE__` | 定义 | `usb/module.mk:56` |
| `HAL_USB_MODULE_ENABLED` | 已在 `hal_feature_config.h:90` | 无需重复加 |
| `USB_TASK_NAME / STACKSIZE / PRIO / QUEUE_LENGTH` | `"USB" / 4096 / TASK_PRIORITY_HIGH / 500` | `project/.../iot_sdk_demo/inc/task_def.h:207` |
| `-include syslog.h` | 必需 | `usb_main.c` 用了 `LOG_D(hal,...)` 却没包含 `syslog.h`，不补就是 `implicit declaration of function 'LOG_D'` |

补齐后 10 个文件全部产出真实代码，合计约 **11.5 KB text**（`usb.o` 另有 33 KB data，是描述符与端点缓冲）：

```
   text   data    bss  filename
   1787  33280   1558  usb.o
    875      0     20  usb_main.o
   1139      0   1132  usb_resource.o
    226     36      0  usb_custom.o
   2669      0    348  usbacm_drv.o
    988      0      0  usbacm_adap.o
   1090      0    120  usbms_drv.o
   2100     70      5  usbms_state.o
    272     52      0  usbms_adap.o
    228     36      0  usbms_msdc.o
```

### 2.3 真正的拦路虎不是代码，是架构

USB 栈是 **FreeRTOS 任务模型**：`usb_boot_init()` → `usb_task_init()` → `xTaskCreate(usb_task_main)`，
ISR 通过 `xQueueSendFromISR` 投消息给任务。

而现在的移植固件是**裸机 superloop**，全工程搜不到 `vTaskStartScheduler`：

```c
// port/linkit/w2_entry.c 现状
int main(void) { w2_app_main(); ... }        // 直接进 for(;;)，调度器从未启动
```

FreeRTOS 源码虽然在链接里，但因为没人启动调度器，任务创建了也不会被调度 ——
**链接能过，运行是死的**。这是接 U 盘模式前必须先解决的事。

### 2.4 剩下的链接缺口（已定位，量很小）

`nm -u` 扫过这 10 个对象，真正工程里没有的只有以下几类（其余都是对象之间互相引用）：

| 符号 | 归属 | 状态 |
| --- | --- | --- |
| `hal_sd_init / read_blocks / write_blocks / get_capacity` | `hal_sd.c` | ✅ 已在构建里，因 `--gc-sections` 无人引用被回收，接上即活 |
| `pmu_get_usb_input_status` | `hal_pmu_wrap_interface.c` | ✅ 同上 |
| `usb_hisr` | `hal_usb.c` | ✅ 同上 |
| `MASS_STORAGE_USE_MSDC_PORT_NUMBER` | 项目 `msdc_custom_config.h` | ✅ **已定义 = 0（MSDC0）**，且该头已在 include path 内，无需自行定义（见 `docs/未确认项分析.md` §2） |

---

## 三、问题二：刷进去能保持刷写端口一直打开吗？

分通道回答。

### 3.1 BootROM 下载口 —— **不能"保持打开"**

它是 BootROM 里的代码，在 `main()` 之前跑完就交棒。固件一旦启动，BROM 已经不在了，
不存在"留一个口子"这回事。每次进下载模式都要重新满足条件：

> Flash download mode. ... For USB, there are two methods to trigger the download flow −
> **USB auto detection by USB plug-in** or **pulling the pin GPIO_B2 to low**.
> —— MT2523 Datasheet v1.9 §1

**但可以做到"随时一键回去"**：固件把 `GPIO_B2` 拉低，然后主动触发复位。
重启后 BROM 看到 strap 为低，直接进下载模式。SDK 提供了所需要的两半：

```c
hal_gpio_init(HAL_GPIO_20);                                   /* GPIO_B2 = GPIO20 */
hal_pinmux_set_function(HAL_GPIO_20, HAL_GPIO_20_GPIO20);     /* 功能 0 = 普通 GPIO */
hal_gpio_set_output(HAL_GPIO_20, HAL_GPIO_DATA_LOW);
hal_wdt_software_reset();                        /* hal_wdt.h: "manually trigger a watchdog reset" */
```

> ✅ **引脚号已确认**：`GPIO_B2` = **`HAL_GPIO_20`**。依据 datasheet Table 6.4-1 的 Mode 0 列
> （`GPIO_B2 → GPIO20`）+ SDK `hal_pinmux_define.h:181` 的功能枚举（`HAL_GPIO_20_KCOL0/GPSFSYNC/U0CTS/SDA2`
> 与 datasheet 该行顺序逐条吻合）。**注意不要按"端口×8+位"推**——MT2523 引脚编号不按端口连续
> （A 组从 4 起、B 组从 18 起、C 组从 11 起）。详见 `docs/未确认项分析.md` §1。

**这条路有变砖风险**：如果自制固件起不来、黑屏、而 `GPIO_B2` 的测试点又没有引到外部，
那就只能拆机短接。所以它适合作为"备用逃生门"，不适合作为唯一手段。

### 3.2 官方 U 盘模式 —— **能常开，而且这才是官方做法**

U 盘模式跑在我们自己的固件里，什么时候开、开多久，全由我们决定：

```c
// usb_boot_init() 里已经内置了 VBUS 检测
usb_boot_init();                     // 建任务 + 查 VBUS + ap_usb_init(USB_MASS_STORAGE)
```

可选策略（按侵入性从小到大）：

1. **插上 USB 就进 U 盘**（最接近原厂体验，但插充电线也会弹盘）
2. **开机时按住某键 3 秒 → 进 U 盘**（推荐，和 BROM 的 B2 互不干扰）
3. **点版本号 8 下**（复刻官方手势）

要注意的是：**官方自己也不是常开**，它是"点版本号 8 下"触发的隐藏入口。
所以"常开"这件事不是复刻原厂，而是我们能做得比原厂更好。

### 3.3 真正该做的"刷写常开"

比死磕 BROM 更实用的组合：

```
平时：固件常驻 U 盘模式（插 USB 就出盘）
      + 根目录丢 FOTA.bin → 重启 → bootloader 的 bl_fota.c 自动刷
兜底：某个组合键 → GPIO_B2 拉低 + 软复位 → BROM 下载模式（MTKClient）
```

`bl_fota.c`（895 行，含 LZMA 解压、SHA1 校验、`0:/update` FATFS 读取、分区写入）**就在公开 SDK 里**，
这意味着第 2 条路不需要逆向任何东西，只要把 bootloader 一起编译进去。

---

## 四、建议的实施顺序

| 步 | 做什么 | 为什么先做这个 |
| --- | --- | --- |
| 1 | 把应用搬上 FreeRTOS：`vTaskStartScheduler()` + 表盘/GNSS 各起一个任务 | U 盘栈是任务模型，没有调度器一切免谈；顺便让后续音频/蓝牙都有地方挂 |
| 2 | 接 USB MSC：补 5 个开关 + 10 个源文件 + 定 `MASS_STORAGE_USE_MSDC_PORT_NUMBER` | 已验证能编过，剩的是配置而非代码 |
| 3 | 确认 eMMC 在 MSDC0/1，跑通"插 USB 出盘" | 决定分区表要不要做 LBA 偏移 |
| 4 | 加"一键回 BROM"（GPIO_B2 + 软复位） | 需要先对 datasheet 确认引脚编号；作为逃生门 |
| 5 | 接 `bl_fota.c`，让固件能自更新 | 有了 4 的逃生门，才敢做 5 的自更新 |

---

## 五、未确认项

> 这一节已单独追查完毕，结论见 **`docs/未确认项分析.md`**。状态更新如下：

| # | 项 | 状态 |
| --- | --- | --- |
| 1 | `GPIO_B2` 对应哪个 `HAL_GPIO_x` | ✅ **已定：`HAL_GPIO_20`**（datasheet Table 6.4-1 Mode 0 列 + SDK 枚举双重印证） |
| 2 | eMMC 挂 MSDC0 还是 MSDC1 | ✅ **已定：MSDC0**，且宏本就有，无需自定义 |
| 3 | U 盘导出整卡还是单分区 | ✅ **已实测：单卷**。`ufd` 后暴露的是 `MEDIATEK FLASH DISK`，卷标 `SYSTEM`，2.25 GB FAT32，**不是整片 eMMC**（见 `docs/真机测试记录.md` §2.3） |
| 4 | `update_bak` 里的 `RSOK` | ✅ 结构已定：文件就是 64 B 的 `bl_fota_update_info_t`，`RSOK` 落在 `reserved[3]`（偏移 60），MTK 从不写该字段 → 原厂自用；语义仍属推测 |
| 5 | 插 USB 上电是否自动进下载模式 | ✅ **已实测：会**。插线即上电，芯片先入 BROM（`PID_0003`，Windows 认作 CDC 串口）等握手 **7~15 秒**，无握手则自动跳正常启动。见 `docs/真机测试记录.md` §7 |
| 6 | BROM 回读用什么工具 | ⬜ **仍开放**：官方《Firmware Update Guide》只讲 FOTA（蓝牙/Wi-Fi），未覆盖 BROM 回读；候选是 MediaTek IoT Flash Tool 或 mtkclient，两者都未跑通 |

---

## 附：验证用的编译命令

```bash
export PATH="/c/w2tc-arm/mingw64/bin:/c/w2tc/mingw64/bin:$PATH"
SDK=third_party/linkit_sdk
CFL="-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -Os -Wall \
  -DMTK_USB_DEMO_ENABLED -DMTK_USB_BOOT_MSC -D__USB_MASS_STORAGE_ENABLE__ \
  -DUSB_TASK_NAME=\"USB\" -DUSB_TASK_STACKSIZE=4096 \
  -DUSB_TASK_PRIO=TASK_PRIORITY_HIGH -DUSB_QUEUE_LENGTH=500 \
  -include $SDK/kernel/service/inc/syslog.h \
  -I$SDK/driver/chip/inc -I$SDK/driver/chip/mt2523/inc \
  -I$SDK/driver/CMSIS/Device/MTK/mt2523/include -I$SDK/driver/CMSIS/Include \
  -I$SDK/kernel/rtos/FreeRTOS/Source/include \
  -I$SDK/kernel/rtos/FreeRTOS/Source/portable/GCC/ARM_CM4F \
  -I$SDK/kernel/service/inc -I$SDK/middleware/MTK \
  -I$SDK/middleware/MTK/usb/inc -I$SDK/middleware/MTK/serial_nand/inc \
  -I$SDK/project/mt2523_hdk/apps/audio_mp3_play/inc"
```

> `-include syslog.h` 是绕开"SDK 源文件自身漏 include"的构建层补丁，
> 不改第三方源码（避免 `make fetch` 覆盖）。
