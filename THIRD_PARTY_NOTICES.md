# Third-Party Notices / 第三方来源与授权声明

The MIT license in [LICENSE](LICENSE) applies **only** to the original source
code and documentation authored in the `main` branch of this repository.
It does **not** extend to the reverse-engineering archive on the
`archive/backup-20261216` branch (commit `017f3b9`), nor to any firmware
image, disassembly, or third-party code contained therein.

本仓库 `main` 分支的 [MIT 许可证](LICENSE) **仅适用于**本仓库作者撰写的原创源码与文档，
**不适用于** `archive/backup-20261216` 分支（提交 `017f3b9`）中的逆向归档资料，
也不适用于其中包含的任何固件镜像、反汇编结果或第三方代码。

## Archive branch contents / 归档分支内容

The `archive/backup-20261216` branch is a personal research archive of raw
artifacts produced while reverse-engineering one PHICOMM W2 watch owned by the
repository author. It is provided "as is", for **private study and
interoperability research only**. No license to use, redistribute, modify, or
incorporate any of the following into products is granted.

`archive/backup-20261216` 分支是作者对自己持有的一台斐讯 W2 手表做逆向分析时产生的
原始资料个人存档，按"现状"提供，**仅供个人学习与互操作性研究**。
对以下任何材料，本仓库均不授予使用、再分发、修改或用于产品的许可。

| Path / 路径 | Description / 说明 | Rights / 权利归属 |
| --- | --- | --- |
| `_dumps/flash_4m.bin`, `bootloader_*.bin`, `dbg_*.bin` | Full flash and bootloader dumps read from the physical device / 从实物读取的整片 flash 与 bootloader dump | PHICOMM / MediaTek. No license granted. |
| `_re/disasm.txt`, `code_0_2m.bin` | Disassembly / raw code generated from the above firmware / 由上述固件生成的反汇编与原始代码 | Derivative of the original firmware. No license granted. |
| `oem/cmh1000/*` | CMH1000 sensor-hub firmware extracted from the device / 从设备提取的 sensor hub 固件 | Original rightsholders. No license granted. |
| `_refs/LinkIt-ONE-IDE.zip` | MediaTek LinkIt ONE IDE SDK / 联发科 LinkIt ONE IDE SDK | MediaTek proprietary. Redistribution not authorized by this repository. |
| `_refs/MTK5931/` | Clone of `antony7777/MTK5931` (GitHub) / 克隆自 GitHub `antony7777/MTK5931` | Subject to that repository's own license, if any. |
| `_refs/SmartWatch_W2/` | Clone of `reece15/SmartWatch_W2` (GitHub) / 克隆自 GitHub `reece15/SmartWatch_W2` | Subject to that repository's own license, if any. |
| `*.json`, `*.bin` (root) | Runtime capture / probe data from the device / 真机抓包与探针数据 | Personal research data. Contains no personal identifiers. |

If you are a rights holder and believe any archived material should be removed,
please open an issue on this repository and it will be taken down promptly.

若您是相关材料的权利人，认为归档中的任何内容应当移除，请在本仓库提交 issue，我们将及时下架。

PHICOMM, MediaTek, MTK, and product names are trademarks of their respective
owners. This project is not affiliated with, endorsed by, or authorized by
PHICOMM or MediaTek.

斐讯（PHICOMM）、联发科（MediaTek）、MTK 及产品名均为各自权利人的商标。
本项目与其无任何隶属、背书或授权关系。
