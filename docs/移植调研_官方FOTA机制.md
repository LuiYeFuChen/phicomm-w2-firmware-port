# 官方 FOTA 机制整理（LinkIt SDK v4）

> 来源：《LinkIt_for_RTOS_Firmware_Update_Developers_Guide》中文译文（CSDN DevPress，2019），2026-11-24 抓取。
> URL：https://devpress.csdn.net/v1/article/detail/86150689
> 用途：理解官方 OTA 分区布局与升级流程，对照 W2 的 U 盘双分区升降级模式。

---

## 1. FOTA 总体架构

LinkIt SDK v4 支持 FOTA（固件空中升级）。默认提供**完整二进制更新**机制，也允许第三方集成**增量更新**。

### 1.1 MT2523x 的 FOTA 组件
- **FOTA 更新代理（update agent）**：是 **bootloader 的一部分**，用 FLASH API 在设备上执行更新。
- **下载管理器（download manager）**：位于应用侧，负责检索 FOTA 包文件。
- **蓝牙通知服务**：专用 profile，用于与 Android 智能设备通过 BLE 交换数据。
- **FOTA 打包工具**：`FOTARomPacker.exe`（在 MediaTek labs 的 FOTA 包里），在 PC 上用 **LZMA**（Lempel-Ziv-Markov 链算法）压缩并生成 FOTA 更新包。

### 1.2 MT2523x 完整流程（6 步）
1. PC 上 FOTA 打包工具生成更新包；
2. 把更新包放到 HTTP 服务器；
3. 手机 App 从服务器下载更新包；
4. 手机通过 BLE 把包推送到 LinkIt MT2523 HDK；
5. 应用侧下载管理器收齐整包 → 设置触发标志 → 重启设备；
6. bootloader 里的更新代理检查标志 → 执行更新。

> 对照 W2：官方 App 已停服，HTTP 服务器链路断了。W2 社区用的是**离线 U 盘双分区**（版本号点 8 下 → 系统测试 → U 盘双分区访问 → 拷贝固件到 system 盘 → 重启 → 检查升级）。两者「下载管理器 + 重启触发 + bootloader 更新代理」的后半段机制是相通的——这解释了为什么离线拷贝固件后必须走「检查升级」才会真正刷入。

### 1.3 MT76x7（WiFi）的变体
- 更新代理同样在 bootloader。
- WiFi 连上后用 **FOTA CLI 命令**从 TFTP 服务器下载（工具如 tftp32）。
- 流程：打包工具 → HTTP/TFTP 服务器 → WiFi → HTTP/TFTP 客户端 → FOTA CLI 设标志重启 → 更新代理执行。

---

## 2. FOTA 打包工具用法

工具运行在 Windows 和 Linux，作用：压缩数据、为新二进制生成**校验和前缀头（checksum prefix header）**。更新时更新代理解析头、用校验和验证包、识别数据该写到哪个地址。

### 2.1 Windows 版
1. 把新二进制文件复制到 `_LOAD` 文件夹；
2. 配置 `_ini/FOTARomPacker.ini`：
   - `[General Settings]` 下设置加载路径；
   - 设置二进制文件在 flash 里的**名称（File）**和**起始地址（Start_Address）**；
   - 设置写入分区的**大小（Partition Size）**；
   - 设置是否压缩：`IS_Compressed=true` 则应用 LZMA，否则不压缩；
3. 执行 `gen_Image.bat`，在 `_Output` 下生成 FOTA 包文件。

### 2.2 Linux 版
- 配置 JSON，`bins` 数组每项描述一个二进制文件，属性包括文件路径、起始地址、分区大小、压缩状态。
- 注意 `start_addr` 和 `partition_size` 是**字符串**而非数字，接受 C 风格十六进制字面值如 `"0xFFEF"`。
- 示例：两个二进制 `mt7687_IoT_sdk.bin` 和 `WiFi_RAM_code_MT76x7_in_fl.bin`，各自配置路径/地址/分区大小/压缩状态。

---

## 3. 对 W2 研究的价值与待验证项

**已能解释的现象**
- 「离线拷固件 → 检查升级 → 重启生效」= 下载管理器触发标志 + bootloader 更新代理的组合。
- 更新包带校验和前缀头，所以字节差一个就验证失败（与 BLE 协议「字节必须精确」的观察一致，但属于不同层）。

**待验证（需要真机/镜像确认）**
- W2 的 flash 分区布局（ bootloader / FOTA 标志区 / 主镜像 / 备份镜像 / 文件系统）与 SDK 默认布局的对应关系。
- W2 是否用了 `rtos_separate_fota`（双镜像 A/B 分区）——从 U 盘双分区行为看很可能，但未坐实。
- 官方 2.41/2.43/2.44 升级包是否就是 FOTARomPacker 生成的 LZMA 包格式（可拿 `_backup/flash_4m_原厂_20261103.bin` 与 community 固件包对比头部）。

**可操作建议**
- 拿社区流传的 W2 升级包做二进制头部分析，找 checksum prefix header 特征，验证 LZMA 魔数 `5d 00 00`。
- 若格式坐实，自研固件可走官方 OTA 通道分发（不必依赖 BROM 刷机），但要注意别让 bootloader 变更把设备变砖。

---

## 参考链接
- https://devpress.csdn.net/v1/article/detail/86150689
- 官方 labs 下载区的 FOTA 包（含 FOTARomPacker.exe）——需自行获取
- 恩山 W2 升降级教程：https://www.right.com.cn/forum/thread-6265452-1-793.html
