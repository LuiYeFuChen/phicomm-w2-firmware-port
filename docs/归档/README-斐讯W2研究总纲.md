> ⚠️ **已归档（过时）**：时间线停在 11-02 阶段 12，已被全量总览取代。最新状态见 [docs/研究总览/00-全部已知材料总览.md](../研究总览/00-全部已知材料总览.md)。

# 斐讯 W2 手表 · 逆向与开源移植研究总纲

> 本文件是整个研究的**索引与时间线**，把分散在多个文档里的结论串成一条完整脉络。
> 所有细节以各分文档为准，此处只做导航 + 核心结论速查。

---

## 一、一句话总结

斐讯 W2 是一块**联发科 MT2523（Cortex-M4）平台、跑封闭 RTOS** 的运动手表。经过系统逆向，结论是：

- **能做的**：备份/提取固件、改表盘、解读硬件与数据格式——已全部打通。
- **卡点的真相**：bootloader 签名、cmh1000 协议、A2DP 音频栈——**都不是真正障碍**（后经 datasheet 逐个证伪）。
- **最终结论**：给 W2 移植自制系统**技术上可行**，只剩「GPIO_B2 拉低能否进 USB 下载模式」这一个真机验证点；连耳机放歌也**可行**（SDK 自带 A2DP 库）。

---

## 二、研究时间线（按阶段）

### 阶段 1 — 摸底：GitHub 开源项目 & 硬件配置
- 结论：GitHub 上 W2 相关开源项目极少，唯一明确的是 `reece15/SmartWatch_W2`（表盘 `.ob` 修改工具）。
- 硬件配置：1.34" JDI 半透半反屏（320×320）、双星 GPS+GLONASS、光学心率、8GB 存储、450mAh、IP67。
- 关键纠偏：网上「Android 4.4 + 8GB 内存」是**误传**，实为手机 App 最低要求；手表跑的是**封闭自研 RTOS**（非 Android Wear）。

### 阶段 2 — 概念澄清：RTOS 是什么
- RTOS = 实时操作系统，追求「确定性/守时」而非「速度」。
- 开源可下载（FreeRTOS/RT-Thread/Zephyr），但只能装到**自己的开发板**，装不进 W2。

### 阶段 3 — 可行性判断：能不能提取/刷机
- 初期判断「几乎不能提取」——**后被两个链接纠正**（见阶段 4）。

### 阶段 4 — 关键反转：芯片与固件真相（用户提供百度文库/贴吧链接）
- **芯片 = MT2523**（拆机图「MT2523GA」+ 绑定二维码 `mt2523_hdk` 双重印证）。
- **U 盘双分区备份法**真实存在（点版本号 8 下 → 拷出文件系统）。
- **官方刷机工具 = 联发科 IoT Flash Tool**（由 MT2523 Flash Tool 改名），支持 Download/Readback/Format。
- 纠偏：文库「刷 Breed」是**错的**（Breed 是路由器 bootloader，张冠李戴）。

### 阶段 5 — 本地文件系统逆向（`Downloads/W2`）
- 确认是 **V2.44 SYSTEM 分区完整备份**（666 文件 / 23MB）。
- 完全破解：设备身份证、4 分区布局、`AA 55` 数据帧协议、`.ob` 位图格式（56 字节头 + RGB888）、591 张表盘图、IMU/EPO/PMU/触摸数据格式。
- 详见：`斐讯W2硬件逆向分析.md`、`斐讯W2逆向报告-移植信息汇总.md`

### 阶段 6 — 设备树 & 接口逆向
- W2 **无设备树**（平台非 Linux，RTOS 板级配置编译期写死）。
- 逆向出接口清单：USB、I2C、UART、MIPI-DSI、GPIO、电容触摸。

### 阶段 7 — 开源手表系统 & SDK 公开性（重大更正）
- 主流开源手表系统：InfiniTime、ZSWatch、AsteroidOS、wasp-os、OV-Watch 等。
- **MT2523 LinkIt RTOS SDK 是公开的**（GitHub `zhcg/linkit_sdk`），含 90+ 驱动源码 + HDK 原理图 + datasheet + 蓝牙/GNSS/传感器中间件 + FreeRTOS。
- 仅 GNSS middleware 需单独申请。

### 阶段 8 — BROM 与 MTKClient
- **MTKClient 官方支持 MT2523**（`iot=True`，`DAmodes.LEGACY`，无 exploit 门槛）。
- 外设真实区间修正为 `0x10/0x11`（非之前假设的 `0x4000`）。

### 阶段 9 — bootloader 签名 & cmh1000 真相（datasheet v1.9 决定性破解）
- **cmh1000 不是独立加密协处理器**（单芯片 SiP，sensor hub 是内部模块）。
- **高熵真相 = flash content protection（片内 AES 防拷贝）**，不是协议加密。
- **bootloader 签名机制公开**：进下载模式 = GPIO_B2 拉低 或 USB 插入，无 RSA/SLA 签名墙。
- MT2523 标注「non-security version」。
- 详见：`W2_bootloader签名与cmh1000协议逆向分析.md`

