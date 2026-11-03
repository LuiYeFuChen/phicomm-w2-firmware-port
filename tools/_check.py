#!/usr/bin/env python3
# 静态校验：本地头文件引用解析 + 括号/花括号/方括号平衡（不含 third_party 第三方源码）
import os, re, sys

# 工程根目录（脚本所在目录的上一级），不写死绝对路径，换机器也能跑
ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))

# SIM 构建的包含搜索目录
INC_DIRS = [ROOT, os.path.join(ROOT,"apps"), os.path.join(ROOT,"apps","watchface"), os.path.join(ROOT,"apps","widgets"),
            os.path.join(ROOT,"apps","audio"), os.path.join(ROOT,"hal"),
            os.path.join(ROOT,"hal","drivers"), os.path.join(ROOT,"hal","gnss"),
            os.path.join(ROOT,"port","sim"), os.path.join(ROOT,"third_party","minmea")]

def find_local_inc(path):
    d = os.path.dirname(path)
    cands = [os.path.join(d, path) for path in []]  # placeholder
    return d

problems = []
files = []
for dp,_,fs in os.walk(ROOT):
    if "third_party" in dp:  # 跳过第三方源码
        continue
    for f in fs:
        if f.endswith((".c",".h")):
            files.append(os.path.join(dp,f))

def resolve(inc, fromfile):
    d = os.path.dirname(fromfile)
    # 1) 相对当前文件目录
    p = os.path.join(d, inc)
    if os.path.exists(p): return p
    # 2) 包含搜索目录
    for sd in INC_DIRS:
        p = os.path.join(sd, inc)
        if os.path.exists(p): return p
    return None

# 去掉注释与字符串/字符字面量，便于括号计数
def strip(src):
    out = []
    i, n = 0, len(src)
    while i < n:
        c = src[i]
        if c == '/' and i+1 < n and src[i+1] == '/':
            while i < n and src[i] != '\n': i += 1
            continue
        if c == '/' and i+1 < n and src[i+1] == '*':
            i += 2
            while i+1 < n and not (src[i] == '*' and src[i+1] == '/'):
                i += 1
            i += 2
            continue
        if c == '"' or c == "'":
            q = c
            i += 1
            while i < n and src[i] != q:
                if src[i] == '\\': i += 1  # 跳过转义
                i += 1
            i += 1
            continue
        out.append(c)
        i += 1
    return ''.join(out)

def balance(src, path):
    pairs = {')':'(', ']':'[', '}':'{'}
    opens = set('([{')
    stack = []
    for ch in src:
        if ch in opens:
            stack.append(ch)
        elif ch in pairs:
            if not stack or stack[-1] != pairs[ch]:
                return f"括号不匹配 near {ch}"
            stack.pop()
    if stack:
        return f"未闭合括号: {stack}"
    return None

inc_re = re.compile(r'#\s*include\s*"([^"]+)"')
# 这些头来自 linkit_sdk 或 fetch_deps 拉取的第三方，属预期外部依赖，跳过缺失检查
EXTERNAL = {"hal_gpio.h","hal_i2c_master.h","hal_uart.h","hal_pmu.h","hal_display_dsi.h",
            "mtk_os.h","bt_a2dp.h","minimp3_ex.h","minimp3.h"}

def guarded(src, idx):
    # 粗略判断是否处于 #ifdef W2_AUDIO_USE_MINIMP3 之类保护内（仅用于 minimp3 提示）
    return False

for fp in files:
    try:
        with open(fp, encoding="utf-8", errors="replace") as fh:
            src = fh.read()
    except Exception as e:
        problems.append(f"[读失败] {fp}: {e}")
        continue
    # 本地 include 解析
    for m in inc_re.finditer(src):
        inc = m.group(1)
        base = os.path.basename(inc)
        if base in EXTERNAL:
            continue
        if not resolve(inc, fp):
            problems.append(f"[头文件缺失] {os.path.relpath(fp,ROOT)} -> {inc}")
    # 括号平衡
    clean = strip(src)
    b = balance(clean, fp)
    if b:
        problems.append(f"[括号平衡] {os.path.relpath(fp,ROOT)}: {b}")

print(f"扫描文件数: {len(files)}")
if problems:
    print(f"发现问题 {len(problems)} 条:")
    for p in problems:
        print("  -", p)
    sys.exit(1)
else:
    print("OK: 所有本地头文件引用均可解析，括号/花括号/方括号全部平衡。")
