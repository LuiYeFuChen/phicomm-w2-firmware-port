# 斐讯 W2 逆向资料归档（backup-20261216）

本分支 `archive/backup-20261216` 存放 W2 固件逆向项目的**原始分析资料**，
与 `main` 分支的自研固件源码分离，避免主仓库被大体积二进制污染。

## 目录内容

| 目录 | 说明 |
|---|---|
| `_dumps/` | 原厂 4MB flash dump、bootloader、各阶段探针 dump（真机读取） |
| `_re/` | Capstone/Ghidra 反汇编产物，含 33MB `disasm.txt` |
| `_refs/` | 第三方参考源码克隆：GitHub `antony7777/MTK5931` 驱动、`reece15/SmartWatch_W2` 表盘工具、联发科 LinkIt-ONE-IDE SDK |
| `oem/` | 从原厂固件提取的 CMH1000 sensor hub 固件 |
| 根目录 `*.bin` / `*.json` | BROM 探针、真机抓包与回放记录 |

## 来源与授权提示

- `_dumps/`、`_re/`、`oem/`、探针数据来自对作者自有斐讯 W2 设备的逆向分析。
- `_refs/` 为第三方开源/专有代码克隆，版权归各自作者所有；其中 MT5931 与 SmartWatch_W2 来自 GitHub 公开仓库，LinkIt SDK 为联发科专有分发物。
- 原厂固件镜像及衍生数据仅用于个人研究与设备修复，不含在任何软件授权许可内。

归档时间：2026-12-16
