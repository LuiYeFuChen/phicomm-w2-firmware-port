#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""w2_data_parser.py —— W2 下行数据块（cmd 0x21）payload 解析器。

解析官方 App 抓包里 `cmd 0x20/0x22 请求 → cmd 0x21 返回` 的数据块内部字段。
本模块只吃 payload（0xA0 帧的 [8 .. frame_len-2]）；帧/信封层的解析请用
`tools/w2_client.py::parse_response()`。

## 已确证结构（全部来自真机抓包，见 docs/BLE下行数据解析.md）

单包 payload 共享 10 字节通用头：

```
偏移  长度  字段       含义
0     1     type       类型回显（0x20 实时 / 0x25 采样 / 0x26 日统计）
1..7  7     reserved   全 0
8     1     data_len   = len(payload) - 10  【证】5/5 单包样本
9     1     data_len2  = data_len           【证】5/5 单包样本
```

type 0x20（实时，len=22）：`@10=00`、`@11..13=02 00 00`、`@14..15=大端 u16`
（两次会话 497 / 81，【推】实时步数）、`@16..19=0`、`@20..21=01 01`。

type 0x25（采样，len=39）：`@10=01`、`@11..14=大端 u32 时刻`
（抓到 16:48:13 / 16:48:18，精确到秒），其余全 0（本次样本无生理值）。

type 0x26（日统计，单包 len=63）：`@10=01`、`@11..14=大端 u32`，
值为当天 UTC 00:00:00（0x6B04D380 = 2026-11-24）。

## 分包样本另论【证】
type 0x26 分包 payload（91B）头部为 `26 00 00 00 00 00 00 01 D5 F0 09 6A FA 47 80`：
`@7=01`（分包标记）、`@8..10=D5 F0 09`（非长度字段）、`@11..14` 起为大端时间戳。
帧头 `a0 03 01/02 ...` = total 3 包 / cur 1、2，抓包只存了 2 包，第 3 包丢失。
相邻时间戳差 86400 秒、payload 偏移步长 52 字节 → 52 字节/日记录。

