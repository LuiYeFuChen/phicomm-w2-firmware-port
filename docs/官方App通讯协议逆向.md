# 斐讯 W2 · App 私有通讯协议逆向规格

日期：2026-11-07
对象：`_dumps/flash_4m.bin`（原厂固件 4 MB）
方法：源码路径/日志字符串定位 → TBB/TBH 跳转表反汇编 → 常量还原 → SDK 交叉验证
置信度标记：**【证】**=反汇编或实读硬证据， **【推】**=由日志/上下文推断， **【未】**=尚未确定

---

## 0. 结论先行

协议不是标准profile，而是**双模蓝牙 + 自定义二进制帧**：

| 层 | 结论 |
|---|---|
| 主通道 | **BLE GATT「DOGP」**：服务 `0x18A0`，写 `0x2AA1`、读/通知 `0x2AA0` 【证】 |
| 辅通道 | **经典蓝牙 SPP / RFCOMM**（大数据、表盘/音乐/FOTA 传输）【证】 |
| iOS 通知 | **ANCS**（`bt_ancs_common.c`、`[ANCSapp]` 全套日志）【证】 |
| 帧 | 同步头 `0xA?` + 分包头 + subcmd + payload + **累加和校验** 【证】 |
| 命令 | 主 cmdID 9 个 + 49 项 subcmd + 数据同步 7 类 + FOTA 子命令 【证】 |
| 业务 | 握手 → 绑定(user id) → 登录 → 对时/配置 → 数据同步 / OTA 【证】 |

源码主文件：`project/mt2523_watch/apps/phicomm_W2/src/bt_all/mmi_bt_protocal.c`，
机器码落在 `0x080AC000~0x080AF600`（由该区字面量池集中引用协议日志字符串确认）【证】。

---

## 1. 传输层

### 1.1 BLE GATT — DOGP（Data Over GATT Profile）【证】

SDK 定义 `middleware/MTK/bt_notify/inc/dogp/ble_dogp_common.h`：

| 项 | UUID | handle | 属性 |
|---|---|---|---|
| Primary Service | **`0x18A0`** (`000018A0-0000-1000-8000-00805F9B34FB`) | — | — |
| Read / Notify Char | **`0x2AA0`** | `0x0022` | READ + NOTIFY，带 CCCD |
| Write Char | **`0x2AA1`** | `0x0025` | WRITE |
| **W2 额外特征** | **`0x2AA2`** | 【未】 | 固件 GATT 属性表 `0x08249360` 出现，SDK 无定义，疑为 W2 自定义大数据通道 |

固件 `0x08249340~0x08249390` 的 GATT 属性表实读（小端 16-bit UUID + 128-bit base `...00805F9B34FB`）：

```
0x08249350  a1 2a 00 00 fb 34 9b 5f 80 00 00 80 00 10 00 00   ← 0x2AA1
0x08249360  a2 2a 00 00 ...                                     ← 0x2AA2
0x08249378  a0 18 00 00 ...                                     ← 0x18A0 service
```

`DOGP_LOW_POWER_TIMER`、`BLE dogp update connection interval ...`、
`Get the switch high speed command.` 说明 DOGP 会在空闲时降速、大数据前切高速连接间隔【证】。

### 1.1b 空中外层信封（App 侧逆向补充，2026-11-07）【证】

对配套 App《斐讯运动》3.1.3043.0 反编译（见 `docs/官方App逆向_斐讯运动.md`）确认，
GATT/SPP 载荷在 0xA0 业务帧**之外**还有一层封装，由 App 的 `libCommand.so` 编解码。

#### 真正的封装格式（2026-11-08 反汇编 `getDataCmdFromJni` + 辅助函数 0x1170 修正）【证】

**不是** ASCII 文本头，而是 8 字节二进制头 + 文本内容：

