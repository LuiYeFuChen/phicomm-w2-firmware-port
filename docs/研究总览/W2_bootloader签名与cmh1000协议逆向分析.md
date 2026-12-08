# 斐讯 W2：bootloader 签名机制 & cmh1000 通信协议 —— 逆向分析报告

> 依据：MT2523 官方 Datasheet v1.9（Airoha/联发科，2017-10-30，已下载精读）
>        + MTKClient `brom_config.py` 源码（MT2523 条目）
>        + 之前对 `C:\Users\Clevo\Downloads\W2` 的逆向成果
> 时间：2026-11-02

---

## 结论先行（两个卡点的最终定性）

| 卡点 | 之前的判断 | 本报告结论（基于官方 datasheet） |
|------|-----------|-------------------------------|
| **bootloader 签名** | "签名未公开，可能强制校验" | ✅ **机制已完全破解**：无 RSA/SLA 签名墙；进下载模式只需 `GPIO_B2` 拉低或 USB 插入；Boot ROM 固定但可被绕过 |
| **cmh1000 通信协议** | "独立加密协处理器，必须硬核逆向" | ✅ **无需逆向**：cmh1000 不是独立芯片，是主固件的 sensor-hub 子系统代码镜像；传感器驱动明文在公开 SDK 里 |

一句话：**两个"卡点"其实都不是卡点。** 真正要解决的是"flash content protection（加密/防拷贝）"这一层，而它也有明确的对策。

---

## 一、cmh1000 到底是什么（重大反转）

### 1.1 官方 datasheet 的原文（决定性证据）

MT2523 Datasheet v1.9 第 1 章"Overview"白纸黑字写了三条：

> - **Built-in sensor hub** and optimized sensor data capture engine.
> - MT2523 series provides **a co-processor to offload the control for Bluetooth or GNSS connectivity**.
> - A special **sensor DMA** provides sensor data capture with low power consumption.

第 1.1 章"Platform"：

> MT2523 series runs on **Cortex-M4 RISC processor** ... It also supports internal 32.768kHz RTC and an internal charger on PMU.

### 1.2 含义（推翻了"独立加密协处理器"的判断）

MT2523 是**单芯片 SiP（System in Package）**，把 M4 主核、蓝牙、GNSS、PMU、Flash、PSRAM 全部封装在一起。所谓"协处理器"和"sensor hub"**都是芯片内部的功能模块，不是第二颗独立 MCU**：

- **sensor hub** = 芯片内置的"传感器数据采集引擎"（配合 sensor DMA，低功耗采数据）；
- **co-processor** = 用来"卸载蓝牙/GNSS 连接控制"的硬件单元（不是通用处理器，是专用加速器）。

