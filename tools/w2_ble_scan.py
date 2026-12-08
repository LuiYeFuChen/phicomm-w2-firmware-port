# -*- coding: utf-8 -*-
"""持续扫描 W2 手表 BLE 广播，发现即打印 GATT 服务与特征。

用法：python tools/w2_ble_scan.py [秒数]
发现含 phicomm/watch/dd 的设备名或含 0x18A0 服务的设备时高亮输出。
"""
import asyncio
import sys

from bleak import BleakScanner

KEYS = ('phicomm', 'watch', 'dd', 'w2', 'band')
DOGP = '000018a0-0000-1000-8000-00805f9b34fb'


async def main(seconds=60):
    found = []
    seen = set()

    def cb(dev, adv):
        name = (dev.name or '') + ' ' + ' '.join(str(u) for u in (adv.service_uuids or []))
        low = name.lower()
        if dev.address in seen:
            return
        seen.add(dev.address)
        hit = any(k in low for k in KEYS) or DOGP in low
        tag = '  <<< W2?' if hit else ''
        print('%-38s %-17s rssi=%-4s %s%s' % (
            (dev.name or '')[:38], dev.address,
            getattr(adv, 'rssi', '?'), ' '.join(str(u) for u in (adv.service_uuids or []))[:60], tag),
            flush=True)
        if hit:
            found.append(dev)

    print('scanning %ds (Ctrl+C to stop)...' % seconds, flush=True)
    try:
        async with BleakScanner(detection_callback=cb):
            await asyncio.sleep(seconds)
    except KeyboardInterrupt:
        pass
    if found:
        print('\n=== W2 candidates ===')
        for d in found:
            print(d.name, d.address, getattr(d, 'details', ''))
    else:
        print('\nNo W2/DOGP device found in %ds' % seconds)


if __name__ == '__main__':
    secs = int(sys.argv[1]) if len(sys.argv) > 1 else 60
    asyncio.run(main(secs))