```
┌──────────────┬────────────────┬────────────────────┬──────┐
│ F0 F0 F0 F1  │ len (u32 大端) │ 文本（ASCII 命令）  │ 0x00 │
└──────────────┴────────────────┴────────────────────┴──────┘
  len = strlen(文本) + 1   （把结尾 NUL 算进去）
  总长 = 8 + len = strlen + 9
```

反汇编依据（libCommand.so 0x1170）：

```asm
movs r1,#0x82 / bl che_rc4_set_key        ; 空实现
blx  strlen                                ; r6 = len
blx  malloc(len+1) / bl che_rc4_process    ; 纯 memcpy
add.w r0, r6, #9  / blx malloc             ; 总长 = len + 9
strb 0xF0 -> out[0], out[1], out[2]
strb 0xF1 -> out[3]
strb (len+1)>>24/>>16/>>8/&0xFF -> out[4..7]
copy tmp[0..len] -> out[8..8+len]          ; 含结尾 NUL，共 len+1 字节
```

文本部分 = `"<命令字> <参数>"`，命令字（旧称"魔数"）与类型码对应：

| 类型码 | 1 | 2 | 3 | 4 | 5 | 6 | 7 |
|---|---|---|---|---|---|---|---|
| 命令字 | `DATA` | `SYNC` | `MAPX` | `MAPD` | `CAPC` | `MREE` | `EXCD` |

- 接收侧 `getCmdTypeFromJni` 在**去掉 8 字节头之后**比较前 4 字节；
  `getDataLenthFromJni` 读的就是头里的 u32，之前"`atoi(buf+5)`"的结论作废。
- 固件侧 8 字节头完全对得上：`[BTnotify]cmd header %x %x %x %x %x %x %x %x`
  （`bt_notify_parse_header`，固件 0x082875ed 处字符串）。
- 固件 br_notify 侧命令字全集（flash 0x08287xxx 字符串表）：
  `DATA` `SYNC` `REQV` `VERN` `ACKY` `ACKN` `EXCD` `ANDROID` `IOS` `NOTIFY`，
  版本号字符串 `350`，数据应答体 `mtkack mtkack 0 2 ok`，
  FSM：idle → sync/reqv/data/ext_data/cmd，各有 `Send ACK[1..4]`。
- so 内 `che_rc4_set_key` 是空函数、`che_rc4_process` 只是 memcpy ——
  **"RC4 加密"是伪装，空中数据明文**。

#### 实测观察（2026-11-08）

自研 App 首次连上 W2 后写入一包（旧格式，无 F0F0F0F1 头），设备 54 ms 后
回了 14 字节裸文本 `ios indication`——该字符串在固件 flash 0x0824880f，
紧挨 `[BLE_DOGP] ble_dogp_adp_evt_handler: ready to write send`，
属 **DOGP 适配层"首次写入"的固定哑包**，不是协议应答，正式实现里应忽略。

### 1.2 经典蓝牙 SPP / RFCOMM【证】

- `spp_server_task`、`Hello, SPP Server!`、`bt_notify_service_spp_data_ind1`、
  `SUBCMD_WATCH_SPP_TRANS`、`GATT mode Start to send data.` / `SPP mode Start to send data.`
- 固件里命中标准 SPP UUID `0x1101` 两次（`0x0823DB8C`、`0x08293E9B`）【证】；
  SDK 注释里 bt_notify 常用的 `0xFF01` 自定义 UUID 在本固件 **0 次命中**。
- SPP 数据侧有完整 XML 解析常量（`<!ENTITY`、`<!DOCTYPE`、`<?xml`、`<![CDATA[`、`&lt;` 等），
  来自 `middleware/MTK/bt_notify/src/xml_main.c`，用于**通知消息**解析【证】。

### 1.3 设备标识【证】

原厂 AT 日志 `atlog/atcommand_log` 里留有出厂写入记录：

