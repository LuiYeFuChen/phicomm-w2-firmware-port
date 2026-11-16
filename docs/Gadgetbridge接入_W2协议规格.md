# Gadgetbridge 接入 · W2 BLE 协议规格（字节级）

> 撰写：工程师寇豆码，2026-11-09。
> 依据：`docs/官方App通讯协议逆向.md`（架构师）、`docs/官方App逆向_斐讯运动.md`（App 侧）、
> 本轮 firmware 反汇编复核（`_dumps/flash_4m.bin`，地址 = 文件偏移 + 0x08000000）。
> 标记：**【证】**=反汇编/实读硬证据；**【推】**=由上下文推断；**【未】**=待真机验证。
> 配套参考实现：`tools/w2_ble_proto.py`（纯标准库，`python tools/w2_ble_proto.py --selftest`）。

---

## 0. 分层模型（三层，逐层封装）

| 层 | 内容 | 承载 | 置信度 |
|---|---|---|---|
| L1 信封 | `F0 F0 F0 F1` + len(u32 BE) + ASCII 文本 + `0x00` | GATT 0x2AA1 写入 / 0x2AA0 notify | 【证】App libCommand.so 0x1170 反汇编 |
| L2 业务帧 | `0xA0` 头 + 6 字节分包头 + subcmd + payload + 累加和 | 嵌在 L1 文本之后（见 §0.1 候选） | 【证】固件 `_mmi_bt_recv_cb` 0x080AC4C4 |
| L3 载荷表 | 512 字节/条目的多条目表（op@+5、len@+0x408、count@+0x40c） | L2 payload 内部 | 【证】固件 bind/subcmd 分发 0x080ADA04 / 0x080ACD60 |

### 0.1 ⚠ 关键候选：L2 如何装进 L1（两个候选，真机二分）
【未】目前不能确定 0xA0 二进制帧与 ASCII 信封的**精确衔接方式**，两种候选：

- **候选 A（文本路由 + 二进制裸附）**：信封文本段 = `"<命令字> <数字参数>"`（如 `SYNC 1234 28800000`），
  固件 dt 层（bt_notify/dogp，`[BTnotify]cmd header %x %x %x %x %x %x %x %x` @0x08287600）解析文本后，
  把**同一 L1 载荷里、文本段之后的原始二进制**交给 `_mmi_bt_recv_cb`（buf=0xA0 帧）。
  依据：信封 len 字段允许任意二进制尾随（len = strlen+1，但分配 = len+9，说明实现预期"文本+额外字节"）；
  固件侧 recv_cb 的 buf 是 0xA0 二进制帧、且先做 `strcmp(receiver, "band_receiver")` 说明 dt 层按路由名分发。
- **候选 B（纯文本命令）**：0xA0 帧不经过 L1；L1 只承载文本命令（对时/握手等），
  0xA0 帧直接写在 0x2AA1（无 F0F0F0F1 头），由 dt 层按 `buf[0]&0xF0==0xA0` 直接识别。

**真机二分法**（Gadgetbridge 侧抓到 notify 后 30 秒内）：
1. 手表主动发出的对时/握手应答，若开头 `F0 F0 F0 F1` → L1 用于设备→手机方向；
2. 向 0x2AA1 分别写"候选 A 封装"和"候选 B 裸帧"的握手包，各等 1s：
   谁收到 `band_shaker` 应答，谁就是对的（写错的候选设备会静默丢弃）。

---

## 1. 传输层

| 项 | 值 | 证据 |
|---|---|---|
| Service | `0x18A0`（`000018A0-0000-1000-8000-00805F9B34FB`） | GATT 表 0x08249378 【证】 |
| Write | `0x2AA1`，handle `0x0025`，WRITE | 0x08249350 【证】 |
| Read/Notify | `0x2AA0`，handle `0x0022`，READ+NOTIFY（需写 CCCD） | 架构师文档 §1.1 【证】 |
| `0x2AA2` | 【未】疑为大数据通道；App 侧完全不使用 | 0x08249360 【证存在 / 未用途】 |
| 加密 | **无**（RC4 是空实现；仅累加和校验） | libCommand.so 【证】 |

