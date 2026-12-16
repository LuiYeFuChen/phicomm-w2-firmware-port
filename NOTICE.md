# NOTICE — Scope of the MIT License

The MIT license in [LICENSE](LICENSE) applies only to the original source code
and documentation authored on the `main` branch of this repository. It does
**not** apply to the reverse-engineering archive on the
`archive/backup-20261216` branch, nor to the following materials:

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

For the full scope of third-party and archived firmware materials, including
the `archive/backup-20261216` branch, see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

完整第三方与归档固件材料（含 `archive/backup-20261216` 分支）的授权声明见
[THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md)；中文说明另见
[README「第三方组件与许可」](README.md#第三方组件与许可)。