| NVDM group/item | 值 |
|---|---|
| `factory_setting / barcode_str_config` | `REDACTED0`（条码/K 码） |
| `STA / MacAddr` | `AA:BB:CC:DD:EE:FD`（WiFi） |
| `BT / ble_address` | `AABBCCDDEEFF`（BLE，比 WiFi +1） |
| `BT / address` | `AABBCCDDEEFE`（经典蓝牙，再 +1） |

广播/设备名候选：`PHICOMM_WATCH_XX`、`PHICOMM_BAND_BT`、`DDphicomm_watch`、`@PHICOMM_3C`。
绑定二维码 `QRcode/BindQRcode.bmp` 内容由 `getPhiBLEAddress` + `QRCODE_TEXT` 生成【推】。

---

## 2. 帧格式【证】

`_mmi_bt_recv_cb`（`0x080AC4C4`）与命令分发（`0x080AC744`）反汇编还原：

```
偏移  字段              说明
----  ----------------  --------------------------------------------
[0]   SYNC / VER        (buf[0] & 0xF0) 必须 == 0xA0，否则 "Sync header error!"
                        低 4 位可变【推：版本号或包类型】
[1]   cur_pack          当前包序号
[2]   total_pack        总包数；==1 走单包路径，>1 走重组路径
[3]   total_len_hi      整条消息 16 位总长高字节  (buf[3]<<8)
[4]   total_len_lo      整条消息 16 位总长低字节  (| buf[4])
[5]   len / chk_pos     校验字节位置 = buf[5] + 6
[6]   subcmd            子命令；多包时**所有包必须相同**
                        （"Not Same subcmd in mutiple package."）
[7]   payload_len       本包 payload 长度（多包 memcpy 用）
[8..] payload           数据
[末]  CHECKSUM          = ( sum(buf[0] .. buf[recv_len-2]) ) & 0xFF
                        不等则 "Check sum error sumCheck: %x, CHK: %x"
```

关键约束【证】：

- 单包接收长度 **≤ 120 字节**（`cmp r7, #120; bhi drop`）；
- 校验字节索引 `chk_pos = buf[5] + 6`，累加范围到 `data_end_pos = recv_len - 1`；
- 多包重组缓冲写入偏移 `buf[6]` 起，后续包从 `buf[8]` 拷贝 `buf[7]` 字节；
- 重组完成条件：累计包数 == 总包数（结构体 `[r4+0]` 与 `[r4+2]` 比较）。

**ACK / 错误响应帧**【证】：默认分支（`0x080AC8B2`）构造并发送 7 字节：

```
A0 01 01 00 FE 01 <sum(buf[0..5]) & 0xFF>   → 实际为 A0 01 01 00 FE 01 A1
```

日志对应 `send ack to phone`、`generate_and_send_ack!`、`ack header/data can not be NULL`、
`Send find me ack to sp.`。

> 注：`band_sender`（`0x080AC434`）会先把数据按 `"%s %s 0 %d "` 封装成内部消息
> 再转交发送队列，因此内部消息与线上字节流不完全等同；字段语义以 `_mmi_bt_recv_cb` 为准。

---

## 3. 命令字表【证】

### 3.1 主 cmdID（`0x080AC744` 的 CMP 链）

| cmdID | 处理函数 | 语义 |
|---|---|---|
| `0x01` | `0x080ADA04` | **绑定 / 解绑 / 登录**（`process the sub [band] command`） |
| `0x02` | `0x080ACD60` | **通用 subcmd 分发**（对时、用户信息、天气、闹钟…49 项） |
| `0x03` | `0x080ADE64` | **数据同步请求**（`Get Watch W2 data`） |
| `0x04` | `0x080AE22C` | **FOTA**（版本查询/设置、分包信息） |
| `0x05` | `0x080AE3F0` | **EPO / GNSS 星历位置下发** |
| `0x06` | `0x080AE670` | 表盘索引、最近充电时间、闹钟数据 |
| `0x07` | `0x080AED0C` | **GATT ↔ SPP 传输模式切换** + echo |
| `0xDD` | `0x080AEE34` | echo / 首次连接类型 / data-transfer 回调 |
| `0xEE` | `0x080ADE64` | 同 `0x03`（数据同步的另一入口/兼容路径） |

