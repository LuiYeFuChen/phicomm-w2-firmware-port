# NOTICE — Scope of the MIT License

The MIT license in [LICENSE](LICENSE) applies only to the original source code
and documentation authored in this repository. It does **not** apply to the
following materials:

- `oem/cmh1000/os.checked.dram.0x40000400` (43 KB) and
  `oem/cmh1000/os.checked.iram.0x40080000` (332 KB) — firmware images extracted
  from a physical PHICOMM W2 watch. They are retained **solely as reverse-
  engineering evidence** for analyzing the SPI3 firmware download protocol.
  Copyright remains with the original rightsholders. No license to use,
  redistribute, or incorporate them into products is granted.
- `third_party/linkit_sdk` — MediaTek proprietary code, not distributed by
  this repository; fetched locally by `scripts/fetch_deps.sh`.
- Third-party components under their own licenses (LVGL: MIT, minmea: WTFPL v2,
  minimp3: CC0). See the README for details.

PHICOMM, MediaTek, and product names are trademarks of their respective
owners. This project is not affiliated with, endorsed by, or authorized by
PHICOMM or MediaTek.

中文说明见 [README「第三方组件与许可」](README.md#第三方组件与许可)。
