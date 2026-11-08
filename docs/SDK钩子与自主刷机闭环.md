# SDK 钩子与自主刷机闭环（复现指南）

> 目的：把「AI/脚本自主操控设备刷机」这套能力固化下来，并保证换一台机器、`fetch_deps` 重拉 SDK 后能 100% 复现。

## 0. 为什么需要这份文档

`third_party/linkit_sdk/` 和 `third_party/lvgl/` 在 `.gitignore` 中被忽略（联发科专有代码不随本仓库分发），
所以下面这处 **SDK 源码改动无法入库**。每次执行 `scripts/fetch_deps.sh` 重新拉取 SDK 后，都必须按本文第 2 节的补丁重新打一遍。

其余固件侧代码（`port/linkit/w2_usb_cmd.c`）和 PC 侧工具（`tools/*.py`）都已入库，无需手动操作。

---

## 1. 整体闭环（自主刷机）

```
PC 端 tools/w2_reflash.py
   │  1. 通过 CDC 应用态串口发 "BROM"
   ▼
固件 w2_usb_cmd.c：拉低 GPIO20(HAL_GPIO_20 = GPIO_B2) + hal_wdt_software_reset()
   │  2. 复位后 BROM mask ROM 看到 strap=低 → 进入 BootROM 下载模式（PID 0E8D:0003）
   ▼
PC 端 coda.exe 抓 BROM 窗口刷 w2_app.bin → Done=True
   │  3. 设备重启回到 CDC 应用态
   ▼
PC 端 wait_cdc() 重新连上后发 "REPORT" → 固件回 "W2 UP=<毫秒>"
   └─ 校验 uptime 判断刷机成功（应能正常跑应用）
```

无需人工拔插 USB：命令通道让设备自己复位进下载模式，脚本自己抓窗口刷机。

---

## 2. SDK 源码钩子（必做，gitignore 不入库）

文件：`third_party/linkit_sdk/project/mt2523_hdk/hal_examples/usb_cdc_demo/src/usb_demo/usbacm_drv.c`

在 `USB_Acm_BulkOut_Hdr()` 函数的「读 FIFO 之后、原回显之前」插入钩子。
当前实测生效位置（函数体见该函数第 505 行附近）：

```c
	hal_usb_read_endpoint_fifo(g_UsbACM.rxpipe->byEP, nCount, data);
	hal_usb_set_endpoint_rx_ready(g_UsbACM.rxpipe->byEP);
    }
    else
    {
        /* Clear RxPktRdy, drop this packet */
        hal_usb_set_endpoint_rx_ready(g_UsbACM.rxpipe->byEP);
    }

    //DMA echo test（固件命令钩子：BROM/RESET/REPORT 等命令返回 1，不再回显）
    extern uint8_t w2_cdc_on_rx(const uint8_t *buf, uint32_t len);
    if (!w2_cdc_on_rx(data, nCount))
    {
        hal_usb_stop_dma_channel(g_UsbACM.txpipe->byEP, HAL_USB_EP_DIRECTION_TX);
        hal_usb_start_dma_channel(g_UsbACM.txpipe->byEP, HAL_USB_EP_DIRECTION_TX,HAL_USB_EP_TRANSFER_BULK, data, nCount, NULL, KAL_TRUE, HAL_USB_DMA1_TYPE);
    }
}
```

原理：CDC 收到数据时，先把数据交给 `w2_cdc_on_rx()` 判断是不是命令（`BROM`/`RESET`/`REPORT`）。
是命令则它返回 1，这里就不再回显；普通数据返回 0，保持原样 DMA 回显（调试通道照常可用）。

> 注意：`w2_cdc_on_rx` 的声明放在函数体内（C 允许块内 `extern` 声明），这样不需要改 usbacm_drv.c 的头文件，降低侵入性。

---

## 3. 固件侧命令通道（已入库：`port/linkit/w2_usb_cmd.c`）