Gadgetbridge 实现要点：连上后先写 CCCD 订阅 0x2AA0 notify，再向 0x2AA1 写包；
设备可能先发固定哑包 `ios indication`（14 字节裸文本，0x0824880f【证】），**必须忽略**。

---

## 2. L1 信封（App ↔ 手机侧）

```
偏移  长度  内容
0     4     F0 F0 F0 F1           固定魔数【证】
4     4     len，u32 大端          = strlen(文本) + 1（含结尾 NUL）【证】
8     n     文本（ASCII）          "<命令字> <参数>…"【证】
8+n   1     0x00                  结尾 NUL（已计入 len）【证】
```
总长 = len + 8 = strlen + 9。

命令字集合【证】：`DATA` `SYNC` `REQV` `VERN` `ACKY` `ACKN` `EXCD` `MAPX` `MAPD` `CAPC` `MREE`
（另有固件内部路由串 `ANDROID` `IOS` `NOTIFY`；SPP 握手串 `MTKSPPForMMI`）。

解析端（App）只认前 4 字节 + 头内 u32 长度（`getCmdTypeFromJni`/`getDataLenthFromJni`，
旧"atoi(buf+5)"结论已作废）【证】。

---

## 3. L2 业务帧（0xA0）

`_mmi_bt_recv_cb` @0x080AC4C4 逐行还原（本轮复核，全部【证】）：

```
[0]     0xA0 | ver(低4位)      (buf[0] & 0xF0) != 0xA0 → "Sync header error!" 丢弃
[1]     cur_pack               当前包序号（首包=1）
[2]     total_pack             总包数；==1 走单包路径，>1 走重组
[3..4]  total_len              整条消息总长，u16 **大端**
[5]     body_len               = 帧长 - 7；校验字节位置 chk_pos = buf[5] + 6
[6]     subcmd                 子命令；多包时所有包必须相同（"Not Same subcmd..."）
[7]     cur_payload_len        本包 payload 字节数（多包拼接用）
[8..]   payload
[last]  checksum              = Σ(buf[0..len-2]) & 0xFF，与 buf[chk_pos] 比较
```

硬约束【证】：
- 单帧接收长度 **≤ 120**（`cmp r7,#120` → 超长丢弃）；
- 校验和：累加**初值 0**、覆盖 `buf[0]` 到 `buf[len-2]`（含头，逐字节 u8 回绕、无取反）；
  期望值读自 `buf[buf[5]+6]`——正常数据帧即最后一字节，因此 **buf[5] 必须 = 帧长-7**；
- 多包重组：subcmd(buf[6]) 必须一致；后续包 payload 从 buf[8] 起、长度 buf[7]；
  累计包数到达 total_pack 后整包交给 cmdID 分发。

### 3.0 ⚠ 多包是常态而非例外【证 + 自测实证】

L3 载荷表最小 **0x40D = 1037 字节**，而单帧上限 120 字节 →
**五条关键报文全部必须多包**（total_pack ≈ 10，每包 payload ≤ 111）。
参考实现 `tools/w2_ble_proto.py` 的自测实测：1037 字节表切成 10 包
（前 9 包各 111 字节、末包 38 字节）。

由此**消解 §4 的锚点歧义**：多包路径从 `buf[8]` 起拼接 payload
（0x080AC648 `memcpy(dst, buf+8, buf[7])`），装配缓冲的 byte 0
= 首包 buf[8] → **载荷表在帧内锚点 = buf[8]**；单帧路径的 buf[6]
只对"表能装进一帧"的消息有意义（本协议五条关键报文都不属于此类）。

### 3.1 ACK 帧（设备默认响应，0x080AC8B2 逐字节【证】）