`BAND_SHAKE_CMD` 握手由 `_mmi_bt_recv_cb` 特判，回复 `band_shaker`【证】。

### 3.2 主 subcmd 表（TBH `0x080ACE16`，49 项，命令字 `0x01..0x31`）

| subcmd | 语义（日志/行为） |
|---|---|
| `0x01` | **对时**：`Time received : 0x%02x` × 6 → 写 RTC（`get rtc time fail`） |
| `0x02` `0x03` | 【未】无独立日志，调用绑定/NVDM 写入路径 |
| `0x04` | **用户信息**：`User Info received` × 10 字节（布局见 §3.2b，App 侧已实锤） |
| `0x05` `0x06` | 【未】通用 NVDM/UI 消息写入 |
| `0x08` `0x09` | 【未】 |
| `0x0C` | **SUBCMD_FIND_ME**（找手表/找手机，单独 ACK） |
| `0x0F` | 【未】 |
| `0x10` | **切高速**：`Get the switch high speed command.`（提 BLE 连接间隔） |
| `0x20` | 【未】通用消息 |
| `0x21` | **天气同步**：`Get the weather sync command.`，含 `lati`/`lng` 经纬度字符串 |
| `0x22` | **WIFI_START**：`SUBCMD_WIFI_START` → `PHI_MSG_TYPE_DOWNLOAD_START`（开始大文件下载） |
| `0x23`–`0x25` | 下发类（队列/未标注）【未】 |
| `0x26` | 计划/配置写入（`subcmd_len`、`data_ptr[%d]`） |
| `0x27` | **删除音乐**：`MusicDelLen`、`current music[%d]=%#.4x`、UCS2 路径、unlink |
| `0x28` | 【未】 |
| `0x29` | **删除训练计划**：`DELETE PLAN`、`deletePlanNum` |
| `0x30` | 【未】 |
| `0x31` | **SUBCMD_WATCH_SPP_TRANS**：切到 SPP 通道传大数据 |
| 其余 | 指向 `0x080AD9DA` default（未实现/忽略） |

### 3.2b payload 字段布局（App《斐讯运动》反编译实锤，2026-11-07）

App 打包端（`transaction.bluetooth.a` 类 + `bluetooth.d` 读写助手）逐字节还原，
**多字节整数一律大端（BE）**【证】。

**subcmd 0x04 用户信息（10 字节）**【证】：

| 偏移 | 类型 | 字段 | App 取值 |
|---|---|---|---|
| 0..1 | u16 BE | **体重 kg** | `(short)parseDouble(getWeight())` |
| 2..3 | u16 BE | **身高 cm**【推】 | `(short)parseDouble(account.BQ())` |
| 4..7 | u32 BE | **生日 YYYYMMDD** | `birthday.split(" ")[0].replace("-","")` → parseInt |
| 8 | u8 | **性别** | parseByte(gender)，为 0 强制 1 |
| 9 | u8 | 保留 0 | 常量 0（目标步数不在此帧） |

**subcmd 0x01 对时（固件收 6 字节）**：App 侧发送的是**文本信封**（非二进制）：
- 旧格式（SYNC 类型）：`"<UTC秒> <时区毫秒>"`，24 小时制追加 `"1"`
- 新格式（EXCD 类型）：`"bnsrv_time mtk_bnapk 0 0 <len> <UTC秒> <时区毫秒>"`
- UTC 秒 = `System.currentTimeMillis()/1000`【证】；时区 = rawOffset+夏令时毫秒【证】
- 固件 dt 中间件把文本转成 6 字节二进制给 mmi_bt_protocal（4B 秒 + 2B 时区【推】），
  最终字段序需 HCI 抓包实锤【未】

