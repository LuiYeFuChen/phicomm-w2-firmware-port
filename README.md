# 斐讯 W2 智能手表 · 开源系统移植工程

针对 **斐讯 W2**（主控 MTK **MT2523GA**，Cortex-M4F）的自制固件移植工程：
基于公开的 [LinkIt SDK for MT2523](https://github.com/zhcg/linkit_sdk) + [LVGL v8.3](https://github.com/lvgl/lvgl)，
实现表盘 UI、GNSS 解析、音频管线，并提供**不依赖硬件、不依赖联发科 SDK 的 PC 仿真**。

> 仅供个人设备研究与学习用途。本仓库**不包含**任何官方固件、官方资源文件（表盘位图、字库等）或联发科专有代码。

---

## 当前状态

| 能力 | 状态 | 说明 |
| --- | --- | --- |
| PC 仿真（`make sim`） | ✅ 可跑 | 15 个目标文件，零告警；可在电脑上真实执行表盘/GNSS/音频/HAL 抽象 |
| ARM 交叉编译（`make`） | ✅ 可链接 | 产出 `w2_firmware.elf` / `.bin`（约 270 KB），入口与向量表正确 |
| 表盘 UI | ✅ | 13 套官方布局参数已提取，数字表盘按原厂坐标摆放 |
| GNSS 解析 | ✅ | 集成 minmea，NMEA 校验/行装配/定位状态全链路可用（仿真验证） |
| 音频管线 | ⚠️ 骨架 | A2DP 按真实 API 结构改为诚实骨架，`open()` 明确返回失败 |
| 显示输出 | ⚠️ 未实现 | `w2_display_flush()` 仍是空实现 → **烧进真机大概率黑屏**，需 W2 实际屏参与 LCM 初始化序列 |
| USB U 盘模式 | ❌ 未接 | SDK 有完整 MSC 栈，但应用尚未搬上 FreeRTOS 调度器（前置条件） |

**编译通过 ≠ 能点屏。** 上表最后两行是当前的真实边界，详见 [`docs/编译验证报告.md`](docs/编译验证报告.md)。

---

## 快速开始

### PC 仿真（只需 gcc，无需任何 SDK）

```bash
make sim          # 编译
make run-sim      # 编译并运行（约 8 秒后自动退出）
```

仿真不需要 `third_party/linkit_sdk`，也不需要 LVGL 真实库 —— 它用 `port/sim/` 下的替身实现。

### 真机交叉编译（需要 ARM 工具链 + 依赖）

```bash
./scripts/fetch_deps.sh    # 拉取 linkit_sdk 与 lvgl 到 third_party/
make                       # 产出 build/w2_firmware.bin
```

依赖：

| 依赖 | 用途 | 是否随仓库分发 |
| --- | --- | --- |
| `third_party/linkit_sdk` | MT2523 的 FreeRTOS + HAL + 中间件 | ❌ 联发科专有代码，由脚本拉取 |
| `third_party/lvgl` | 图形库（v8.3） | ❌ 体积大，由脚本拉取 |
| `third_party/minmea` | NMEA 解析（WTFPL） | ✅ 已内置 |
| `third_party/minimp3` | MP3 解码（CC0） | ✅ 已内置 |

工具链：`arm-none-eabi-gcc`（Cortex-M4 + hard float）。仿真用任意 `gcc` 即可。

---

## 目录结构

```
apps/            应用层：表盘、控件、音频
hal/             HAL 抽象接口 + 传感器/GNSS 驱动
port/sim/        PC 仿真后端（LVGL 替身、软件 tick、GNSS/音频模拟）
port/linkit/     真机后端（linkit_sdk 驱动对接、入口、系统调用桩）
tools/           参数提取与调试脚本
scripts/         依赖拉取、构建检查
docs/            设计与验证文档
```

---

## 文档

| 文档 | 内容 |
| --- | --- |
| [移植总体设计](docs/移植总体设计.md) | 整体架构、分层、里程碑 |
| [移植对照表](docs/移植对照表.md) | 每个源文件对应 SDK 的哪个模块 |
| [编译验证报告](docs/编译验证报告.md) | 两条构建路径的真实输出、逐条缺陷记录 |
| [官方固件参数提取](docs/官方固件参数提取.md) | 从本机固件文件系统提取表盘布局/校准数据的可复现流程 |
| [U盘模式与刷写通道](docs/U盘模式与刷写通道.md) | 三条刷写通道的区别、SDK 的 USB MSC 栈现状 |
| [未确认项分析](docs/未确认项分析.md) | 引脚映射、存储端口等悬而未决问题的追查过程 |
| [按键与下载模式](docs/按键与下载模式.md) | 实体键是 PMU PWRKEY，能否用于进入下载模式 |
| [真机操作指引](docs/真机操作指引.md) | 上真机前的零风险探测步骤与判据 |

---

## 已知限制

- 显示驱动未落地：缺少 W2 的屏参与 LCM 初始化序列（需从原厂固件中获取）。
- 传感器无真实数据：纯软件到顶，需真机 I²C。
- PMU 电量读取目前是桩。
- 进入 BootROM 下载模式的方法尚未在真机上验证。

## 第三方组件与许可

| 组件 | 协议 |
| --- | --- |
| LVGL | MIT |
| minmea | WTFPL v2 |
| minimp3 | CC0 / Public Domain |
| linkit_sdk | 联发科专有（**不由本仓库分发**） |

原厂固件资源、商标及相关权利归斐讯（PHICOMM）与联发科（MediaTek）各自所有。
本工程与其无任何隶属或授权关系。

## 本仓库自有代码的许可

暂未声明（默认保留所有权利）。若希望他人可自由使用，建议改为 MIT —— 需要时可直接添加 `LICENSE` 文件。