```
A0 01 01 00 FE 01 A1
 │  │  │  │  │  │  └ checksum = Σ A0+01+01+00+FE+01 = 0x1A1 & 0xFF = 0xA1
 │  │  │  │  │  └ buf[5] = 0x01（注意：不是 len-7，ACK 不遵守数据帧的 chk_pos 规则）
 │  │  │  └┴─ buf[3..4] = 0x00FE（254）
 │  └──┴─ cur=1, total=1
 └ 0xA0
```
固定 7 字节，校验覆盖 buf[0..5]。Gadgetbridge 收包要容忍这个"不合法 data 帧"形态。

---

## 4. 载荷表（L3，本轮新挖出的、对行为最关键的布局）【证】

cmdID 0x01（绑定/登录/解绑，0x080ADA04）与 cmdID 0x02（通用 subcmd，0x080ACD60）
**共用同一张多条目表**布局（反汇编直读）：

| 表内偏移 | 含义 | 证据 |
|---|---|---|
| `+0 .. +0x1FF` | 条目 0 数据（512 字节） | 步进 `r5 + i*512`（`lsl #9`） |
| `+5` | **操作码 / subcmd**（u8） | `ldrb r3,[entry+5]` |
| `+7 ..` | 条目数据（文本或二进制，按 op 解释） | uid 解析从 `+7` 起逐字符减 '0' |
| `+0x200*i ..` | 条目 i 数据（同上） | 同上 |
| `+0x408 + 2*i` | 条目 i 的数据长度，**u16 小端**（`ldrh`） | `ldrh r1,[r5+i*2+0x408]` |
| `+0x40C` | **条目总数**（u8） | `ldrb r3,[+0x40c]`；分发循环用它比较 |

即单条消息：`payload[5]=op`，`payload[7..7+len)=数据`，`payload[0x408..0x409]=len(u16 LE)`，
`payload[0x40C]=1`。【证】

> ✅ 锚点已定（见 §3.0）：载荷表最小 1037 字节 > 单帧上限 120 → 五条关键报文
> 全部走多包路径，表在帧内锚点 = **buf[8]**（0x080AC648 拷贝起点）。
> 单帧路径（0x080AC60A 从 buf+6 拷）只在"表能装进一帧"时才有意义，本协议不涉及。
> 参考实现已按此实现并通过自测（10 包/报文，逐帧校验 + 重组 + 表解析往返）。

---

## 5. 五条关键报文（字节级）

### 5.1 通用骨架（所有五条报文共用）

```
L1: F0F0F0F1 | len(u32BE) | "<命令字> <参数文本>" | 00
L2: A0 | cur=01 | total=01 | total_len(u16BE) | body_len=(帧长-7) | subcmd | pkt_len | payload… | chksum
L3 payload 表: …见 §4，单条目：op@+5, data@+7, len(u16LE)@+0x408, count=1@+0x40C
```
`total_len` 的精确语义【未】：本实现取**拼装后 payload 总长**（=1037，u16 BE）
（`build_frames(total_len_mode="payload")`；备选 `"frame"` 取首帧帧长，真机被拒时切换）。

**绑定报文首帧实测（参考实现 --demo 输出，10 包之一）【自测】**：
```
A0 01 0A 04 0D 71 01 6F | 00 00 00 00 00 01 00 31 30 30 38 36 00 ... 9D
│  │  │  └─┴─ 040D=1037  │  │  │  │  │  │  └ "10086"
│  │  │  total_len(BE)   │  │  │  └ 0x408..? 不，此为表内偏移 7 的数据
│  │  └ total_pack=10    │  │  └ pkt_len=0x6F=111
│  └ cur=1               │  └ 表内偏移 5 = op=0x01(绑定)
│                        └ 帧[5]=0x71=113=帧长-7（校验位）
A0                      checksum=0x9D
```
（packet 尾部还有 len 表 0x408..0x409=05 00（u16 LE）与 count 0x40C=01，
见末包 `... 05 00 00 00 01 1A`。）

### 5.2 握手