**顺带解出的其它 payload 打包函数**（同一工具类，subcmd 归属待对）【证】：
- 设备能力位图（5 字节）：`"0:0:0:0:0:0:0:0"` 8 项各 1bit → `[0]`=位图，`[1..3]`=0，`[4]`=按 deviceType 查表
- 睡眠目标（8 字节）：`[0..3]`u32 BE 目标值（默认 8000）、`[4]`=入睡时、`[5]`=入睡分、`[6]`=起床时、`[7]`=起床分（默认 22:00/06:00）

### 3.3 数据同步 subcmd（TBB `0x080ADEB4`，`buf[7] - 0x20`，7 项）

| subcmd | 语义 |
|---|---|
| `0x20` | `Get Watch W2 total count.` 取数据总条数 |
| `0x21` | `Get Watch W2 sports data.` 运动数据（含运动文件同步） |
| `0x22` | `Get Watch W2 PLAN sports data.` 训练计划数据 |
| `0x23` | `Get Watch W2 HR data.` 心率 |
| `0x24` | `Get Watch W2 SLEEP data.` 睡眠 |
| `0x25` | `Get Watch W2 STATISTICS data.` 统计 |
| `0x26` | `Get Watch W2 TIME STEP data.` 分时步数 |

对应**回传/完成**子表（TBH `0x080AE02C`，`0x21..0x26`）：
`sport sync` / `training service result` / `heart rate` / `sleep` / `statistics` / `time step`
各有 `xxx send successfully` 日志，配 `SUBCMD_SPTDAT_WATCH_ACK %#.2x` 做逐包确认【证】。
同步状态量：`sync_file_total_item`、`sync_file_total_byte`、`finish sport dir update`、
`this sport file has been synced, order=%u`。

### 3.4 FOTA 子命令（TBB `0x080AE26E`，`0x01..0x05`）【证】

| 值 | 语义 |
|---|---|
| `0x03` | `SUBCMD_FOTA_SPLIT_INFO`（分包信息 + `fota_received_split_index`）、EPO location |
| `0x04` | `SUBCMD_FOTA_GET_PKG_VERSION`（返回版本字符串） |
| `0x05` | `SUBCMD_FOTA_SET_PKG_VERSION`（写入版本字符串） |

升级文件：`0:/FOTA.bin`、`0:/phicomm_new.bin`、`0:/phicomm_old.bin`、`0:/update`；
`bl_fota_bspatch_*` 做增量合并，`bt_fota_file_lzw_expand` 做 LZW 解压。

### 3.5 连接 / 传输事件（TBH `0x080AEFF0`，`0x02..0x05`）【证】

| 值 | 语义 |
|---|---|
| `0x02` | `conntection recvd %d, os_type: %d`（识别 iOS / Android） |
| `0x03` | BLE 断开 |
| `0x04` | `2dt_send BT_NOTIFY_EVENT_SEND_IND` 大数据分包发送（`dt_unite_size`、`dt_offset_send_size`、`g_dataTransferNode.g_dt_data.dt_buffer`） |
| `0x05` | 绑定状态 `bond_status = %u`、dt_port_mutex |

---

## 4. 业务流程

### 4.1 绑定 → 登录【证】

```
App ── BAND_SHAKE_CMD ──────────────> 手表   回 band_shaker
App ── cmdID 0x01 / bind (user id) ─> 手表
      Got bind request from app, user id = %d
      The user id is valid, save it.       → 写 NVDM bonded_info_%02x
      [BT] Bind device successfully, user id written done.
App ── login (user_id) ─────────────> 手表
      Got login request, user_id = %d, cur id = %d
      The user id is matched, Login done.
      否则：NOT matched / haven't been bound / user id is too long
App ── DEBOUND ────────────────────> 手表   Device DEBOUND msg / Unbind device successfully
```

`user id` 是**数值型**，解析时有长度检查（阈值 17）、逐字节 `0x02` 打印；绑定信息落 NVDM
（`Write nvdm success, bonded_info[%d].`），并有 `Delete device from Resolving List` 逻辑。

