#!/usr/bin/env python3
# -*- coding: utf-8 -*-
"""批量抓取所有数据 type 的真机回包，落盘为 live_capture.json。

前置：手表开机 + BLE 广播 + 官方固件 + 已 bind（uid 可任意，恢复出厂后重新 bind）。
用法：
    python tools/w2_fetch_capture.py --addr AA:BB:CC:DD:EE:FF --uid 43630099
    python tools/w2_fetch_capture.py --addr <MAC> --uid <id> --types 0x20,0x25,0x26,0x24
"""
import argparse
import asyncio
import json
import sys
import time

sys.path.insert(0, __import__("os").path.dirname(__import__("os").path.abspath(__file__)))
import w2_client as w

TYPES_ALL = (0x20, 0x21, 0x22, 0x23, 0x24, 0x25, 0x26)


async def fetch_one(cli, dtype):
    """返回 (dtype, raw_hex, payload_hex or None, error)。"""
    try:
        tag = w.tag_of(0x20)
        pkt = w.build_probe_frame(0x20, dtype, tag=tag)
        await cli._client.write_gatt_char(w.CHAR_TX_UUID, pkt, response=True)
        raw = b""
        empty = 0
        for _ in range(20):
            try:
                chunk = bytes(await asyncio.wait_for(
                    cli._client.read_gatt_char(w.CHAR_RX_UUID), timeout=0.6))
            except asyncio.TimeoutError:
                chunk = b""
            if not chunk:
                empty += 1
                if empty >= 3:
                    break
                continue
            empty = 0
            raw += chunk
        if not raw:
            return dtype, "", None, "no_response"
        by_seq = {}
        for _text, extra in w.split_envelopes(raw):
            i = extra.find(b"\xa0")
            if i < 0:
                continue
            try:
                p = w.parse_frame(extra[i:])
            except ValueError:
                continue
            by_seq.setdefault(p["total"], p["payload"])
        payload = b"".join(by_seq[k] for k in sorted(by_seq))
        return dtype, raw.hex(), payload.hex(), None
    except Exception as exc:  # noqa: BLE001
        return dtype, "", None, "%s: %s" % (type(exc).__name__, exc)


async def main(addr, uid, types, out):
    # ★ 每个 type 独立连接 + 完整 bootstrap：真机实测连续请求会静默
    #   （单通道状态机，一次连接只可靠响应一条数据请求；见 live_capture 首轮失败）
    results = []
    print("fetching %d types (fresh connect + bootstrap each) ..." % len(types))
    for dt in types:
        cli = w.W2Client(addr, verbose=False)
        try:
            await cli.connect()
            await cli.sync_version()
            await cli.sync_time(int(time.time()), 28800000)
            if uid:
                await cli.bind(uid)
                await cli.login(uid)
            # 0xfe 清空/进入数据模式：不加则 0x23/0x24 静默（真机实测）
            await cli._client.write_gatt_char(
                w.CHAR_TX_UUID, w.build_excd(0xfe, b"\x00", tag=3), response=True)
            try:
                await asyncio.wait_for(
                    cli._client.read_gatt_char(w.CHAR_RX_UUID), timeout=1.0)
            except asyncio.TimeoutError:
                pass
            await asyncio.sleep(0.8)
            dtype, raw, payload, err = await fetch_one(cli, dt)
        except Exception as exc:  # noqa: BLE001
            dtype, raw, payload, err = dt, "", None, "%s: %s" % (type(exc).__name__, exc)
        finally:
            try:
                await cli.disconnect()
            except Exception:
                pass
        rec = {
            "type": "0x%02X" % dt,
            "name": w.DATA_TYPE_NAMES.get(dt, "?"),
            "ts": time.strftime("%Y-%m-%d %H:%M:%S"),
            "raw": raw,
            "payload": payload,
            "error": err,
            "plen": (len(payload) // 2) if payload else 0,
        }
        results.append(rec)
        print("  %s %-18s plen=%-3d %s" % (
            rec["type"], rec["name"], rec["plen"], err or "OK"))
        await asyncio.sleep(0.5)
    with open(out, "w", encoding="utf-8") as fh:
        json.dump({"addr": addr, "uid": uid,
                   "captured_at": time.strftime("%Y-%m-%d %H:%M:%S"),
                   "results": results}, fh, ensure_ascii=False, indent=2)
    print("\nsaved %s (%d records)" % (out, len(results)))
    return 0


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--addr", required=True)
    ap.add_argument("--uid", type=lambda s: int(s, 0), default=43630099)
    ap.add_argument("--types", default=",".join("0x%02X" % t for t in TYPES_ALL))
    ap.add_argument("--out", default="live_capture.json")
    a = ap.parse_args()
    types = [int(t, 0) for t in a.types.split(",")]
    raise SystemExit(asyncio.run(main(a.addr, a.uid, types, a.out)))
