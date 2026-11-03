#!/usr/bin/env bash
# 用工程真实的 ARM 参数把 LVGL 全量源码编一遍（模拟 `make` 的 LVGL_SRC 部分）
set -u
cd "$(dirname "$0")/.." || exit 1
OUT=build/armtest/lvgl
mkdir -p "$OUT"
: > build/armtest/lvgl_fail.txt

CFLAGS="-mcpu=cortex-m4 -mthumb -mfloat-abi=hard -mfpu=fpv4-sp-d16 -Os -Wall -Wextra \
 -I. -Iapps -Iapps/watchface -Iapps/widgets -Iapps/audio -Ihal -Ihal/drivers -Ihal/gnss \
 -Ithird_party/minmea -Ithird_party -DLV_CONF_INCLUDE_SIMPLE"

count=0
find third_party/lvgl/src -name '*.c' -print0 | while IFS= read -r -d '' f; do
    o="$OUT/$(printf '%s' "$f" | tr '/' '_' | sed 's/\.c$/.o/')"
    if ! arm-none-eabi-gcc $CFLAGS -c "$f" -o "$o" 2>>build/armtest/lvgl_fail_raw.txt; then
        echo "$f" >> build/armtest/lvgl_fail.txt
    fi
    count=$((count + 1))
    printf '%s' "$count" > build/armtest/lvgl_count.txt
done

echo "compiled=$(cat build/armtest/lvgl_count.txt 2>/dev/null) failed=$(wc -l < build/armtest/lvgl_fail.txt)"