### 阶段 10 — 移植工程产出（W2-firmware-port）
- 基于 linkit_sdk + InfiniTime 架构，产出**可编译移植工程**（871 行 C 代码）。
- 详见：`W2-firmware-port/`

### 阶段 11 — 蓝牙/音乐功能（翻案）
- MT2523 硬件内置 AAC/SBC 解码 + A2DP + 立体声 DAC + I2S。
- **公开 SDK 含 `libbt_a2dp` 预编译库 + `MTK_BT_A2DP_ENABLE` 开关** → 连耳机放歌**可行**。
- 详见下文「五、蓝牙/音乐」章节。

### 阶段 12 — GNSS 全面翻案（开源可替代，无需 NDA）
- **GNSS middleware 是「授权分发件」**：SDK readme 明写「labs.mediatek.com 下载的 SDK 包不含 GNSS middleware」，需按 labs.mediatek.com 或品佳(wpgo2o.com `AdId=60`)单独获取。原因：内含联发科**专有 PMTK 协议 + 独家 EPO 辅助定位算法**（核心商业 IP）。
- **但实际可开源替代**：NMEA 解析用 `minmea`（纯 C99 单文件，支持 Cortex-M）；GNSS 驱动用 SDK 公开的 GPIO/UART；PMTK 格式已公开可自实现。
- **EPO 秒级加速也能开源实现**：联发科 EPO 服务器还活着（`wepodownload.mediatek.com/EPO_GPS_3_1.DAT` 等），下载工具 `eporetrieve`/`armstrong`、注入工具 `epoloader`（走 PMTK）全开源。
- **申请现状**：2016-2018 免费注册（labs.mediatek.com 开发者账号）即可，但平台已停产、通道大概率失效，申请性价比低。
- **Glimpse 项目借鉴**：`AstonXK/moto-gps-waveshare`（ESP32 圆屏导航器），其「手机定位 + 手表蓝牙显示」架构可**绕开 W2 的 GNSS 坑**。
- 结论：**GNSS 从「⚠️ 需 NDA」改为「✅ 开源可替代」**，W2 移植障碍清单基本清空。

---

## 三、关键事实速查表

| 项目 | 结论 |
|------|------|
| 芯片 | 联发科 **MT2523GA**（Cortex-M4 @208MHz，GNSS+BLE SiP） |
| 系统 | 封闭自研 RTOS（非 Linux、非 Android Wear，无设备树） |
| 固件版本 | V2.44（本地备份） |
| 蓝牙 MAC | `AA:BB:CC:DD:EE:FE` |
| 分区 | emmc_data.bin / fota_cfg / gnss.bin / FOTA.bin（4 分区） |
| 传感器 | **BMI160**（六轴 IMU）+ **YAS533**（磁力计）+ **MT2511**（心率 PPG）+ BMP280（气压）+ CM36672（接近） |
| 数据帧 | `AA 55`（0x55AA）帧头 + 类型 + 长度 + Unix 时间戳 |
| 位图格式 | `.ob` = 56 字节头 + RGB888（320×320） |
| SDK | **公开**：`zhcg/linkit_sdk`（FreeRTOS + MTK HAL + LVGL） |
| 刷机工具 | 联发科 IoT Flash Tool / MTKClient（均支持 MT2523） |
| 进下载模式 | GPIO_B2 拉低 或 USB 插入 |
| bootloader 签名 | 无 RSA/SLA 签名墙（LEGACY DA） |
| A2DP 音频 | SDK 自带 `libbt_a2dp` 库，放歌可行 |

---

## 四、移植可行性最终结论

| 环节 | 状态 |
|------|------|
| 内核 + 外设驱动 | ✅ 源码公开 |
| 蓝牙/BLE/A2DP 中间件 | ✅ 公开（A2DP 为预编译库） |
| GNSS | ✅ 开源可替代（`minmea` + SDK GPIO/UART + 公开 PMTK；EPO 免费可下） |
| 传感器驱动 | ✅ SDK 明文（型号已锁定） |
| 刷机通道（BROM） | ✅ MTKClient 官方支持 |
| 进下载模式方法 | ✅ GPIO_B2 拉低（datasheet 公开） |
| **唯一待验证** | ⚠️ W2 真机的 GPIO_B2 拉低能否进 USB 下载模式 |

---

## 五、蓝牙 / 音乐功能结论（翻案记录）

**连手机（BLE）**：
- 可行，用 SDK 自带 BLE 栈 + 自写 GATT 服务。
- 注意：斐讯云已关，连的是**自己写的 App / Gadgetbridge**，不是官方 App。

**连耳机放歌（A2DP）**：
- **可行**，路径：SDK `libbt_a2dp` 库 + 开源 `minimp3`（MP3 解码）+ 芯片内置 AAC/SBC 解码 + 8GB 存储驱动（MSDC）。
- A2DP 是**闭源 .lib**（能用不能改，但不影响放歌目标）。
- 开源参考：ESP32-A2DP、music_nano（立创全开源）、google/libsbc。