- **触发**：收到文本 `band_shaker`（固件 0x080AC524 `strcmp(buf,"band_shaker")`，等值即进握手分支【证】）。
  > 注意：架构师文档写 App 发的是 `BAND_SHAKE_CMD`（日志串），但**参与比较的字面量**是
  > `"band_shaker"`（0x080ac7a0 字面量池【证】）。两者都保留：先发 `band_shaker`，
  > 无应答再试 `BAND_SHAKE_CMD`（真机二分）。
- **应答**：固件用格式串 `"%s %s 0 %d band_shaker"`（0x080ac7a8【证】）拼文本发送，
  `%s` = 接收/发送方路由名（`band_receiver` / `band_sender`），`%d` = 长度【推】。
- Gadgetbridge 侧最简做法：连上后直接发文本 `band_shaker`（L1 封装），等 notify 里的
  `band_shaker` 回显即握手完成。

### 5.3 绑定 / 登录 / 解绑（cmdID 0x01）【证】

L2 帧 `subcmd` 字段 = **0x01**（cmdID，走 0x080ADA04）。
payload 表单条目：

| 位置 | 值 | 说明 |
|---|---|---|
| `payload[5]` | `0x01`=绑定 / `0x02`=登录 / `0x03`=解绑 | 三态由同一 handler 分发【证】 |
| `payload[7..]` | **十进制 ASCII 字符串**的 user id（如 `"10086"`） | 逐字符 `-0x30` 累乘 10【证】 |
| `payload[0x408..0x409]` | user id 字符串长度，u16 **小端** | `ldrh`【证】 |
| `payload[0x40C]` | `0x01` | 条目数【证】 |

约束【证/推】：uid 长度阈值 **17**（架构师日志证据【推】）；解绑分支另有 `len ≤ 0x2A`
的显式检查（0x080ADC68 `cmp r1,#0x2a`【证】）。
响应：设备走 band_shaker 文本 + 后续 NVDM 落盘，具体应答字节【未】——按 §3.1 ACK 兜底。

### 5.4 对时（cmdID 0x02，subcmd 0x01）【证 + 未】

L2 帧：`subcmd` 字段 = **0x02**（通用分发），payload 表条目 `payload[5]` = **0x01**。
数据：**6 字节**时间，字段序【未】。两个候选（都写进参考实现，运行时可选）：

- **候选 A（推荐）**：`utc_sec u32 小端` + `tz_offset_min i16 小端`
  （依据：App 侧 UTC 秒 = ms/1000；固件 `Time received : 0x%02x` 逐字节打印 6 次；
  小端是 ARM 端直接 `ldr/ldrh` 的自然序【推】）。
- **候选 B**：`utc_sec u32 大端` + `tz_offset_min i16 大端`（依据：App 打包工具类多字节一律 BE【证】）。

**真机判别**：两候选各发一次，看表盘时间是否跳到当前 UTC；
也可由设备侧日志/回读（`get rtc time fail` 是否出现）判定。

### 5.5 用户信息（cmdID 0x02，subcmd 0x04）【证（App 侧）】

L2 帧：`subcmd` = 0x02；payload 表条目 `payload[5]` = **0x04**；数据 **10 字节，全部大端**：

| 偏移 | 类型 | 字段 |
|---|---|---|
| 0..1 | u16 BE | 体重 kg |
| 2..3 | u16 BE | 身高 cm【推】 |
| 4..7 | u32 BE | 生日 YYYYMMDD |
| 8 | u8 | 性别（0 时设备按 1 处理） |
| 9 | u8 | 保留 0 |

【证】来自 App 打包函数；固件 handler `0x080ACF40`（TBH 第 4 项）未逐字节复核【未】。

### 5.6 其它命令速查（cmdID 分发，0x080AC744 cmp 链【证】）