由 `Makefile` 的 `ARM_PORT` 加入编译（`port/linkit/w2_usb_cmd.c \`），并在 `main.c` 中：
- `main.c:24` 声明 `extern void w2_usb_cmd_poll(void);`
- `main.c:1135`（在 `#ifdef W2_USB_LOG` 段内）主循环调用 `w2_usb_cmd_poll();`

提供两条独立触发路径：

### A. DTR 脉冲（控制线，不改 SDK 也能用）
官方 `USB_Acm_Ep0_Command()` 把 CDC 的 `SET_CONTROL_LINE_STATE` 存进 `g_UsbACM.line_state`，DTR 是 bit0。
PC 端 pyserial 设置 `ser.dtr` 即触发。固件轮询观测「DTR 高 ≥600ms 再变低」的完整脉冲才动作，避免枚举/开关串口误触发。
动作：软件复位回应用态。

### B. CDC 数据命令（最明确，钩子见第 2 节）
- `"BROM"`  → 拉低 GPIO20 + 软复位 → 强制进 BootROM 下载模式（稳定等待 coda，不跳走）。**自主刷机入口。**
- `"RESET"` → 软件复位回应用态（同 DTR 脉冲）。
- `"REPORT"`→ 回一行状态 `W2 UP=<毫秒>`（启动 uptime），供脚本校验设备已正常起来。

关键实现点（踩坑记录）：
- `w2_enter_brom()`：先 `hal_gpio_init(W2_BROM_GPIO)` + `hal_pinmux_set_function(W2_BROM_GPIO, W2_BROM_GPIO_FUNC)` + `hal_gpio_set_output(W2_BROM_GPIO, HAL_GPIO_DATA_LOW)`，再 `hal_wdt_software_reset()`。**注意 MT2523 没有 `hal_pinmux.h`，`hal_pinmux_set_function` 声明在 `hal_gpio.h`（已含 `hal_pinmux_define.h`）里。**
- CDC 发送缓冲 `s_tx` 必须放非缓存区（`ATTR_RWDATA_IN_NONCACHED_RAM`，并 `#include "memory_attribute.h"`），否则 USB DMA 读物理 RAM 会拿到旧值/全零，表现为 REPORT 回包乱码。
- `GPIO_B2 = HAL_GPIO_20` 依据：`docs/U盘模式与刷写通道.md` + SDK 枚举双重印证。

---

## 4. PC 侧工具（已入库：`tools/`）

| 脚本 | 作用 |
|------|------|
| `tools/w2_reflash.py` | **一键自主刷机**：发 `BROM` → 调 coda 刷 `w2_app.bin` → `wait_cdc()` 重连并 `REPORT` 校验（45s 超时）。用法：`python tools/w2_reflash.py [COM7] [--bin=path]`。已验证 SUCCESS。 |
| `tools/w2_flash_wait_replug.py` | 等拔线→等插线→抓 BROM 窗口跑 coda。用于首次安装新固件（尚未有命令通道时的过渡方案）。 |
| `tools/w2_reboot.py` | 发 DTR 脉冲复位（不进 BROM，仅回应用态）。 |

`wait_cdc` 要点：读超时设为 ~1s，且要在设备「跳过 BROM 窗口、回到应用态」之后再发 `REPORT`，否则会在下载模式里读不到回包。

---

## 5. 复现步骤（全新环境）

1. `scripts/fetch_deps.sh` 拉取 `third_party/linkit_sdk`、`third_party/lvgl`。
2. **按第 2 节手动打 `usbacm_drv.c` 钩子**（唯一需要手工的改动）。
3. `make`（或工程既定编译命令）生成固件。
4. 首次烧录用 `tools/w2_flash_wait_replug.py` 或原厂工具把固件写进设备。
5. 之后所有刷机均可用 `python tools/w2_reflash.py COM7` 自主完成，无需拔插。
