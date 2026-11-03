#!/usr/bin/env bash
# ============================================================================
# 下载联发科 EPO 星历（GNSS 冷启动秒级加速，开源替代方案，无需 NDA）
#
# 联发科 EPO 服务器目前仍开放，可直接拉取；下载后用开源工具（epoloader，
# 经 PMTK 命令）注入 W2 的 GNSS。实测可将冷启动从 30-60s 降到 5-15s。
#
# 用法：
#   bash tools/epo/epo_download.sh [输出目录]
# ============================================================================
set -uo pipefail

OUT="${1:-.}"
mkdir -p "$OUT"

FILES="EPO_GPS_3_1.DAT EPO_GL_3_1.DAT EPO_BD_3_1.DAT EPO_GAL_3_1.DAT EPO_QZSS_3_1.DAT"

for f in $FILES; do
  url="http://wepodownload.mediatek.com/$f"
  echo "下载 $url"
  if curl -fsSL "$url" -o "$OUT/$f" 2>/dev/null; then
    echo "  -> $OUT/$f ($(wc -c < "$OUT/$f") bytes)"
  else
    echo "  !! 下载失败（服务器偶发限流，可重试）"
  fi
done

echo
echo "注入手表：用开源 epoloader（走 PMTK 命令）或自实现 PMTK 帧，将 .DAT 写入 GNSS。"
echo "参考项目：github.com/.../eporetrieve（下载）、armstrong（下载/解析）、epoloader（注入）。"