### 4.2 对时与配置【证】

`subcmd 0x01` 收 6 字节时间 → 写 RTC；`0x04` 收 10 字节用户信息 → NVDM。
`0x10` 提连接参数进高速，`0x22` 开 WiFi 下载，`0x31` 切 SPP。

### 4.3 数据同步【证】

```
App ── cmdID 0x03, subcmd 0x20 ──> 请求总条数
手表 ── total count ─────────────>
App ── subcmd 0x21..0x26 ────────> 请求分类数据
手表 ── 多包分包（total_pack/cur_pack，每包 ≤120B，累加和）──>
App ── SUBCMD_SPTDAT_WATCH_ACK ──> 逐包确认
手表 ── next ... 直到 xxx send successfully
```

### 4.4 通知 / 天气 / 表盘 / 音乐【证】

- iOS：ANCS（`ble_ancs_app_init`、`[ANCSapp] Notification Attribute`）
- Android：`bt_notify` SPP + XML 解析
- 天气：`0x21` 带 `lati`/`lng` 字符串
- 表盘：`cmdID 0x06` 的 `WatchPanelIndex is %d`
- 音乐删除：`0x27`（UCS2 路径 → unlink）
- 找设备：`0x0C FIND_ME`

---

## 5. 复刻建议

如果要写自己的 App / 固件协议栈，最小可用子集：

1. BLE 连 `0x18A0`，订阅 `0x2AA0` notify，往 `0x2AA1` 写；
2. 实现帧编解码：`0xA0` 头 + 6 字节分包头 + subcmd + payload + 累加和；
3. 先发握手 → cmdID `0x01` 绑定 → 登录；
4. `subcmd 0x01` 对时、`0x04` 用户信息，即可让手表正常显示时间；
5. 需要同步数据时走 cmdID `0x03` + `0x20..0x26` + ACK；
6. 大文件（表盘/音乐/FOTA）切 SPP 或 WiFi，别走 GATT。

**注意**：`0x2AA2` 特征、部分 subcmd 语义、payload 内部字段布局仍【未】确定；
真正要 100% 兼容原厂 App，还需要一次**实机 HCI 抓包**（原厂工程模式有 `HCI LOG 开关`），
把上面推断的字段逐个对实。本固件目前无需依赖原厂 App，因此这些空白不阻塞自研路线。

---

## 6. 证据与方法

| 产物 | 内容 |
|---|---|
| `docs/逆向_MMIBT字符串.txt` | `0x23F300~0x240200` 协议区 103 条日志字符串（带 VA） |
| `docs/逆向_BT命令跳转表.txt` | 5 张 TBB/TBH 表的完整命令字→目标地址→日志关联 |
| `tools/bt_jumptable.py` | 跳转表解析器（可复用） |
| `docs/逆向_AT命令全表.md` | 71 个 AT 命令，含 `AT+EBTAT` / `AT+BTAPP` 等蓝牙调试口 |

关键地址速查：

```
0x080AC434  band_sender             内部消息封装 + 发送
0x080AC4C4  _mmi_bt_recv_cb         接收主入口（同步头/校验/重组/分发）
0x080AC744  主 cmdID CMP 链          1..7, 0xDD, 0xEE
0x080AC8B2  默认分支                 构造 7 字节 ACK
0x080ACE16  主 subcmd TBH(49)        0x01..0x31
0x080ADEB4  数据同步 TBB(7)          0x20..0x26
0x080AE02C  数据回传 TBH(6)          0x21..0x26
0x080AE26E  FOTA TBB(5)             0x01..0x05
0x080AEFF0  连接事件 TBH(4)          0x02..0x05
0x08249340  GATT 属性表              0x18A0 / 0x2AA0 / 0x2AA1 / 0x2AA2
```

反汇编底稿：`_re/disasm.txt`（`arm-none-eabi-objdump -D -b binary -m arm -M force-thumb
--adjust-vma=0x08000000`）。