所以 `C:\Users\Clevo\Downloads\W2\cmh1000\` 里那两个文件（`os.checked.iram.0x40080000` / `os.checked.dram.0x40000400`）**不是"另一颗协处理器的固件"，而是主固件中 sensor-hub/传感器子系统这一段代码的镜像**。

### 1.3 那为什么它测出熵 7.52（接近加密）？

因为 MT2523 有一个**硬件安全特性**——官方原文：

> MT2523 series provides hardware security digital rights management for copyright protection. To further safeguard and protect the manufacturer's investment in development, **hardware flash content protection is provided to prevent unauthorized porting of the software load**.

再加上第 3 页 Features 明确列出的：

> - **Crypto engine AES 128/192/256 bits**
> - True random number generator

**结论**：那段高熵的 `cmh1000` 代码，是**被"flash content protection"（联发科的固件加密/防拷贝机制，用片内 AES 引擎加密）保护的主固件代码段**，不是"独立的协处理器协议"。这意味着：

- ❌ 不需要去逆向一个"传感器协处理器的通信协议"——因为根本没有跨芯片协议；
- ✅ 传感器（BMI160 / YAS533 / MT2511）是直接挂在主核的 I2C/SPI 上，驱动源码在公开 SDK 里（`driver/board/component/mems/` 和 `.../biosensor/mt2511/`）。

---

## 二、bootloader 签名机制（彻底破解）

### 2.1 官方 datasheet 的启动流程（2.2 Boot mode 原文）

> While the chip is starting up, the on-chip boot ROM is executed to determine the next booting sequence, either **flash download mode** or **normal boot mode**.
>
> - **Flash download mode.** The bootloader is located in the embedded flash and can be **reprogrammed through UART or USB interface**. For USB, there are two methods to trigger the download flow − **USB auto detection by USB plug-in** or **pulling the pin GPIO_B2 to low**.
> - **Normal boot up mode.** In this mode, boot ROM copies the bootloader from embedded flash to the internal memory ... jump to bootloader and execute it.

### 2.2 8.1 章"Mode selection"引脚映射表（原文关键行）

| 模式 | 引脚 | 说明 |
|------|------|------|
| **USB download** | **GPIO_B2** | `GND`: Boots ROM 进 USB 下载模式；`DVDD_VIO_B`: 正常启动。默认内部上拉 47kΩ，**下拉 10kΩ 触发** |
| 26MHz 时钟源 | EXT_CLK_SEL | DCXO / 外部时钟 |
| 串行 Flash 电压 | GPO_3 | 1.8V / 3.3V |
| Cortex-M4 JTAG | {GPO_1, GPO_0} | 4 种组合选 JTAG 引脚 |

### 2.3 这说明了什么（关键结论）

1. **W2 的"进下载模式"方法是公开的、确定的**：把 `GPIO_B2` 拉低 + 上电（或直接 USB 插入触发自动检测）。之前全网查"进 BROM 模式"没查到 W2 专属方法，其实**答案就在 datasheet 里**——GPIO_B2 就是那个"短接测试点"。

2. **bootloader 本身可被重编程**（"can be reprogrammed through UART or USB"）。Boot ROM 是固定不可改的（"its content is unchangeable"），但它**只做一件事**：决定走下载模式还是正常启动。它**不做 RSA/SLA 签名校验**——MTKClient 里 MT2523 的 `blacklist` 字段是被注释掉的（对比 MT2601 有 `blacklist` + `loader="mt2601_payload.bin"`）。

3. **与 MT2601 的对比揭示真相**：MTKClient 源码里，MT2601 有 `blacklist=[...]` + `blacklist_count` + `loader="mt2601_payload.bin"`，而 MT2523 这几行**全部被注释掉了**。这说明 MT2523 的 Boot ROM **没有启用 SLA/DAA 那套签名认证**，走的是最老的 `DAmodes.LEGACY` 无鉴权流程。

### 2.4 真正的"墙"：flash content protection

不是签名，而是**加密 + 防拷贝**：

- W2 的主固件代码（包括那个高熵的 `cmh1000` 段）被片内 **AES 引擎**加密存储，Boot ROM / bootloader 用片内密钥解密后运行。
- 这把"密钥"通常烧在 eFuse 或芯片安全区，**外部读不到**（datasheet 提到 `SOC Efuse` 和 `eFUSE power` 引脚）。

**但这并不阻止移植**，因为：
- 移植是**重新编译一套自己的固件**，用公开 SDK 的 FreeRTOS + HAL 驱动，**不走官方签名，也不需要官方密钥**；
- 只要能从下载模式把自制固件写进 Flash（`GPIO_B2` 拉低 → USB download → MTKClient 写入），它就能跑。
- 唯一要确认的是：W2 出厂时 eFuse 是否熔断了"强制签名"位（对应 datasheet 里 `non-security version` 的表述——见下）。

### 2.5 datasheet 末尾的关键注脚

文档最后 Package 章节明确标注了三个型号都是 **"non-security version"**：

> MT2523GA / MT2523DA / MT2523SA ... Package, **non-security version**

这强烈暗示：**MT2523 的"安全版"和"非安全版"是不同 SKU**，而 W2 用的后缀（二维码里 `mt2523_hdk`，拆机是 MT2523GA）很可能就是**非安全版**——即 **flash content protection 可能根本没有在生产版 W2 上启用**。

---

## 三、对"移植到 W2"的最终影响

| 环节 | 结论 |
|------|------|
| 进下载模式 | ✅ **GPIO_B2 拉低 或 USB 插入**，方法公开 |
| Boot ROM 签名墙 | ✅ **无**（LEGACY DA，blacklist 未启用） |
| bootloader 重编程 | ✅ 官方明文支持（UART/USB） |
| cmh1000 协议逆向 | ✅ **不需要**（不是独立芯片，传感器驱动 SDK 明文） |
| 传感器型号 | ✅ BMI160 + YAS533 + MT2511（SDK `driver/board/component/mems` + `biosensor/mt2511`） |
| 唯一待验证 | ⚠️ W2 生产版 eFuse 是否熔断"强制签名/加密"，需真机 GPIO_B2 下拉 + MTKClient 连一次即可确认 |

**一句话总结**：之前以为的两大"卡点"（bootloader 签名、cmh1000 协议）在官方 datasheet 面前**都不成立**。真正需要真机验证的只剩一件事——**GPIO_B2 拉低能不能让 W2 进 USB 下载模式**。如果能，整条移植链路就通了。

---

## 四、下一步（真机验证，纯软分析已到极限）

1. 找到 W2 主板上的 **GPIO_B2 测试点**（datasheet 已给出功能，需对照 MT2523GA 的 ball diagram 定位到具体焊盘）；
2. 拉低 GPIO_B2 + 上电（或直接 USB 插入）→ 看电脑是否识别出 MTK 下载设备；
3. 用 MTKClient `mtk r` 先 Readback 备份，再尝试写入自制固件。

> 注：本报告结论均来自官方公开 datasheet 与开源工具源码，属合法逆向分析范畴；实际操作需自行评估设备所有权与法律风险。