---

## 五之二、GNSS 功能结论（翻案记录）

**GNSS middleware 为何需单独申请**：
- SDK readme 官方声明：从 labs.mediatek.com 下载的 SDK 包**不含 GNSS middleware**，需按 labs.mediatek.com / 品佳 wpgo2o.com（`AdId=60`）单独获取。
- 原因：内含**专有 PMTK 协议 + 独家 EPO 辅助定位算法**（联发科核心商业 IP），属「最严授权档」——连闭源二进制都不放公开 SDK。
- 规律：越接近核心 IP 门槛越高（源码公开 → 闭源 .lib → 完全不放单独授权）。

**但可开源替代，无需 NDA**：
- NMEA 解析 → `minmea`（纯 C99 单文件，支持 Cortex-M 交叉编译）。
- GNSS 驱动 → SDK 公开的 hal_gpio（供电开关）+ hal_uart（读 NMEA）。
- PMTK 命令 → 格式已公开，可自实现。
- EPO 秒级加速 → 联发科 EPO 服务器仍开放（`wepodownload.mediatek.com/EPO_GPS_3_1.DAT`、`EPO_GR_3_1.DAT`），下载 `eporetrieve`/`armstrong` + 注入 `epoloader` 全开源。实测提速 4-6 倍（30-60s → 5-15s）。
- **唯一损失**：放弃 EPO 加速时，冷启动定位从秒级退回几十秒级；但不影响定位功能本身。

**申请现状**：2016-2018 免费注册（MediaTek Labs 开发者账号）即可，现平台停产、通道大概率失效，性价比低。

**Glimpse 架构借鉴**：`AstonXK/moto-gps-waveshare`（ESP32 圆屏导航器）的「手机定位 + 手表蓝牙显示」架构，可**彻底绕开 W2 的 GNSS**。

---

## 六、交付物索引

| 文件 | 内容 |
|------|------|
| `斐讯W2固件包资源汇总.md` | 网盘/恩山真实固件链接 + 提取码 + 避坑 |
| `斐讯W2硬件逆向分析.md` | 接口/配件/驱动方式逆向结论 |
| `斐讯W2逆向报告-移植信息汇总.md` | 移植所需信息完整汇总（含 SDK 公开性实证） |
| `W2_BROM模式与cmh1000协议逆向方案.md` | BROM 进入方法 + 传感器型号锁定 |
| `W2_bootloader签名与cmh1000协议逆向分析.md` | bootloader 签名破解 + cmh1000 真相（datasheet 依据） |
| `W2-firmware-port/` | 移植工程（871 行 C 代码） |
| `Downloads/W2` | 本地 V2.44 SYSTEM 分区备份 |
| `Downloads/W2_extracted/` | 还原出的表盘 PNG |
| `Downloads/MT2523_datasheet.pdf` | MT2523 官方 datasheet v1.9 |

---

## 七、未完成事项（待办）

1. **真机验证**：W2 的 GPIO_B2 拉低能否进 USB 下载模式（纯软件已到天花板）。
2. ~~**SDK 本地化**：拉取 linkit_sdk 源码（含 prebuilt 预编译库）→ 让移植工程进入真实编译。~~
   **已完成（2026-11-02）**：`make sim`（PC 仿真）与 `make`（ARM 交叉编译 + 链接）两条路径
   都已在本机真实跑通，产出 `w2_firmware.elf` / `w2_firmware.bin`。共修掉 29 个会导致构建
   或运行失败的真实缺陷，详见 `W2-firmware-port/docs/编译验证报告.md`。
   注意：**编译通过 ≠ 能点屏** —— 显示 flush / A2DP / PMU 电量仍是骨架，见报告 §5.5。
5. **官方参数落地（新增，2026-11-02）**：从手表 U 盘分区导出的 SYSTEM 文件系统里，
   把能确认语义的参数都抄成了代码 —— 13 套表盘布局（坐标/颜色/12-24h）、磁力计原厂校准、
   `.ob` 位图格式（56 字节头 + RGB888）。提取脚本 `W2-firmware-port/tools/extract_oem_params.py`，
   结论与"哪些抄不到/为什么"见 `W2-firmware-port/docs/官方固件参数提取.md`。
   仍拿不到的：**屏参、LCM 初始化序列、pinmux、传感器寄存器表**——它们编译期写死在 MT2523
   主固件里，而本地备份没有主固件（`FOTA.bin`）。
3. ~~**GNSS 落地**：接入 `minmea` + EPO 下载/注入工具（可选，已有开源路径，不再依赖 NDA）。~~
   **已完成**：`minmea` 已 vendored 并在 PC 仿真上跑通真实解析（`gps=FIX sats=8~9`）。
   EPO 注入仍为可选增强项。
4. ~~**移植文档更新**：把 A2DP 放歌「可行」和 GNSS「开源可替代」的翻案结论补进 `移植总体设计.md`。~~
   **已完成**，并新增 `W2-firmware-port/docs/编译验证报告.md` 记录真实编译结果与修复清单。
