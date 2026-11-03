#!/usr/bin/env bash
# ============================================================================
# 拉取 W2 移植工程依赖到 third_party/
#   - linkit_sdk   : MT2523 公开 SDK（FreeRTOS + MTK HAL + 蓝牙/GNSS 中间件）
#   - lvgl         : LVGL v8.3（图形库）
#   - minimp3      : 单头文件 MP3 解码（音频模块用）
#   - minmea       : 已随工程 vendored 到 third_party/minmea，不必再拉
#
# 网络提示：GitHub 被墙时，脚本会自动尝试 gitee 镜像；也可先配置：
#   git config --global url."https://gitee.com/mirrors/".insteadOf "https://github.com/"
# ============================================================================
set -uo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
TP="$ROOT/third_party"
mkdir -p "$TP"

git_clone() {
  local url="$1" dest="$2" branch="${3:-}"
  if [ -e "$dest/.git" ]; then
    echo "[skip] $dest 已存在"; return 0
  fi
  echo "== 克隆 $url -> $dest =="
  local b=""; [ -n "$branch" ] && b="--branch $branch --single-branch"
  if git clone --depth 1 $b "$url" "$dest" 2>/dev/null; then return 0; fi
  echo "   github 失败，尝试 gitee 镜像 ..."
  local gitee="${url/github.com/gitee.com}"
  if git clone --depth 1 $b "$gitee" "$dest" 2>/dev/null; then return 0; fi
  echo "!! 克隆 $url 失败（网络/代理？），请手动下载并放到 $dest"
  return 1
}

# 1) linkit_sdk
git_clone "https://github.com/zhcg/linkit_sdk" "$TP/linkit_sdk" || true

# 2) LVGL v8.3
git_clone "https://github.com/lvgl/lvgl" "$TP/lvgl" "release/v8.3" || true

# 3) minimp3（单头文件）
if [ ! -f "$TP/minimp3/minimp3_ex.h" ]; then
  mkdir -p "$TP/minimp3"
  curl -fsSL "https://raw.githubusercontent.com/lieff/minimp3/master/minimp3_ex.h" \
       -o "$TP/minimp3/minimp3_ex.h" 2>/dev/null \
    || echo "!! 下载 minimp3_ex.h 失败，请手动获取"
  curl -fsSL "https://raw.githubusercontent.com/lieff/minimp3/master/minimp3.h" \
       -o "$TP/minimp3/minimp3.h" 2>/dev/null || true
fi

echo
echo "== 完成。依赖位置：=="
echo "   linkit_sdk -> $TP/linkit_sdk"
echo "   lvgl       -> $TP/lvgl"
echo "   minimp3    -> $TP/minimp3"
echo "   minmea     -> $TP/minmea (已 vendored)"
echo
echo "随后即可："
echo "   make            # 交叉编译到 MT2523"
echo "   make sim && ./build/w2_sim   # PC 上直接运行仿真"
