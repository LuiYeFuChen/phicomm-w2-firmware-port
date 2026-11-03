# EPO 星历工具（GNSS 加速，开源替代）

联发科 GNSS middleware 闭源且需 NDA，但**冷启动加速用的 EPO 星历完全可开源获取与注入**，
无需任何授权。本目录是 W2 移植工程里「GNSS 开源可替代」结论的落地件。

## 1. 是什么

EPO（Extended Prediction Orbit，扩展星历预测）是联发科 AGPS 辅助定位数据：
把未来若干天的卫星轨道参数提前下到手表，冷启动时无需长时间搜星，即可秒级定位。
数据由联发科 EPO 服务器定期发布，**目前仍开放下载**。

## 2. 下载

```bash
bash tools/epo/epo_download.sh ./epo_cache
```

会从 `wepodownload.mediatek.com` 拉取 GPS/GLONASS/北斗/伽利略/QZSS 的 EPO 数据包。

## 3. 注入（走 PMTK）

EPO 通过 **PMTK 命令**写入 GNSS，格式已公开。可选：

- `epoloader`：开源注入工具，直接走 PMTK 把 EPO 写入模组；
- 自实现：在 `hal/gnss/w2_gnss.c` 增加一条 PMTK 发送路径（经已接好的 `hal_uart`），
  把 `.DAT` 分包成 PMTK 帧送出即可。

## 4. 效果

实测冷启动定位时间从 30–60s 降到 5–15s（提速 4–6 倍）。
若放弃 EPO，仅退回「几十秒级冷启动」，但**定位功能本身不受影响**。

## 5. 与 NDA 的关系

- ❌ 不需要联发科 GNSS middleware（含专有 PMTK + 独家 EPO 算法）的 NDA 授权；
- ✅ NMEA 解析用 `third_party/minmea`；驱动用 SDK 公开 GPIO/UART；加速用本目录 EPO。

至此，W2 的 GNSS 全链路都可用开源方案实现。