| cmdID | 处理函数 | 语义 |
|---|---|---|
| 0x01 | 0x080ADA04 | 绑定/解绑/登录（§5.3） |
| 0x02 | 0x080ACD60 | 通用 subcmd（49 项，TBH@0x080ACE16；本轮解析全表见附录 A） |
| 0x03 | 0x080ADE64 | 数据同步（subcmd 0x20..0x26） |
| 0x04 | 0x080AE22C | FOTA |
| 0x05 | 0x080AE3F0 | EPO/GNSS 星历 |
| 0x06 | 0x080AE670 | 表盘/闹钟/充电记录 |
| 0x07 | 0x080AED0C | GATT↔SPP 切换 |
| 0xDD | 0x080AEE34 | echo / 连接类型 |
| 0xEE | 0x080ADE64 | 数据同步兼容入口 |

---

## 6. 真机验证清单（逐项打勾）

| # | 项 | 方法 | 结果 |
|---|---|---|---|
| 1 | L1↔L2 衔接（§0.1 候选 A/B） | 写 0x2AA1，看 band_shaker 应答 | ☐ |
| 2 | 握手字面量 `band_shaker` vs `BAND_SHAKE_CMD` | 各发一次 | ☐ |
| 3 | ~~载荷表锚点~~（已定 buf[8]，§3.0） | 由多包必然性推出；实测绑定是否成功即验证 | ☐ |
| 4 | 对时字段序（§5.4 候选 A/B） | 表盘时间是否跳到 UTC | ☐ |
| 5 | user id 类型：十进制 ASCII vs 二进制 | 同上，绑定成功与否 | ☐ |
| 6 | ACK 帧方向与必要性 | 数据同步时是否每包都需 ACK | ☐ |
| 7 | 0x2AA2 特征用途 | 枚举 handle 表观察 | ☐ |

---

## 附录 A：subcmd TBH 全表（0x080ACE16，本轮解析【证】）

索引 = subcmd - 1，范围 0..48（subcmd 0x01..0x31）：

```
01→080CAE3E(文本数字解析)  02→080ACE7A  03→080ACF14  04→080ACF40(用户信息)
05→080ACF56  06→080ACFCA  07→080ACFF8  08→default  09→080AD04E  0A→080AD07A
0B/0C→default  0D→080AD096  0E/0F→default  10→080AD0CE(切高速)  11→080AD0E2
12..20→default  21→080AD11A(天气)  22→080AD148(WiFi下载)  23→080AD1A4
24→080AD216  25→080AD25E  26→080AD2AA  27→080AD2D8(删音乐)  28→080AD454
29→080AD8C4(删计划)  2A→080AD38E  2B..30→default  31→080AD8F6(SPP切换)
32→080AD966
default → 0x080AD9D8
```

## 附录 B：证据索引（本轮新增复核）

| 地址 | 内容 |
|---|---|
| 0x080AC4C4 | `_mmi_bt_recv_cb`：帧解析/校验/重组（§3 全部结论） |
| 0x080AC5C8 | 校验和累加循环（Σ buf[0..len-2]） |
| 0x080AC524 | `strcmp(buf,"band_shaker")` 握手判定；字面量池 0x080AC7A0 |
| 0x080AC7A8 | 握手应答格式串 `%s %s 0 %d band_shaker` |
| 0x080AC744 | cmdID cmp 链（1..7,0xDD,0xEE） |
| 0x080AC8B2 | ACK 帧构造（§3.1 七字节逐字节） |
| 0x080ACE16 | 通用 subcmd TBH（49 项，附录 A） |
| 0x080ADA04 | 绑定/登录/解绑（payload 表 + uid 十进制解析） |
| 0x080ADC68 | 解绑长度上限 0x2A 检查 |
| 0x080ACD60 | 通用 subcmd 分发（表结构：op@+5/len@0x408/count@0x40C） |
| 0x08249350/60/78 | GATT 属性表（0x2AA1/0x2AA2/0x18A0） |
| 0x0823F5CD/5C1/6B2 | `band_receiver` / `band_sender` / `band_shaker` 字符串 |