置信度：【证】=真机抓包逐字节；【推】=少量样本推断；【未】=待更多抓包验证。
"""
import struct
import sys
from datetime import datetime, timezone

HDR_TYPE = 0
HDR_LEN_A = 8
HDR_LEN_B = 9
HDR_FLAG = 10
HDR_TS = 11
HDR_SIZE = 10

TYPE_TOTAL = 0x20
TYPE_SPORTS = 0x21
TYPE_PLAN_SPORTS = 0x22
TYPE_HR = 0x23
TYPE_SLEEP = 0x24
TYPE_STATS = 0x25
TYPE_TIME_STEP = 0x26

# 7 类语义全部由反汇编硬证据定名（tbb@0x80adeb4 + 字面量池字符串 + 回包调用链），
# 见 docs/逆向_BT命令跳转表.txt、docs/逆向_MMIBT字符串.txt、docs/BLE下行数据解析.md §3.4。
TYPE_NAMES = {
    TYPE_TOTAL: "总量计数(total count)",
    TYPE_SPORTS: "运动记录(sports)",
    TYPE_PLAN_SPORTS: "计划运动(PLAN sports)",
    TYPE_HR: "心率(HR)",
    TYPE_SLEEP: "睡眠(SLEEP)",
    TYPE_STATS: "统计(STATISTICS)",
    TYPE_TIME_STEP: "时间步数(TIME STEP)",
}

# 抓包实际见过的三类（0x20/0x25/0x26）的字段解析器
TYPE_REALTIME = TYPE_TOTAL
TYPE_SAMPLE = TYPE_STATS
TYPE_DAILY = TYPE_TIME_STEP

DAY_RECORD_STRIDE = 52  # 【证】相邻记录时间戳差 86400s、偏移差 52B

# 合理 Unix 区间：下限放宽到 2018（0x5A497A61）——真机恢复出厂后 RTC 回 2018-01-01，
# 上限 2038（0x7FFFFFFF，u32 边界）。旧抓包 2026=0x6B05BFCD 也在其中。
TS_MIN = 0x50000000  # 2018-07
TS_MAX = 0x7FFFFFFF  # 2038-01 (u32 signed 上界)


def _be32(buf, off):
    return struct.unpack_from(">I", buf, off)[0]


def _be16(buf, off):
    return struct.unpack_from(">H", buf, off)[0]


def _ts_str(sec):
    try:
        return datetime.fromtimestamp(sec, tz=timezone.utc).strftime("%Y-%m-%d %H:%M:%S UTC")
    except (ValueError, OverflowError, OSError):
        return "<invalid %d>" % sec


def _is_day_boundary(sec):
    """是否 UTC 日界 00:00:00——真机日记录的锚点特征是整日界，用它杜绝滑动扫描误报。"""
    if not (TS_MIN <= sec <= TS_MAX):
        return False
    try:
        dt = datetime.fromtimestamp(sec, tz=timezone.utc)
        return dt.hour == 0 and dt.minute == 0 and dt.second == 0
    except (ValueError, OverflowError, OSError):
        return False


def _header_info(pl):
    """返回 (type, len_field_ok, is_split)。不因长度字段不符就拒绝——分包样本例外。"""
    if len(pl) < HDR_SIZE + 5:
        raise ValueError("payload 太短：%d 字节" % len(pl))
    t = pl[HDR_TYPE]
    if t not in TYPE_NAMES:
        raise ValueError("未知数据块类型 0x%02X" % t)
    a, b = pl[HDR_LEN_A], pl[HDR_LEN_B]
    expect = len(pl) - HDR_SIZE
    return t, (a == b == expect), (pl[7] != 0 or a != b)


def _base(pl, t, len_ok, is_split):
    return {
        "type": t,
        "type_name": TYPE_NAMES[t],
        "len": len(pl),
        "len_field_ok": len_ok,
        "is_split": is_split,
    }


def parse_realtime(pl, t, len_ok, is_split):
    d = _base(pl, t, len_ok, is_split)
    d.update({
        "flag": pl[HDR_FLAG],
        "prefix_11_13": pl[11:14].hex(),
        "counter_be16": _be16(pl, 14),   # 【推】实时步数
        "reserved": pl[16:20].hex(),
        "tail": pl[20:22].hex(),
        "confidence": "【证】结构 / 【推】counter 语义",
    })
    return d


def parse_sample(pl, t, len_ok, is_split):
    ts = _be32(pl, HDR_TS)
    d = _base(pl, t, len_ok, is_split)
    d.update({
        "flag": pl[HDR_FLAG],
        "timestamp": ts,
        "timestamp_str": _ts_str(ts),
        "nonzero": [(i, b) for i, b in enumerate(pl[HDR_SIZE:], HDR_SIZE) if b],
        "confidence": "【证】时刻字段 / 【未】生理值（样本全 0）",
    })
    return d


def parse_generic(pl, t, len_ok, is_split):
    """0x21/0x22/0x23/0x24 通用骨架：头 + @11 主时间戳 + 非零字节图。

    不做全字节滑动扫描——范围放宽到 2018 后，全 0 区的任意 4 字节都可能误命中，
    只认 @11 这个已确证的时间戳偏移。真机抓到有数据的回包后再写专用解析器。
    """
    d = _base(pl, t, len_ok, is_split)
    ts = _be32(pl, HDR_TS)
    main_ts = None
    if TS_MIN <= ts <= TS_MAX:
        main_ts = {"offset": HDR_TS, "ts": ts, "date_str": _ts_str(ts)}
    d.update({
        "flag": pl[HDR_FLAG],
        "main_timestamp": main_ts,
        "data_preview": pl[HDR_SIZE:HDR_SIZE + 16].hex(),
        "nonzero": [(i, b) for i, b in enumerate(pl) if b],
        "confidence": "【证】通用头 / 【未】字段语义（该类暂无有数据的真机样本）",
    })
    return d


def parse_daily(pl, t, len_ok, is_split):
    ts = _be32(pl, HDR_TS)
    d = _base(pl, t, len_ok, is_split)
    d.update({
        "flag": pl[HDR_FLAG],
        "timestamp": ts,
        "timestamp_str": _ts_str(ts),
        "anchors": [],
        "records": [],
        "confidence": "【证】日粒度时间戳+52B步长 / 【未】记录内字段语义",
    })
    # 滑动扫描 UTC 日界（00:00:00）的大端 u32 作为每日记录锚点。
    # 必须用日界过滤——只按数值范围会把全 0 区的字节误判成时间戳。
    anchors = []
    for off in range(HDR_TS, len(pl) - 3):
        v = _be32(pl, off)
        if _is_day_boundary(v):
            anchors.append((off, v))
    d["anchors"] = [{"offset": off, "ts": v, "date": _ts_str(v)[:10]}
                    for off, v in anchors]
    if len(anchors) >= 2:
        d["stride_bytes"] = [anchors[i + 1][0] - anchors[i][0]
                             for i in range(len(anchors) - 1)]
        d["delta_seconds"] = [anchors[i + 1][1] - anchors[i][1]
                              for i in range(len(anchors) - 1)]
    for off, v in anchors:
        rec = pl[off:off + DAY_RECORD_STRIDE]
        d["records"].append({
            "offset": off,
            "date": _ts_str(v)[:10],
            "timestamp": v,
            "nonzero": [(i + off, b) for i, b in enumerate(rec) if b],
            "hex": rec.hex(),
        })
    return d


def parse_payload(pl):
    """自动分派解析一个 cmd 0x21 payload。返回结构化 dict。"""
    if isinstance(pl, str):
        pl = bytes.fromhex(pl.replace(" ", ""))
    t, len_ok, is_split = _header_info(pl)
    if t == TYPE_REALTIME:
        return parse_realtime(pl, t, len_ok, is_split)
    if t == TYPE_SAMPLE:
        return parse_sample(pl, t, len_ok, is_split)
    if t == TYPE_DAILY:
        return parse_daily(pl, t, len_ok, is_split)
    return parse_generic(pl, t, len_ok, is_split)


def report(pl):
    d = parse_payload(pl)
    flag = " split" if d["is_split"] else ""
    base = "%s(len=%d%s)" % (d["type_name"], d["len"], flag)
    if d["type"] == TYPE_REALTIME:
        return "%s counter=%d tail=%s" % (base, d["counter_be16"], d["tail"])
    if d["type"] == TYPE_SAMPLE:
        return "%s %s" % (base, d["timestamp_str"])
    if d["type"] in (TYPE_SPORTS, TYPE_PLAN_SPORTS, TYPE_HR, TYPE_SLEEP):
        mts = d.get("main_timestamp")
        return "%s ts=%s nonzero=%d (通用骨架)" % (
            base, mts["date_str"] if mts else "<none>", len(d["nonzero"]))
    return "%s %s anchors=%d records=%d" % (
        base, d["timestamp_str"], len(d["anchors"]), len(d["records"]))


# ---------------------------------------------------------------------------
# 自测（样本全部来自 capture_reads.json / replay_results.json 真机抓包）
# ---------------------------------------------------------------------------
SAMPLES = [
    ("0x20-a", "20000000000000000c0c0002000001f1000000000101"),
    ("0x20-b", "20000000000000000c0c000200000051000000000101"),
    ("0x25-a", "25000000000000001d1d016b05bfcd000000000000000000000000000000000000000000000000"),
    ("0x25-b", "25000000000000001d1d016b05bfd2000000000000000000000000000000000000000000000000"),
    ("0x26-single", "26000000000000003535016b04d380000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000"),
    ("0x26-split", "2600000000000001d5f0096afa47800000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000000006afb9900000000000000000000000000000000000000000000000000"),
    # 真机新样本（恢复出厂后 RTC=2018-01-01），来自 live fetch 0x24/0x25/0x26
    ("0x24-live", "24000000000000001d1d015a497a61" + "00" * 24),
    ("0x25-live", "25000000000000001d1d015a497a61" + "00" * 24),
    ("0x26-live", "26000000000000001d1d015a497a61" + "00" * 24),
    # 真机增量块（用户测心率后；@17/@20=0x48=72 疑为心率 bpm）
    ("0x25-live-hr", "25000000000000001d1d015a497c5d5247480000480000000000000000001c0000001500000001"),
    # 真机全量块（0xfe 清空后第一轮；4 类 type 数据体相同，这里存 0x23那条）
    ("0x23-live-full", "23000000280000001f1f02002069f3d924b4528180129062d11e149186922148a8942a2e3080800000"),
]


def selftest():
    ok = 0
    for name, hx in SAMPLES:
        pl = bytes.fromhex(hx)
        d = parse_payload(pl)
        assert d["len"] == len(pl)
        print("[%s] %s" % (name, report(pl)))
        ok += 1
    # 单包样本的长度字段必须自洽；分包样本必须被标记出来
    for name, hx in SAMPLES[:5]:
        assert parse_payload(bytes.fromhex(hx))["len_field_ok"], name
    ok += 1
    print("[len-field] 5/5 单包样本 [8]=[9]=len-10 OK")
    assert parse_payload(bytes.fromhex(SAMPLES[5][1]))["is_split"]
    ok += 1
    print("[split] 分包样本被识别 OK")
    # 长度字段负例
    bad = bytearray.fromhex(SAMPLES[0][1])
    bad[8] ^= 0xFF
    assert not parse_payload(bytes(bad))["len_field_ok"]
    ok += 1
    print("[len-field-neg] 长度字段改坏被标记 OK")
    # 时间戳语义
    d = parse_payload(bytes.fromhex(SAMPLES[5][1]))
    assert [r["date"] for r in d["records"]] == ["2026-11-16", "2026-11-17"]
    assert d["delta_seconds"] == [86400]
    assert d["stride_bytes"] == [DAY_RECORD_STRIDE]
    ok += 1
    print("[daily] 日记录 2026-11-16/17，Δ86400s，步长 52B OK")
    # 采样时刻精确到秒
    d1 = parse_payload(bytes.fromhex(SAMPLES[2][1]))
    d2 = parse_payload(bytes.fromhex(SAMPLES[3][1]))
    assert d1["timestamp_str"] == "2026-11-24 16:48:13 UTC"
    assert d2["timestamp_str"] == "2026-11-24 16:48:18 UTC"
    ok += 1
    print("[sample] 两次采样 16:48:13 / 16:48:18（差 5s）OK")
    # type 0x23 心率走通用骨架（无真机样本，验证分派不崩）
    hr = "23000000000000000c0c00000000000000"
    d = parse_payload(bytes.fromhex(hr))
    assert d["type"] == TYPE_HR and "通用" in d["confidence"]
    ok += 1
    print("[hr-generic] type 0x23 走通用骨架 OK  -> %s" % report(hr))
    print("\n自测通过：%d 项" % ok)
    return 0


def main(argv):
    if "--selftest" in argv:
        return selftest()
    if len(argv) >= 1:
        print(report(argv[0]))
        return 0
    print(__doc__)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
