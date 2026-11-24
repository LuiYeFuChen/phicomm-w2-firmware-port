# Gadgetbridge 接入 · W2 BLE 协议规格（字节级）

> 撰写：工程师寇豆码，2026-11-09。
> 依据：`docs/官方App通讯协议逆向.md`（架构师）、`docs/官方App逆向_斐讯运动.md`（App 侧）、
> 本轮 firmware 反汇编复核（`_dumps/flash_4m.bin`，地址 = 文件偏移 + 0x08000000）。
> 标记：**【证】**=反汇编/实读硬证据；**【推】**=由上下文推断；**【未】**=待真机验证。
> 配套参考实现：`tools/w2_ble_proto.py`（纯标准库，`python tools/w2_ble_proto.py --selftest`）。

---

## ⚠ 0.-1 结论作废声明（2026-11-25，真机抓包定案）

用 Android btsnoop 抓到官方 App 的完整会话后，**本文件以下旧结论作废**，实现请看
`docs/Gadgetbridge接入_实现方案.md` 与 `tools/w2_client.py`（51 项逐字节比对全部 PASS）。

| 旧结论（作废） | 真机事实（采信） | 证据 |
|---|---|---|
| 回包走 **notify**，连接后要先写 CCCD 订阅 0x2AA0 | **回包走 READ 轮询**。`write_gatt_char(0x2AA1, pkt, response=True)` 之后紧跟 `read_gatt_char(0x2AA0)` 取回包。官方 App **全程不写 CCCD** | `capture_writes.json` 24 条写入 + `capture_reads.json` 22 条 READ_RSP；无任何 CCCD 写入 |
| 需要先发 `band_shaker` 做握手才能进业务层 | **不需要**。会话开头是 `SYNC REQV` → `VERN 3`，然后 `SYNC <ts> <tz> <ver> ANDROID` → `ACKY 3`，之后直接进 `EXCD` 业务帧 | W0/W1 抓包 |
| 业务帧文本头是 `EXCD band_sender band_receiver 0 <len> ` | 实际是 **6 个字段**：`EXCD band_sender band_receiver 0 0 <len> `（多一个 `0`）；`<len>` = 后续帧的字节数 | W2 `"EXCD band_sender band_receiver 0 0 51 "` |
| 帧长字段 `data[5] = 帧长 - 6` | **`data[5] = 帧长 - 7`**（帧长 = `data[5] + 7`） | W2: 51B 帧，`data[5]=0x2C=44` |
| 设备响应也是裸 0xA0 帧 | 响应是**双层**：信封文本 `"EXCD <n>"`，`extra` 里先放 `"band_sender band_receiver 0 <len> "`，再放帧 | R03 `EXCD 41` + `band_sender band_receiver 0 10 ` + 10B 帧 |
| 一条响应 = 一个信封 | 长响应会被拆成**多个信封首尾拼在同一个 read 结果里**（R16/R18：2 个信封 + 100B 帧） | `assemble_frame()` 实测通过 |
| `DATA`/`SYNC` 是 5 字符命令字 | 命令标签是 **`EXCD`**（4 字符 + 1 分隔符），由固件 `0x0814852C` 注册；`SYNC` 只用于版本/对时两条纯文本命令 | 固件 §7.12 + W0/W1 |
| "ios indication" 需要回应 | 纯运输层回执，**忽略**。而且因为不订阅 notify，Gadgetbridge 根本收不到它 | 抓包中无业务价值 |

> 仍未变的部分：GATT 布局（0x18A0 / 0x2AA0 / 0x2AA1）、`F0F0F0F1` 信封、`LEN = strlen(text)+1 ≤ 60`、
> `payload[LEN-1]` 必须为 `0x00`、累加和 `Σ[0..n-2] & 0xFF = frame[n-1]`、`_mmi_bt_recv_cb` 的四道闸门。

---

## 0. 分层模型（三层，逐层封装）

| 层 | 内容 | 承载 | 置信度 |
|---|---|---|---|
| L1 信封 | `F0 F0 F0 F1` + len(u32 BE) + ASCII 文本 + `0x00` | GATT 0x2AA1 写入 / 0x2AA0 **READ 轮询**取回 | 【证】真机抓包（见 §0.-1） |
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

> **✅ 2026-11-10 已定案（见 §7）**：候选 A 方向正确，但**缺了一层**。
> 真实链路是 `F0F0F0F1`（L1）→ `<sender> <receiver> 0 <len> `（L1.5，`_mmi_bt_recv_cb`）→ `0xA0` 帧（L2）。
> 候选 B（裸帧直写）**被证伪**：L1 扫描找不到魔数就整体丢弃（0x081497E2）。
> 单包 L1 负载硬上限 **60 字节**（0x08149838），所以 120B 的帧必须靠 `DATA<n>` 分片重组。

---

## 1. 传输层

| 项 | 值 | 证据 |
|---|---|---|
| Service | `0x18A0`（`000018A0-0000-1000-8000-00805F9B34FB`） | GATT 表 0x08249378 【证】 |
| Write | `0x2AA1`，handle `0x0025`，WRITE | 0x08249350 【证】 |
| Read | `0x2AA0`，handle `0x0022`，READ（**实测不用写 CCCD，靠 READ 轮询取回包**） | 抓包 `capture_reads.json` 【证】 |
| `0x2AA2` | **dummy disconnect** 通道（业务无关，写它不会触发协议） | 0x080B9708 分支 / 0x08248926 【证·§7.6】 |
| 加密 | **无**（RC4 是空实现；仅累加和校验） | libCommand.so 【证】 |

Gadgetbridge 实现要点（**已按抓包更正**）：**不写 CCCD**，向 0x2AA1 写一条、立刻 READ 0x2AA0 取回包；
设备会在**每次成功写入后**发固定哑包 `ios indication`（14 字节裸文本，0x0824880F【证】），
**必须忽略**（它是运输层固定回执，与内容无关，不需要回复）——完整论证见 §7.3。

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

命令字集合【证】：`DATA` `SYNC` `ACKY` `ACKN` `VERN`（固件表 0x08287B78，实为 5 项，见 §7.4.1）
（另有固件内部路由串 `band_sender` `band_receiver` `band_shaker`；SPP 握手串 `MTKSPPForMMI`）。

> **⚠ 校正（§7.4.1 定案）**：`REQV`/`EXCD`/`MAPX`/`MAPD`/`CAPC`/`MREE` 都**不是 L1 命令字**。
> `REQV` 是 `SYNC` 的参数（`cmd_buf_plain` == `REQV` 才是版本请求，0x0814971A）；
> `EXCD`/`MAPX` 等属 SPP/`bt_notify` 另一条通道，DOGP 链路上不会出现。
> 且命令字是**从负载第 0 字节开始匹配的 5 字节**，`band_…` 这种 5 字符前缀会被判为 0xFF（未命中）。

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
| 1 | L1↔L2 衔接（§0.1 候选 A/B） | 写 0x2AA1，看 band_shaker 应答 | ✗ 6 种组合全灭（§7.5 定位到 0x081497E2 / 0x08149838 / 0x080AC51E）；已改写为 §7.7 五步 |
| 2 | 握手字面量 `band_shaker` vs `BAND_SHAKE_CMD` | 各发一次 | ✔ 反汇编定案：线上只用小写 `band_shaker`（0x0823F6B2），`BAND_SHAKE_CMD` 仅为日志串（0x0823F67F） |
| 3 | ~~载荷表锚点~~（已定 buf[8]，§3.0） | 由多包必然性推出；实测绑定是否成功即验证 | ☐ |
| 4 | 对时字段序（§5.4 候选 A/B） | 表盘时间是否跳到 UTC | ☐ |
| 5 | user id 类型：十进制 ASCII vs 二进制 | 同上，绑定成功与否 | ☐ |
| 6 | ACK 帧方向与必要性 | 数据同步时是否每包都需 ACK | ☐ |
| 7 | 0x2AA2 特征用途 | 枚举 handle 表观察 | ✔ 反汇编定案：dummy disconnect 通道（0x080B9708，日志 0x08248926），业务无关 |
| 8 | 是否每次写都回 `ios indication` | 向 0x2AA1 写 1 字节 `0x00` | ☐ §7.3 判别法 |
| 9 | L1 `LEN` 上限 60 是否硬限 | 发 LEN=61 的合法信封 | ☐ 预期被 0x08149838 拒 |

---

## 7. 真机验证结果与衔接规则（2026-11-10 实测 + 反汇编对齐）

> 本章回答三个真机卡点问题。**核心结论：0xA0 帧不是"直接写 0x2AA1"就能进固件的，
> 它必须先过 L1 信封（`F0F0F0F1`，且 `<60` 字节），再过一道 L2 文本路由头
> （`… band_receiver 0 <len> `），最后才被 `_mmi_bt_recv_cb` 按"首字节 0xA0 + 累加和"收下。
> 上一轮 6 种组合全部缺第二道，所以零响应。**

### 7.1 真机事实（采信实测，作为本章基线）

| # | 输入 | 设备反应 | 判定 |
|---|---|---|---|
| 1 | 写 `F0F0F0F1 00 00 00 0C "band_shaker\0"`（20B）→ 0x2AA1 | notify `ios indication`（14B 裸文本，无信封） | 信封层接受，业务层未命中 |
| 2 | 其它合法信封文本 | 同样只得 `ios indication` | 同上 |
| 3 | 不合法格式 | 静默 | 信封层丢弃 |
| 4 | 连接后不写 | 设备不发任何数据 | 设备不主动推 |
| 5 | 裸 0xA0 帧 / 信封`DATA`+帧 / 信封`band_receiver`+帧 / `band_sender band_receiver 0`+帧，× 0x2AA1 与 0x2AA2 | **零响应** | 全部死在 §7.4 的三道闸门 |

`ios indication` 的语义见 §7.3 —— 它是**运输层固定回执**，不是应答，也不是"切换 indication 模式"的指令。

---

### 7.2 层次修正：不是 3 层，是 4 层（本次挖出的第 2.5 层）

上一版 §0 的三层模型漏掉了 `bt_notify`（MTK 通用通知框架）这一层，把它和 DOGP 混为一谈。

| 层 | 模块 / 符号 | 地址证据 | 职责 |
|---|---|---|---|
| L0 | `ble_dogp_adp_*`（BLE DOGP 适配） | 代码 0x080B9644 / 0x080BA254；字符串 0x08248681~0x08248E96 | GATT 特性读写、MTU/CCCD、连接间隔、"ios indication" |
| **L1** | `bt_notify`（`bt_notify_parse_header` / `bt_notify_parse_cmd` / `bt_notify_parse_data_header`） | 0x08149774 / 0x08149608 / 0x08147F70；符号名来自日志串 0x08286ABB / 0x08287C60 / 0x08287A68 | `F0F0F0F1` 信封扫描、长度解码、**5 字符命令字路由**、多包重组 |
| **L1.5** | `mmi_bt` 文本路由头 | `_mmi_bt_recv_cb` 0x080AC4C4；`"%s %s 0 %d "` 0x0823F5B5 | `<sender> <receiver> 0 <len> ` + 负载，按 receiver 名分发 |
| L2 | 0xA0 业务帧 | 0x080AC58C `and #0xF0 / cmp #0xA0` | 分包/累加和/cmdID/subcmd |
| L3 | payload 表 | 0x080ADA04 / 0x080ACD60 | 见 §4 |

**衔接关系一句话**：`F0F0F0F1` 只属于 L1；`band_sender/band_receiver` 只属于 L1.5；`0xA0` 只属于 L2。三者**必须同时出现**，缺一层就在该层被静默丢弃，且**不产生任何错误回包**（这就是真机"零响应"的原因）。

---

### 7.3 Q1 ｜ `ios indication` 到底是什么【证】

**字符串**：`0x0824880F`（14 字节，无 NUL 之外的修饰）。
整片扫描只有两处**常量池引用**（都是 `ldr r1,[pc,#…]`）：

| 常量池地址 | 使用它的指令 | 所在函数 |
|---|---|---|
| `0x080B93B4` | `0x080B9356 ldr r1,[pc,#92]` | `ble_dogp_adp_evt_handler` 分支（0x080B9188 起的函数体内） |
| `0x080B96F8` | `0x080B969E ldr r1,[pc,#88]` | 写特性数据到达处理（0x080B9644 起的函数体内） |

**唯一构造/发送点：`0x080BA254(conn_handle, text)`**（栈上组包，逐字节可复原）：

```
0x080BA25C  memset(sp+8, 0, 32)            ; 32 字节发送记录
0x080BA266  [sp+8]  = 0x11 (u16)           ; 载荷长度 = 17
0x080BA268  [sp+10] = 0x1B (u8)            ; 类型/opcode
0x080BA26C  [sp+11] = 0x22 (u8)
0x080BA27C  [sp+12] = 0x00 (u8)
0x080BA272..280  memcpy(sp+13, text, 14)   ; "ios indication"
0x080BA29E  bl 0x081522A8                  ; 运输层发送
```

**发送原语链**【证】：`0x081522A8(conn, pkt)` → `pkt[0..1]`=u16 载荷长、`pkt[2]`=类型（0x1B）→ `0x0815C700(conn, type, len)` 分配 → `0x0815988C` 拷贝 `pkt+2` 起 len 字节 → `0x0815C770` 提交。
附带证据：`0x081522D8 cmp r3,#27`（即 0x1B）时把日志串置空 —— opcode 0x1B 是**免日志的特殊类型**。

**线上字节（19 字节，实测 14 字节可见载荷与代码一致）：**

```
11 00  1B  22 00  "ios indication"
└─┬─┘  └┬┘ └──┬──┘
 u16=17  op   +3 字节头
```

**触发条件**【证】：

- `0x080B96A0`：**每一次成功收下的写特性数据之后**，无条件执行（先 `0x080B9698 bl 0x080B9BC0` 投递事件，再发）。
  唯一的门槛在 `0x080B965C~0x080B967A`：若 `len > 0x800 - ctx[0x810]`（接收缓冲只剩这么点）则打 `write buffer is full` 并截断，但**照发**。
- `0x080B9358`：另一条分支，条件 `ctx[0x810] != 0`（缓冲里还有残留字节）。

**结论（回答"是回执还是模式切换指令"）**：

1. 它是**运输层（L0）的固定回执/保活**，**与收到的内容无关**——不发也是硬编码常量，不是解析结果。【证】
2. 它**不是**"要求主机切换到 indication 模式"的协商指令：没有对应的解析分支、没有状态机、返回值只用来打日志
   （`0x080B96A6` 起："ble_dogp_adp_write_data fail/success" 0x082489E9 / 0x08248A22）。
3. **主机侧处理方式：忽略**。不需要回任何东西；也不必为它切 indication。收到它只能证明"写入已被 L0 收下"。

> 【未】"不合法格式静默"与"每次写都发"表面冲突。两种可能：
> (a) 静默的观测发生在 0x2AA2（dummy disconnect 特性，走 0x080B9708 另一条分支）；
> (b) 观测窗口没覆盖到。
> **判别法**：向 **0x2AA1** 写 1 字节 `0x00`（绝对不是合法信封），看是否仍收到 `ios indication`。
> 收到 → (b)，该回执与内容无关；收不到 → 回执挂在 L1 解析成功之后（则 §7.3 结论 1 需要下调为"解析成功后的回执"）。

---

### 7.4 Q2 ｜ buf 的确切构成与二进制帧被丢弃的指令地址【证】

#### 7.4.1 第一道：L1 信封（`bt_notify`）

**发送侧模板**（设备→手机，`0x0814872A`~`0x08148794` 逐字节可复原）：

```
0x0814872A..38  [sp+28..31] = F0 F0 F0 F1
0x08148744..4C  [sp+32..34] = 00 00 00
0x08148750      [sp+35]     = LEN = strlen(text)+1        ; 4 字节大端，故 LEN 上限 255
0x0814870C      cmp r8,#0x3C   → LEN > 60 直接返回 1（放弃）
0x08148770      memcpy(ctx+0x478, sp+28, 8)               ; 8 字节信封头
0x08148780      memcpy(ctx+0x480, text, LEN)              ; 文本 + NUL
0x0814878A..94  memcpy(ctx+0x478+9+strlen, extra, extra_len)   ; ★ 文本 NUL 之后的二进制附加段
0x08148738      cmp (LEN + extra_len), #0x400 → >1024 放弃
```

**关键点**：`LEN` 只计"文本 + NUL"，**二进制附加段挂在 NUL 之后、不计入 LEN**。这正是上一版 §2 里"分配 = len+9"的来源。

**接收侧扫描**（`bt_notify_parse_header`，0x08149774）：

| 地址 | 行为 |
|---|---|
| 0x081497A2 | `if (ctx[0x434] <= 14) return` —— 总收包 < 15 字节直接不看 |
| 0x081497B4~D6 | 在整块接收缓冲（ctx+0x34，长度 ctx[0x434]）里**逐字节滑动**找 `F0 F0 F0 F1` |
| **0x081497E2** | **找不到 → `0x081481A4(conn, len-3)` 丢弃全部**，并打 `invalid cmd header %x×8`（0x082875ED） |
| 0x08149834 | `if (ctx[0x438] > 60)` → 打 `error,cmd len too long!`（0x08287591）+ 丢 8 字节 → **这就是任何 >60 字节信封必然被拒的地址** |
| 0x0814985E~70 | 取 `F0F0F0F1` 之后 4 字节按**大端 u32** 存进 ctx[0x438] |
| 0x08149878 | `0x081481A4(conn, i)` —— 只丢掉魔数之前的垃圾，魔数保留在 buf[0] |
| 0x0814989C | `if (ctx[0x438]+7 < ctx[0x434]) → bt_notify_parse_cmd`（够一包才解析） |

**`bt_notify_parse_cmd`（0x08149608）**：

| 地址 | 行为 |
|---|---|
| 0x08149644 | `memcpy(ctx+0x43C, ctx+0x3C, ctx[0x438])` —— 负载 = 信封头后第 8 字节起，长度 = LEN |
| 0x08149652 | `if (ctx[1] != 0)` → 走文本缓冲分支 `0x08148028`；否则走命令字分支 |
| 0x0814968E | `bt_notify_parse_data_header(conn, payload, len, &type)` → 0x08147F70 |

**命令字表（0x08287B78，5 项 × 8 字节 = `{char* name; u8 type}`）**【证】：

| i | 字面量 | 地址 | type |
|---|---|---|---|
| 0 | `DATA` | 0x082696ED | 0x00 |
| 1 | `SYNC` | 0x08287A07 | 0x01 |
| 2 | `ACKY` | 0x082872AA | 0x02 |
| 3 | `ACKN` | 0x082872AF | 0x03 |
| 4 | `VERN` | 0x08286F87 | 0x04 |

- 默认 type = `0xFF`（0x08147F8C `strb r3,[r6]`），查不到就 0xFF。
- **`REQV` 不在表里**：它是 `SYNC` 的**参数**。`0x0814971A ldr r0,=0x08287552("REQV")` + `0x0814971E bl strcmp(r4=ctx+0x441)` —— 即 `cmd_buf_plain`（= 负载 + 5）等于 `REQV` 时才是版本请求。**上一版 §2 把 `REQV` 列为命令字是错的，此处更正。**
- `0x08147FD8 ldrb r3,[r4, len-1]` → **负载最后一个字节必须是 `0x00`**（NUL 计入 LEN）。

**`DATA` 的真实语义 = 分片重组计数器**（0x08149518）：

```
0x0814952C  atoi(ctx+0x441)         ; 文本 "DATA" 之后的十进制数
0x0814954E  ctx[0x28] = 该数值        ; 期望总字节数
0x08149554  ctx[0x2C] = 0            ; 已收字节数
0x0814955A  0x08148370(conn, ctx[0x438]+8)   ; 把本包负载拼进组装缓冲
0x08149562  if (ctx[0x2C] < ctx[0x28]) → state=2（等下一包，不报错）
0x08149570  else → state=3, 0x08149480 排空, 再进 bt_notify_parse_header
```

即：**`DATA<十进制总长>`，靠后续包累加到总长才算一帧完整**。单包发不完就永远停在 state=2。

#### 7.4.2 第二道：L1.5 文本路由头（`_mmi_bt_recv_cb`）

**注册点**：`0x080AF3A6 ldr r3,[pc,#52] → 0x080AF3DC` 里存的是 `0x080AC4C5`（Thumb 位），
`0x080AF3AC str.w r3,[r4,#0x108]` 写进通道上下文的回调槽；随后 `0x080AF3B8 b.w 0x081484DC(0, "band_sender", X)` 完成注册。
（这也是全固件**唯一**一处引用 `_mmi_bt_recv_cb` 地址的地方。）

**原型**：`_mmi_bt_recv_cb(const char* receiver_id, const char* data, uint16_t data_len)`
—— 日志 `[MMI_BT]_mmi_bt_recv_cb receiver_id:%s / data_len:%u / data: %s`（0x0823F632 / 0x0823F65A / 0x0823F611）。

**三道闸门（二进制帧就是死在这里，逐条给地址）**：

| # | 地址 | 指令 | 条件 | 不满足时 |
|---|---|---|---|---|
| G1 | **0x080AC51A** | `mov r0,r5` + `0x080AC526 bl strcmp` | `strcmp(receiver_id, "band_receiver") == 0`（字面量 0x0823F5CD） | `0x080AC51E bne.w 0x080AC924` → **静默 return** |
| G2 | **0x080AC57C** | `cmp r7,#0x78 ; bhi.w 0x080AC924` | `data_len <= 120` | 静默 return |
| G3 | **0x080AC58C** | `ldrb r3,[r5,#0]` / `and r3,#0xF0` / `0x080AC592 cmp r3,#0xA0` / `0x080AC594 bne.w 0x080AC912` | `(data[0] & 0xF0) == 0xA0` | 0x080AC912 打 `Sync header error!`（0x0823F787 @0x080AC944）后 return |
| G4 | **0x080AC5C0~D8** | `Σ data[0..len-2] (u8) != data[len-1]` | 累加和 = 末字节 | `0x080AC8FA` 打 `Check sum error sumCheck: %x, CHK: %x`（0x0823F75F @0x080AC940） |

**通过后**（0x080AC5DC 起）：

```
0x080AC598  sl = data[5] + 6                    ; 帧总长 = data[5]+6
0x080AC5DE  全局头[+0] = data[1]                ; 当前包序号
0x080AC5E2  全局头[+2] = data[2]                ; 总包数
0x080AC5F0  全局头[+4] = (data[3]<<8) | data[4] ; 总数据长（大端 u16）
0x080AC5EC  r8 = data[7]                        ; 本包 payload 长
0x080AC5FA  r1 = data[6]                        ; subcmd
0x080AC5F2  if (data[2] == 1) 单包: memset(头+6,0) ; memcpy(头+10, data+6, len-7) ; 头[6] = len-7
0x080AC61C  else 多包: if (头[0x0A] != data[6]) 打
                     "Same sub_cmd curPack %u"(0x0823F6DD@0x080AC7C0) /
                     "Not Same subcmd in mutiple package."(0x0823F6F5@0x080AC7C4)
```

> 注意 `data[5]+6` 与 §3 写的"帧长-7"差 1：`data[5]` 存的是 **帧长-6**（含 `data[0..5]` 六字节头），
> 与 `0x080AC5C0 ldrb r2,[r5,sl]`（校验字节位置 = data[data[5]+6]）自洽。§3 的公式请按此更正。

**握手的线上字节（本次完全解出）**【证】：

```
0x080AC52C  cbnz r0 → 若 strcmp(data, "band_shaker") == 0（"band_shaker" @0x0823F6B2，池 0x080AC7A0）
0x080AC52E  打 "[MMI_BT]_mmi_bt_recv_cb BAND_SHAKE_CMD"（0x0823F67F）  ← 只是日志，不是线上命令
0x080AC54A  strlen("band_sender") = 11
0x080AC55A  sprintf(buf, "%s %s 0 %d band_shaker", "band_sender", "band_receiver", 11)
            （格式串 0x0823F6A7；两个实参 0x0823F5C1 / 0x0823F5CD）
0x080AC56C  0x08148954(chnl, buf, strlen(buf), 1)   → 走 L1 信封发出
0x080AC574  *(u8*)(0x1039BFAC + 281) = 1            ; 握手完成标志
```

于是实际 notify 字节 = `F0 F0 F0 F1 00 00 00 2B` + `"band_sender band_receiver 0 11 band_shaker\0"`（共 8+43=51 字节）。
**这就是"握手成功的判定包"** —— 上一轮没抓到它，说明 G1 之前就已经被丢了。

#### 7.4.3 合起来：一条完整上行报文的字节布局【推】

```
┌──────────── L1 信封（bt_notify，LEN ≤ 60）────────────┐
F0 F0 F0 F1 | 00 00 00 LEN | "DATA <n>" + "\0" | <附加段：n 字节纯文本>
                              └ LEN = strlen("DATA <n>")+1，不含附加段
```

即上行应为：`DATA <n>\0` + `<附加段>`，且 **receiver_id 必须能解析出 `band_receiver`**。
`<n>` = 附加段的**总字节数**（分片累加，见 §7.9.3）；第 5 字节必须是分隔符（空格），见 §7.9.4。
【未】`band_receiver` 这个 token 究竟在附加段里（作为 L2 帧前的 ASCII 前缀），
还是由 L1 组装完成时按注册名补齐 —— 见 §7.9.6 末尾的两个变体判别。

#### 7.4.4 ★ 决定性证据：回调触发点的三个实参【证】

把 `[ctx+0x108]` 这个回调槽的**读取点**找出来，衔接规则就闭合了（team-lead 提示 0x080AF3DC 结构后定位）：

```
0x080AF1A6  ldr r3,[pc,#36] @ 0x080AF1CC   → 0x1039BFAC     ; ctx 全局基址
0x080AF1A8  ldrh.w r2,[r6,#0x82E]                            ; arg2 = data_len (u16)
0x080AF1AC  ldr.w r3,[r3,#0x108]                             ; r3 = _mmi_bt_recv_cb
0x080AF1B0  add.w r0, r6, #24   (0x18)                       ; arg0 = ctx+0x18  → receiver_id 字符串
0x080AF1B4  add.w r1, r6, #44   (0x2C)                       ; arg1 = ctx+0x2C  → data（负载）
0x080AF1B8  blx r3                                           ; _mmi_bt_recv_cb(arg0, arg1, arg2)
```

**结论 A**：`_mmi_bt_recv_cb` 的 `receiver_id` 是 **ctx+0x18 处的一块 ASCII 缓冲**（其后 0x2C-0x18=20 字节，
足够放 `band_receiver\0`），`data` 是 **ctx+0x2C**，长度取 **ctx+0x82E 的 u16**。
即：**运输层已经先把文本头拆好、把 receiver 名写进 ctx+0x18，才调业务层**——
所以业务层里看不到任何 `sscanf`/`strtok`，G1 只是一次 `strcmp`。

**结论 B（设备→手机的规范帧）**：`0x080AC434(ptr, len)` 是通用发送器，逐字节可复原：

```
0x080AC43C  memset(sp+0x44, 0, 250) ; memset(sp+0x10, 0, 50)
0x080AC45A  sprintf(sp+0x10, "%s %s 0 %d ", "band_sender", "band_receiver", len)   ; 格式串 0x0823F5B5
0x080AC46C  memcpy(sp+0x44,      sp+0x10, strlen)          ; 头
0x080AC472  memcpy(sp+0x44+hdr,  ptr,     len)             ; 负载
0x080AC486  0x08148954(chnl, sp+0x44, hdr+len, 1)          ; 套 L1 信封发出
```

所以设备发出的每一帧都是：

```
F0 F0 F0 F1 | 00 00 00 LEN | "<from> <to> 0 <datalen> " + <payload> | 00
LEN = strlen("<from> <to> 0 <datalen> ") + datalen + 1
```

握手包代入：`"band_sender band_receiver 0 11 "`（31）+ `"band_shaker"`（11）= 42，+1 = **0x2B** ——
与 §7.4.2 独立算出的 51 字节总长完全吻合，**双向互证成立**。

**结论 C（把 A、B 拼起来 → 上行必须镜像下行）**：
手机要发的就是**同一套字节**，只是 `<from>` 换成手机侧标识：

```
F0 F0 F0 F1 | 00 00 00 LEN | "<X> band_receiver 0 11 band_shaker" | 00
```

- 第 2 个字段必须是 `band_receiver` → 过 G1（arg0 = 该字段）；
- 负载（`ctx+0x2C` 起）= `band_shaker` → 命中 0x080AC52C 的握手分支；
- 取 `<X> = band_sender`（11 字符）时，LEN = 0x2B，**与设备自己发出的帧逐字节相同** ——
  也就是说：**把刚收到的 51 字节原样写回 0x2AA1，就是最正确的握手包**。

> 反过来说，上一轮那句 `F0F0F0F1 00 00 00 0C "band_shaker\0"` 的第一个字段就是 `band_shaker`，
> `ctx+0x18` 里会是 `"band_shaker"` ≠ `"band_receiver"` → 在 **G1（0x080AC51E）** 就被静默 return 了。
> 这是"写什么都能收到 `ios indication` 但永远没有业务应答"的完整解释。

【未】L1 还有一条 `ctx[1] != 0` 的旁路（0x08149652 → 0x08148028），走它时**不查 5 字符命令字表**，
而是拿整段文本去跟 `ctx+0x880` 起的**10 槽 × 32 字节注册名表**做 `strcmp`（0x0814805C~0x0814807E，
槽结构：`+0x00` 名 A、`+0x05` 名 B、`+0x1C` 有效标志）。DOGP 通道注册了 `band_sender`/`band_receiver`
（0x080AF3A8~0x080AF3B8 → `0x081484DC(0, "band_sender", 0x080AEFC9)`），所以正常应走这条旁路。
**它与 `DATA<n>` 主路径哪个生效，决定了 §7.4.3 的 `DATA` 前缀是否必需** —— §7.7 第 1/2 步就是为了区分这两者。

---

### 7.5 上一轮 6 种组合为什么全灭（逐条定位）

| 组合 | 死在哪 |
|---|---|
| 裸 0xA0 帧直写 | L1 扫描 0x081497B4 找不到 `F0F0F0F1` → 0x081497E2 **整体丢弃** |
| 信封 `DATA` + 帧（无十进制总长） | 0x0814952C `atoi` 得 0 → ctx[0x28]=0，或 LEN 与 `+7` 比较不过 → 0x0814989C 不解析 |
| 信封 `band_receiver` + 帧 | `band_receiver` 前 5 字符 `band_` 不在命令字表 0x08287B78 → type=0xFF → 0x08148C62 走空分支，不投递给 L1.5 |
| `band_sender band_receiver 0` + 帧（无信封） | 同第 1 行，L1 就丢了 |
| 10 包 × 120B | 即使放进信封，**单包 L1 负载 > 60 就被 0x08149838 拒**（`cmd len too long!`） |
| 全写 0x2AA2 | 0x2AA2 是 **dummy disconnect** 特性（`dummy disconnect handle=0x%04x` 0x08248926），走 0x080B9708 分支，与业务无关 |

---

### 7.6 Q3 ｜ 前置条件清单

| 候选 | 判定 | 证据 |
|---|---|---|
| 先写 CCCD 订阅 0x2AA0 | **不需要**（作废）—— 回包走 READ 轮询，官方 App 全程不写 CCCD | 抓包 `capture_writes.json` 无 CCCD 写入 |
| 先发大写 `BAND_SHAKE_CMD` 文本 | **否** —— 它只是日志串（0x0823F67F），线上握手用的是小写 `band_shaker` 作为**数据段** | 0x080AC52E / 0x0823F6B2 |
| 必须 write-without-response | **否** —— 0x081485A0 分派只看 `[ctx+36] & 2`，不看 write 类型 | 0x081485AE `lsls r3,r0,#30` |
| 0x2AA2 需特殊头 | **否（且 0x2AA2 用不上）** —— 是 dummy disconnect 通道 | 0x080B9708 / 0x08248926 |
| 首次写触发连接上报 | **是（自动）** —— 第一次写时按 `[0x00][6B BD_ADDR][handle u16]` 组 8 字节记录回调给应用层，并清 first-write 标志 | 0x080B930A~0x080B934A、0x082488A9 `write characteristic: connect and first write` |
| **LEN ≤ 60**（新发现） | **是** | 0x0814870C / 0x08149834 |
| **数据段首字节 0xA0 且末字节 = 累加和**（新发现） | **是** | 0x080AC594 / 0x080AC5D6 |

---

### 7.7 下一轮真机二分（5 步，每条带判定）

按顺序做，**任一步判定失败就停在该步**，不要跳。

| # | 动作 | 判定（通过 / 失败） |
|---|---|---|
| **0** | **先抓一份完整 notify**：连上后随便写 1 字节，把 `ios indication` 之后**所有** 60s 内 notify 全 hex dump（上一轮可能只记了第一条） | 若其实早就收到过 `F0 F0 F0 F1 … band_shaker` → 握手本来就通了，直接跳到第 5 步 |
| **1** | **回环测试（最省事、信息量最大）**：把设备自己发的那 51 字节原样写回 0x2AA1：`F0 F0 F0 F1 00 00 00 2B "band_sender band_receiver 0 11 band_shaker\0"` | 通过：收到同样的 51 字节（可能再来一条）→ **G1 已过，L1.5 全通**，可直发第 5 步；失败：静默 → 说明 L1 走的是 `DATA<n>` 主路径而非注册名旁路，转第 2 步 |
| 2 | 发 `F0F0F0F1` + `00 00 00 08` + `"DATA 43\0"` + `"band_sender band_receiver 0 11 band_shaker\0"`（59B，见 §7.9.6） | 通过：收到 `band_shaker` 应答 → 数据段布局 = `DATA <n>` + 附加段；失败：静默 → 去掉附加段首字段重试 |
| 3 | 发两段式：文本 = `DATA<23>` + NUL，附加段 = `band_receiver 0 0 `（共 23B 计入总长） | 通过：收 `band_shaker` 应答 → 确认"文本"NUL 后跟 ASCII 路由头；失败：换 `band_shaker` 作路由头重试 |
| 4 | 在 3 通过的基础上，附加段改为 `band_receiver 0 11 band_shaker`（无 0xA0） | 通过：收 `band_shaker` 应答 → 说明 **握手走 ASCII 数据段、与 0xA0 无关**，可先完成握手再发帧 |
| 5 | 握手成功后发一条完整 0xA0 帧：附加段 = `band_receiver 0 <n> ` + 帧（帧首 0xA0，末字节改对累加和，总 LEN ≤ 60、数据段 ≤ 120） | 通过：收到 §3.1 的 7 字节 ACK 帧 `A0 01 01 00 FE 01 A1` → 全链路打通；失败：按 §7.8 三条假设分别试 |

---

### 7.8 若第 5 步仍失败：三条最可能假设 + 判别法

| 假设 | 内容 | 判别法 |
|---|---|---|
| H1 | 0xA0 帧必须**单包首字节起算**、`data[3..4]` 大端总长必须等于实际 payload 和，且 `data[5] = 帧长-6`；上一轮可能用了"帧长-7" | 用 `A0 01 01 00 0A 04 <subcmd> <len> …Σ` 这种手工最短帧（单包、total=1、payload 4B）试，看是否回 `Sync header error!` 以外的反应（该日志可经 USB CDC/syslog 抓到） |
| H2 | L1.5 的 `data` 指针实际指向**整段附加段**（含 `band_receiver` 前缀），而不是跳过前缀后的帧 | 把附加段写成 `band_receiver 0 <n> ` + 帧 与直接写帧 各发一次，看哪次能过 G3（G3 只在 `data[0]&0xF0==0xA0` 时放行，若前缀未被跳过则必失败） |
| H3 | `DATA<n>` 里的 n 是**含 ASCII 路由头的总字节数**而非仅 L2 帧长 | 把 n 分别按"仅帧长"、"路由头+帧长"两种填法各发一次；只有一种能过 `ctx[0x2C] >= ctx[0x28]` 进入 state=3 |

**通用取证手段**（不依赖猜测）：设备 syslog 里这几条串是**唯一**能区分上述假设的：
`Sync header error!`（G3 失败）、`Check sum error sumCheck: %x, CHK: %x`（G4 失败）、
`error,cmd len too long!%d,=%d`（L1 超长）、`invalid cmd header %x …×8`（L1 没找到魔数）、
`Not Same subcmd in mutiple package.`（多包 subcmd 不一致）。
抓到哪条，就直接定位到 §7.4 的哪一道闸门。

---

### 7.9 ★ 三个字段语义钉死（2026-11-10 第二轮，逐指令）【证】

第二轮真机结果：step1 只得 `ios indication`，**step2/3/4 连回执都没有**。据此重新逐指令核对组包/收包两侧，
结论是**上一轮对 `DATA<n>` 的理解全错**，三处修正如下。

#### 7.9.1 `LEN` 到底等于什么 → **`strlen(text)+1`，且高 3 字节硬编码为 0**【证】

组包侧 `0x08148704 bl strlen` → `r0`；`0x08148708 add.w r8,r0,#1`；`0x08148750 strb.w r8,[sp,#35]`。
头 8 字节里 `sp+28..31 = F0 F0 F0 F1`、`sp+32..34 = 00 00 00`（0x0814872A~4C）、`sp+35 = LEN`。

→ **`LEN = strlen(text) + 1`（含结尾 NUL），只有最低字节被写，所以 `LEN ≤ 255`；另 `0x0814870C cmp r8,#0x3C` 硬限 60。**
→ **附加段（NUL 之后的二进制）不计入 `LEN`。** `0x08148738 cmp (LEN+extra),#0x400` 才是总长上限 1024。

组包侧附加段落点：`0x0814878A add.w r0,r3,#9`（r3=strlen）+ `add r0,r6`（r6=ctx+0x478）
→ dst = `ctx+0x478+9+strlen` = **紧跟文本 NUL 之后**，`0x08148794 memcpy(dst, extra, extra_len)`。
**组包侧不会在附加段之后再补 NUL。**

#### 7.9.2 附加段之后要不要补 NUL → **不补也会被丢，但补 NUL 更安全；关键是 LEN 不能延伸到附加段**【证】

收包侧 `bt_notify_parse_cmd`：
`0x0814963A ldr.w r2,[ctx+0x438]`（=LEN）；`0x08149644 memcpy(ctx+0x43C, ctx+0x3C, LEN)`。
`ctx+0x34` 是接收缓冲基址，`+0x3C` = 基址+8 = 负载起点 → **只拷 LEN 字节，附加段完全没进解析缓冲**。
随后命令字匹配 `0x08147FD8 ldrb.w r3,[r4, r9]`（`r9 = LEN-1`）要求 **`payload[LEN-1] == 0x00`**。

→ 因为 `LEN = strlen(text)+1` 天然把 NUL 算在最后，这条检查**自动满足**；
→ **一旦把附加段算进 LEN（上一轮 step3/step4 就是这么写的），末字节变成 `' '` / `'r'` → `0x08147FDC cbnz` 命中 → `0x08147FF0` 打日志后 `return 0` → 在 `0x08149662 cbz r0` 落到命令字路径再失败 → 静默丢弃。**
→ 附加段**不是靠 LEN 保护的**，它由 `0x0814989C`（`LEN+7 < recv_buf_len`）放行，然后交给 `0x08148370` 消费。
**实践结论：`LEN` 只写 `strlen("DATA <n>")+1`，附加段紧跟在 NUL 后面、不计入 LEN。**

#### 7.9.3 `DATA<n>` 的 `<n>` 是什么 → **附加段要收的总字节数**【证】

`0x0814952C bl 0x817F9D6`（atoi）入参 = `ctx+0x441` = **负载 + 5**。
`0x0814954E str.w r8,[ctx+0x28]` = n（期望值）；`0x08149554 str r6,[ctx+0x2C]` = 0（已收）。
`0x0814955A ldr r1,[ctx+0x438]; adds r1,#8` → `0x0814955A bl 0x8148370(conn, LEN+8)`。

`0x08148370` 里（**这是 `n` 语义的铁证**）：
```
0x08148384  r7 = ctx[0x28]        ; 期望 n
0x08148386  r8 = ctx[0x2C]        ; 已收
0x0814838A  fp = ctx[0x434]       ; 本次收包总长
0x081483B4  rsb fp, r5, fp        ; fp = 收包总长 - (LEN+8)  = ★附加段长度
0x081483C4  r7 = ctx+0x34         ; 接收缓冲基址
0x081483D0  r7 += r5              ; ★src = 接收缓冲 + LEN + 8  = 附加段起点
0x081483E0  strb r1,[r2,r3]       ; 把附加段逐字节 strcat 进组装缓冲（0x081483D6 bl strlen 取尾部）
0x08148432  0x081481A4(conn, fp+r5)   ; 消费 附加段+头
0x0814843E  ctx[0x2C] += fp       ; 累加已收
```
→ **`<n>` = 附加段（NUL 之后那段）要收的总字节数**，每包累加 `ctx[0x2C]`，`ctx[0x2C] == ctx[0x28]` 才进 state=3。
→ 分片时**每一包都以 `DATA <累计总数>` 开头**，n 保持不变，附加段各自续写（strcat 语义，所以附加段必须是**纯文本**，内部不能有 0x00）。
→ 组装方式是 `strlen` + 逐字节追加，**说明附加段按 C 字符串处理**。

#### 7.9.4 ★ 修正：`DATA<n>` 中间**必须有分隔字节**，且只能是 `DATA `（带空格）【证】

`0x08147F84 strb r5,[r1,#4]` —— `r5 = 0`。**命令字匹配前强制把 `payload[4]` 写成 `0x00`。**
命令字表 4 个字符（`DATA`/`SYNC`/`ACKY`/`ACKN`/`VERN`），`cmd_buf_plain = payload+5`。

→ 负载布局必须是 **`<4 字符命令字><1 字节分隔符><参数…>`**，分隔符被覆写成 NUL 后丢弃。
→ 所以 `"DATA23"` 的参数是 **`"3"` → atoi=3**（错的！）；必须写 **`"DATA 23"`**（空格分隔）→ 参数 `"23"` → atoi=23。
→ 同理版本请求是 **`"SYNC REQV"`**，不是 `"SYNCREQV"`。

#### 7.9.5 `ios indication` 为什么 step1 有、step2/3/4 没有【证 + 推】

`0x080B9644`（`ble_dogp_adp` 写数据入口）三条门槛，任一不满足就**不**发：
```
0x080B9650  cmp r0,#0        ; conn handle 非 0
0x080B9656  ldrh r3,[r5,#4]  ; 已存连接句柄
0x080B965A  cmp r3,r0 / bne 0x80b96cc   ; 不等 → 打 "conn id error" 直接 return，不发
```
而**能不能进到 0x080B9644，取决于分派器 `0x081485A0` 的状态字节**：
```
0x081485AA  bl 0x8148568        ; r0 = state
0x081485AE  lsls r3,r0,#30      ; N = bit1
0x081485B0  bpl 0x81485DA       ; bit1==0 → 另一条路
0x081485C2  bl 0x80B9644        ; bit1==1 → DOGP 写路径（会发 ios indication）
0x081485DA  cmp r0,#1 / bne 0x8148690   ; state!=1 → 直接丢
```
→ **step1 走了 DOGP 路径；step2/3/4 没走**，最可能是**首次写之后状态字节翻成 1**，后续写走 `0x081485DE` 那条（门槛在 `0x081485E8`/`0x081485F6`，全部静默丢）。
→ **判别法**：同一连接内把 step1 那个包**连发 3 次**。若只有第 1 次回 `ios indication` → 确认"首写特例/状态翻转"；若 3 次都回 → 是包内容问题。

#### 7.9.6 一包可直接发送的 hex（握手 band_shaker，59 字节）【推·但每个字段都有地址依据】

```
F0 F0 F0 F1 00 00 00 08                      ; LEN=8 → "DATA 43\0"
44 41 54 41 20 34 33 00                      ; "DATA 43" + NUL，第 5 字节是空格分隔符
62 61 6E 64 5F 73 65 6E 64 65 72 20          ; "band_sender "
62 61 6E 64 5F 72 65 63 65 69 76 65 72 20    ; "band_receiver "
30 20 31 31 20                               ; "0 11 "
62 61 6E 64 5F 73 68 61 6B 65 72 00          ; "band_shaker" + NUL
```
- `LEN = 8 = strlen("DATA 43")+1`（§7.9.1）
- 附加段 = 43 字节 = 42 字符 + NUL → `<n> = 43`（§7.9.3）
- 附加段内容模仿设备自己的发送格式 `"%s %s 0 %d " + payload`（§7.4.4 结论 B），`band_shaker` 命中 `0x080AC52C`
- 总长 8+8+43 = **59 字节**，远低于 60/1024/120 三道上限

等价的 Python（可直接贴进 bleak 脚本）：

```python
extra = b"band_sender band_receiver 0 11 band_shaker\x00"
text  = b"DATA " + str(len(extra)).encode() + b"\x00"
pkt   = b"\xF0\xF0\xF0\xF1" + bytes([0, 0, 0, len(text)]) + text + extra
assert len(pkt) == 59
```

若这一包**仍**只回 `ios indication`，下一步把 `DATA ` 换成 `SYNC `（type=1，`0x08148C50` 只对 SYNC 有专门分支），
并把附加段改成 `band_receiver 0 11 band_shaker`（去掉首字段）——二者合起来覆盖"路由头在附加段"这条分支。

> 【未】附加段到底要不要带 `<from> <to> 0 <len> ` 这层路由头，仍是本章唯一没能从代码直接证实的环节
> （`0x08148370` 只证明了附加段被 strcat 进组装缓冲，没证明组装完成后是否再切分）。
> 判别法即上表两个变体：先带完整头，再只带 `band_receiver …`，哪个能过 G1 就是哪个。

---

### 7.10 ★★ 切分器找到了：`ctx+0x18` / `ctx+0x2C` / `ctx+0x82E` 的写入者【证】

§7.9 末尾那个【未】在本轮被彻底解决。定位路径：用**特征常量 2094（0x82E）**做锚点反查，
全片只有一处**写入**：`0x08149B3E strh.w r4,[sl,#2094]`。它所在的函数就是切分器，
紧邻还有 6 处 `cmp r?, #32`（空格）—— 一个手写的四 token 扫描器。

#### 7.10.1 切分器：`0x081499C2 ~ 0x08149B5E`（函数体在 0x081493xx 起）

```
0x081499CE  memset(sl, 0, 0xB90)                 ; sl = mmi_bt ctx（0x080B6D08(conn) 的返回值）
0x081499D8  memset(r8,     0, 16)                ; token1 缓冲
0x081499E6  memset(sp+32,  0, 16)                ; token2 缓冲
0x081499DE  r7 = ctx[0x438]                      ; LEN
0x081499F0  r4 = ctx+0x43C                       ; 负载起点
0x081499F4  fp = 5                               ; ★ 从第 5 字节开始 = 跳过 4 字符命令字 + 1 分隔符
```

**四个 token 的扫描方式完全相同**（不是 `strtok`/`sscanf`，是手写循环）：
跳过前导空格 → 向后找 `0x20` → **就地 `strb 0` 把空格改成 NUL**（直接改负载缓冲）→ `strcpy`/`atoi`。

| token | 扫描 | 长度检查 | 去向 | 用途 |
|---|---|---|---|---|
| 1 | 0x081499F8~0x08149A30 | `0x08149A32 sub r3,fp,#4; cmp #0x10; bls` → 必须 ≤16 | `0x08149B14 strcpy(sl+**8**, r8)` | sender_id |
| 2 | 0x08149A4A~0x08149A68 | `0x08149A6C cmp fp,#0x10; bhi → 放弃` | `0x08149B1E strcpy(sl+**0x18**, sp+32)` | **receiver_id（G1 比的就是它）** |
| 3 | 0x08149A82~0x08149AA6 | — | `0x08149B28 sl[**0x28**] = atoi(...)` | 保留字段（固件自己的 TX 填 `0`） |
| 4 | 0x08149AAE~0x08149AD0 | **后面必须还有空格**（见下） | `0x08149B3E strh.w r4,[sl+**0x82E**]` | **data_len** |

**token4 之后必须有一个空格**：`0x08149AF2 cmp r2,r9` / `0x08149AF4 bcs 0x8149B0E`（失败）。
`r9 = LEN-1`，扫描若一直没遇到空格，`r2` 会走到 `LEN` → `r2 > r9` → 整包放弃（`r4=0, r7=-1`）。
→ **文本必须以 `空格 + NUL` 结尾**，不能是 `"…0 11" + NUL`。

#### 7.10.2 数据段搬运：`0x08148208(conn, LEN+8)`【证】

切分完之后，`0x08149B4E bl 0x8148208(conn, ctx[0x438]+8)` 把数据段搬进 `ctx+0x2C`：

```
0x0814821C  r0  = 0x080B6D08(conn)      ; mmi_bt ctx（= sl）
0x08148226  r4  = r0[0x82E]             ; data_len（token4）
0x0814822A  r9  = btnotify_ctx[0x30]    ; 已拷贝字节数
0x08148220  fp  = btnotify_ctx[0x434]   ; 本包总长
0x08148258  if (r4 == 0) 跳过
0x0814825A  if (r4 == r9) 跳过          ; 已收齐
0x0814825E  fp = fp - (LEN+8)           ; 本包可用字节
0x08148268  r4 = min(fp, r4 - r9)
0x08148278  dst = mmi_bt_ctx + r9 + **0x2C**
0x0814827E  src = btnotify_ctx + 0x34 + (LEN+8)   ; = 接收缓冲 + LEN + 8 = 负载 + LEN
0x08148280  memcpy(dst, src, r4)
0x0814829A  btnotify_ctx[0x30] += r4
0x0814828C  0x081481A4(conn, r4 + LEN+8)  ; 消费
```

**结论（这是全章的最后一环）**：
1. `arg0`（receiver_id）= 文本里的**第 2 个 token**，必须 `band_receiver`，≤16 字节；
2. `arg1`（data）= 数据段，**起点 = 负载 + LEN（即 NUL 之后紧跟的第一个字节）**，不经过任何分隔符；
3. `arg2`（data_len）= 文本里的**第 4 个 token**，十进制；
4. 累加器是 `btnotify_ctx[0x30]`，收满 `data_len` 才算完；**所以分片完全可行**，每片都重复同一段文本头、只换数据段。

#### 7.10.3 上行报文的最终定义【证】

```
F0 F0 F0 F1 | 00 00 00 LEN | "<cmd4> <A> <B> <0> <len> " 0x00 | <data：len 字节>
                               └ cmd4 = DATA (4 字符)
                                 A  = sender    （→ ctx+0x08）
                                 B  = receiver  （→ ctx+0x18，必须 = band_receiver）
                                 0  = 保留
                                 len= data 字节数（→ ctx+0x82E）
LEN = strlen("<cmd4> <A> <B> <0> <len> ") + 1      ; ≤60，且 payload[LEN-1] 必须是 0x00
<data> 紧接 NUL 之后，不计入 LEN
```

> `"DATA <n>"` 式的 L1 计数器（§7.9.3）与这里的 `len`（token4）是**两个独立字段**：
> 前者在 `btnotify_ctx[0x28]`（用于 `0x08148370` 那条旁路），后者在 `mmi_bt_ctx[0x82E]`（用于 `0x08148208`）。
> 切分器路径上**只需 token4**，L1 的 `<n>` 可以等于 0。
> 上一版把两者混为一谈，是 step3/step4 失败的第二个原因。

---

### 7.11 三条可直接发送的 hex（本轮交付）

> ⚠ **已被 §7.13 取代**：本节仍用 `DATA` 作命令字，实测只在 L1 通过、到不了业务层。
> §7.12 证明命令字必须是 **`EXCD`**。**请直接用 §7.13 的三条。** 保留本节仅为记录推导过程。

前提：三个字段都取自 §7.10，**文本 `A`/`B`/`0`/`len` 之间是单空格，`len` 之后必须再跟一个空格**，
数据段紧贴 NUL。全部 ≤ 60/1024/120 三道上限。

#### H1 · 最简握手（单包，56 字节）

```
F0 F0 F0 F1 00 00 00 25                      ; LEN=0x25=37 → "DATA band_sender band_receiver 0 11 " (36)+NUL
44 41 54 41 20                               ; "DATA "
62 61 6E 64 5F 73 65 6E 64 65 72 20          ; "band_sender "  → ctx+0x08
62 61 6E 64 5F 72 65 63 65 69 76 65 72 20    ; "band_receiver " → ctx+0x18 ★G1
30 20                                        ; "0 "
31 31 20                                     ; "11 " → ctx+0x82E = 11
00                                           ; NUL（LEN 的最后一字节，0x08147FD8 要的就是它）
62 61 6E 64 5F 73 68 61 6B 65 72             ; data 11B = "band_shaker"（紧跟 NUL）
```

一行版：
```
F0F0F0F100000025444154412062616E645F73656E6465722062616E645F72656365697665722030203131200062
616E645F7368616B6572
```

**期望结果**：notify 回 51 字节 `F0 F0 F0 F1 00 00 00 2B "band_sender band_receiver 0 11 band_shaker\0"`。

#### H2 · 分两包的同一握手（验重组，先发 50B 再发 51B）

```
H2-1（data 前 5 字节 "band_"）
F0F0F0F100000025444154412062616E645F73656E6465722062616E645F72656365697665722030203131200062
616E645F

H2-2（data 后 6 字节 "shaker"）
F0F0F0F100000025444154412062616E645F73656E6465722062616E645F72656365697665722030203131200073
68616B6572
```

#### H3 · 0xA0 帧（未知 cmdID=0xFF → 走 default 分支必回 ACK 帧）

data（11 字节）：`A0 01 01 00 05 05 FF 00 00 00 AB`
（`[0]=0xA0`、`[1]=当前包1`、`[2]=总包数1`、`[3..4]=总数据长 BE=5`、`[5]=帧长-6=5`、`[6]=cmdID=0xFF`、`[7..9]=payload`、`[10]=累加和 0xAB`）

```
F0 F0 F0 F1 00 00 00 25
44 41 54 41 20
62 61 6E 64 5F 73 65 6E 64 65 72 20
62 61 6E 64 5F 72 65 63 65 69 76 65 72 20
30 20
31 31 20
00
A0 01 01 00 05 05 FF 00 00 00 AB
```

一行版：
```
F0F0F0F100000025444154412062616E645F73656E6465722062616E645F726563656976657220302031312000A00101000505FF000000AB
```

#### 7.11.1 每条失败时 syslog / 回包会打哪条串（下一轮直接定位）

| 现象 | 对应串（地址） | 含义 |
|---|---|---|
| 无响应，且**连 `ios indication` 都没有** | — | 没进 `0x080B9644`（分派器状态 bit1=0，§7.9.5）→ 先按 §7.9.5 判别法连发 3 次 |
| 有 `ios indication`，无业务应答 | `receiver_id:%s`（0x0823F632） | 打印出来的若不是 `band_receiver` → token2 错位（多半是文本里少一个空格） |
| 同上 | `data_len:%u`（0x0823F65A） | 若 != 11 → token4 没被识别（`len` 后面漏了空格，命中 §7.10.1 的失败路径） |
| 同上 | `retval=0, cmd_type=-1`（0x082874DD） | 命令字没匹配（`DATA` 后第 5 字节不是分隔符） |
| 同上 | `false,header_buf[buf_len - 1]=%c`（0x08286B4D） | `payload[LEN-1] != 0x00` |
| 同上 | `error,cmd len too long!%d,=%d`（0x08287591） | LEN > 60 |
| 同上 | `invalid cmd header %x …×8`（0x082875ED） | 滑动扫描没找到 `F0F0F0F1` |
| 同上 | `Sync header error!`（0x0823F787） | G3：data[0] 高半字节 ≠ 0xA（H3 才有意义） |
| 同上 | `Check sum error sumCheck:%x, CHK:%x`（0x0823F75F） | G4：累加和不对 |
| **成功** | **`[MMI_BT]_mmi_bt_recv_cb  BAND_SHAKE_CMD`**（0x0823F67F） | ★ 握手命中的唯一标志 |

---

### 7.12 ★★★ 答案：命令字是 `EXCD`，不是 `DATA`（名字表已 dump 完毕）【证】

team-lead 的注册链追查方向完全正确，顺着 `0x081484BE` → `0x08148098` 把**实参**读出来就破案了。

#### 7.12.1 `ctx+0x18` 的写点（已定位，唯一一处）

```
0x081499B2  … 0x08149A68   手写扫描第 2 个 token（跳前导空格 → 找 0x20 → strb 0 就地把分隔符改 NUL）
0x08149A6C  cmp fp,#0x10 / bhi → 放弃     ; token 长度必须 ≤16
0x08149B1E  add r1,sp,#32 / add.w r0,sl,#24 / bl 0x81809F4(strcpy)
            → strcpy(mmi_bt_ctx + 0x18, token2)
```
- **从负载哪个位置取**：从**负载第 5 字节**开始（`0x081499F4 fp = 5`，即跳过 4 字符命令字 + 1 分隔符）；
- **取多长**：≤16 字节（含结尾）；
- **以什么分隔**：字节 `0x20`（空格），且**把该空格原地改成 `0x00`**；
- 全固件对 `0x1039BFAC+0x18` 的**写入只有这一处**（反查 2094 常量定位到同一函数）。

#### 7.12.2 名字表（team-lead 问的"表里还有谁"）

表基址 = `btnotify_ctx + 0x880`（`0x08148058 add.w r4,r7,#2176`），**10 槽 × 32 字节**，槽结构：

| 偏移 | 内容 |
|---|---|
| +0x00 | **nameA —— 4 字符命令标签**（因为 nameB 从 +0x05 开始，nameA 只能占 4 字符 + 1 分隔位） |
| +0x05 | nameB（sender 名） |
| +0x18 | 回调指针 |
| +0x1C | 有效标志 |

**注册函数 `0x08148098(chnl, nameA, nameB, cb, &idx)`**：
- 先拿 nameA 去比 `0x08287B78` 那 5 项表（DATA/SYNC/ACKY/ACKN/VERN），**命中就返回 252 拒绝**（`0x081480B0`）—— 这就是为什么"命令字"与"通道名"不能混用；
- 再扫 10 槽找空位，`strcpy(slot+0, nameA)`（`0x08148128`）、`strcpy(slot+5, nameB)`（`0x08148132`）、`slot[0x18]=cb`、`slot[0x1C]=1`。

**调用者只有两处，实参读出来是关键**：

| 调用点 | 路径 | nameA | nameB |
|---|---|---|---|
| **0x081484D2** | `0x081484DC` 且 chnl==0 → `0x081484BE` → 这里 | **`0x08286D3E` = `"EXCD"`**（字面量在 `0x0814852C`） | `"band_sender"`（0x0823F5C1） |
| 0x081484FC | `0x081484DC` 且 chnl!=0 | 调方传入 | `"NULL"` 兜底（0x08253EDB） |

**匹配逻辑 `0x08148028`（lookup）**：
```
0x08148038  strb r1(=0),[r6,#4]        ; ★ 把 payload[4] 强制写成 0 → 只比前 4 个字符
0x08148058  r4 = ctx+0x880             ; 10 槽
0x0814805C  ldrb r3,[r4,#28] / cbz     ; 无效槽跳过
0x08148060  strcmp(payload, r4)        ; ★ 与 slot+0 = nameA 比较
0x0814806A  strcpy(ctx+0x878, slot)    ; 记下命中的标签
0x08148074  return 1
```
命中 → `0x08149662` 判定成立 → `0x08149664` 打 **`[BTnotify]PARSE EXCD`**（0x082874C6）→ `0x08149678 bl 0x0814999C` **进入切分器**；
不命中（return 0）→ `0x0814967E` 掉回 5 命令字路径（DATA/SYNC/…），**那条路永远到不了 `_mmi_bt_recv_cb`**。

> **结论：上行文本必须以 `EXCD` 开头（4 字符 + 分隔符）。**
> 上一轮我们全部用的 `DATA` / `SYNC`，在 `0x08148028` 就 return 0，
> 于是走的是一条**不经过切分器**的死路 —— 这就是"有 `ios indication` 但永远没有业务应答"的最终解释。
> 同一地址的 `EXCD` 也是日志串 `PARSE EXCD` 的来源，**抓到这条日志就说明名字门已过**。

#### 7.12.3 最终格式（第三次也是最后一次修正）

```
F0 F0 F0 F1 | 00 00 00 LEN | "EXCD <A> <B> <0> <len> " 0x00 | <data：len 字节>
                              └ 4字符命令标签，必须 = EXCD（= 注册的 nameA）
                                A   = sender  （→ ctx+0x08）任意，≤15
                                B   = receiver（→ ctx+0x18）必须 = band_receiver，≤15
                                0   = 保留（→ ctx+0x28）
                                len = data 字节数（→ ctx+0x82E）
LEN = strlen(文本)+1 ≤60；payload[LEN-1] 必须 0x00；data 紧贴 NUL 之后，不计入 LEN
```

---

### 7.13 三条可发送 hex（`EXCD` 版）

#### H1 · 单包握手（56 字节）★先跑这条
```
F0 F0 F0 F1 00 00 00 25
45 58 43 44 20                              "EXCD "        ← 名字门（0x08148028）
62 61 6E 64 5F 73 65 6E 64 65 72 20         "band_sender " → ctx+0x08
62 61 6E 64 5F 72 65 63 65 69 76 65 72 20   "band_receiver " → ctx+0x18 ★G1
30 20                                       "0 "
31 31 20                                    "11 "          → ctx+0x82E = 11
00                                          NUL（LEN 末字节）
62 61 6E 64 5F 73 68 61 6B 65 72            data "band_shaker"
```
一行：
```
F0F0F0F100000025455843442062616E645F73656E6465722062616E645F72656365697665722030203131200062616E645F7368616B6572
```

#### H2 · 拆两包（验重组）
```
H2-1  (data="band_")
F0F0F0F100000025455843442062616E645F73656E6465722062616E645F72656365697665722030203131200062616E645F

H2-2  (data="shaker")
F0F0F0F100000025455843442062616E645F73656E6465722062616E645F7265636569766572203020313120007368616B6572
```

#### H3 · 0xA0 帧（cmdID=0xFF → default 分支回 ACK）
data = `A0 01 01 00 05 05 FF 00 00 00 AB`
```
F0 F0 F0 F1 00 00 00 25
45 58 43 44 20 62 61 6E 64 5F 73 65 6E 64 65 72 20
62 61 6E 64 5F 72 65 63 65 69 76 65 72 20 30 20 31 31 20 00
A0 01 01 00 05 05 FF 00 00 00 AB
```
一行：
```
F0F0F0F100000025455843442062616E645F73656E6465722062616E645F726563656976657220302031312000A00101000505FF000000AB
```

#### 7.13.1 判读顺序（按这个顺序看 syslog，一步定位）
| 顺序 | 串（地址） | 出现 = 已经过了 | 没出现 = 卡在 |
|---|---|---|---|
| 1 | `[BTnotify]PARSE EXCD`（0x082874C6） | **名字门**（`EXCD` 匹配成功，0x08148028 返回 1） | 命令字不是 `EXCD`，或 LEN/末字节 NUL 不对 |
| 2 | `[BTnotify]retval=%d, cmd_type=%d,cmd_buf_plain=%s`（0x082874DD） | 命令字表判定完成 | （与 1 互补，看 retval 是否 0、type 是否 -1） |
| 3 | `[MMI_BT]_mmi_bt_recv_cb  receiver_id:%s`（0x0823F632） | **切分器跑完、已进业务层** | token 切分失败（token2 超 16 字节 / token4 后无空格） |
| 4 | `[MMI_BT]_mmi_bt_recv_cb  data_len:%u`（0x0823F65A） | data_len 已取出 | 应等于 11 |
| 5 | `[MMI_BT]_mmi_bt_recv_cb  BAND_SHAKE_CMD`（0x0823F67F） | ★★ **握手成功** | 到了这步还没它就是 G2/G3/G4 |

---

### 7.14 二维码 / 配对态是否影响业务层（Q1~Q4 定案）【证】

> 结论先给：**不影响**。`qrcode_flag` 全片只有 3 处引用，且**没有一处**出现在
> `0x080B9xxx`(DOGP 适配) / `0x08147xxx`(bt_notify) / `0x080ACxxx`(mmi_bt) 这三个业务链函数区。
> 未绑定态与已绑定态下，主机要发的报文**完全相同**。

#### 7.14.1 Q1 · `QRCODE_TEXT` 的构成 —— **不带任何 token**【证】

文本生成器 = **`0x080CB47C`**（输出缓冲 r0，容量 100），由绑定页 `0x081405CE bl 0x80CB47C` 调用。

```
0x080CB4C2  nv_read(group="BT"(0x081F9BB0), key="ble_address"(0x0824E57F), buf=sp+0x28, size=20)
0x080CB4CE  if (ret != 0) goto 失败分支
成功分支 0x080CB4E0~0x080CB4EC  把 20 字节拷到 sp+0x3C
0x080CB4EE  sprintf(out, 100, "%s%s%s%s",
                    "PhicommW2-"(0x08251B9F),
                    <ble_address 20B>,
                    "-"(0x082AE71A),
                    <sp+0x50 的运行时信息串>)
失败分支 0x080CB508  sprintf(out, 100, "%s%s%s%s",
                    "PhicommW2-", "000000000000"(0x08251BAA), "-", <同上>)
           0x080CB51E  打 "**getPhiBLEAddress failed**, QRCODE_TEXT=%s"(0x08251BB7)
```

- 全程只有 **`%s` 拼接**：没有 hash / HMAC / 随机数 / 时间戳 / 递增计数；
- 唯一的外部输入是 **NVM 里的 `ble_address`**（设备自己的 BLE 地址），读失败时用 `"000000000000"` 兜底
   —— **兜底值可预测**，进一步说明这里没有认证语义；
- 前 4 个 `%s` 已完全确定，第 4 段（`sp+0x50`）由 `0x080CB4B2 sprintf(sp+0x50, 1024, "%s:%s:%s:%s:%s:%s\r\n%s\r\n%s\r\n", …)` 用 8 个 **RAM 指针（0x100AF2B9/2BE/2C1/2CC/2D0/2DB/295/298）** 拼出，是设备运行期信息（版本/型号一类）。【未】这 8 个 RAM 槽的具体内容（运行时才填，静态 dump 不到）。

**结论**：二维码内容 ≈ `PhicommW2-<BLE地址>-<设备信息串>`，**无 token**。
⇒ 协议侧没有扫码认证环节，**Gadgetbridge 方案不受影响**；扫码只是 App 用来获取 MAC 完成经典的"按地址连接+绑定"。

#### 7.14.2 Q2 · `qrcode_flag` 语义 —— **"二维码图已生成过"的 UI 缓存标志**【证】

RAM 影子字节 = **`0x103DB014`**（与 `0x103DB010`/`0x103DB011` 组成一个 flags 小结构）。

- **getter `0x080C59A0`**：`ldrb r0,[0x103DB014]; bx lr`（0x080C59A8 是字面量）
- **setter `0x080C59AC(v)`**：`if (RAM[0x103DB014] != v) { RAM[...] = v; log("qrcodeflag", v); }`（0x080C59B0~B8，日志键 0x0824F752）
- **NVM 持久化**：phi_nv 初始化里 `nv_read("qrcodeflag", &RAM[0x103DB014], &size)`，
  失败打 `phi_nv: init read QRCode Flag failed`（0x0824FB52，引用点 0x080C6440），
  成功打 `phi_nv: result = %d, qrcode_flag = %d, size = %d`（0x0824FAF9，引用点 0x080C6464）

**`0x103DB014` 全片 dword 引用只有 3 处**：getter(0x080C59A8)、setter(0x080C59CC)、phi_nv init(0x080C6438)。

**写入时机（唯一两处）**：
| 地址 | 值 | 场景 |
|---|---|---|
| **0x081405F6** `movs r0,#1; bl 0x80C59AC` | **1** | 绑定页 `generatorQRcode` 生成完二维码位图之后 |
| **0x080C6C50** `movs r0,#0; bl 0x80C59AC` | **0** | phi_nv 解绑流程（紧邻 `"phi_nv: Unbind device successfully, nv already clear."` 0x0824F7AB） |

**读取处（全部是 UI，共 7 处）**：`0x08132336`、`0x08132FE8`、`0x08133078`、`0x081333F2`（页面跳转，形如
`if (get_qrcodeflag()) { 0x0817741C(); 0x080D692C(); }`）、`0x081405B4`（绑定页：标志为 1 且
`QRcode/BindQRcode.bmp` 已存在则跳过重建，`0x080CB158` 是文件存在检查）、`0x08142BC0`、`0x08142C9E`。

**出厂值**：解绑会显式写 0，且初次失败走"读不到就保持 RAM 默认 0"，
所以**未绑定新机 `qrcode_flag = 0`**（第一次进绑定页生成二维码后被置 1）。【推】

#### 7.14.3 Q3 · 配对态是否影响 BLE —— **没有**【证】

- 绑定页 `0x081405B2~0x081405FC` 只做三件事：读 `qrcodeflag` → 生成文本/位图 → 置 `qrcodeflag=1`。
  没有任何 `bt_gap_*`（adv 参数）、没有写 `bt_notify`/`mmi_bt` 的 ctx、没有写连接参数。
- `qrcodeflag` 的 7 个读取点全在 `0x08132xxx / 0x08140xxx / 0x08142xxx`（LVGL 页面层），
  **没有一处**在业务链的三个区间里。
- 因此 §7.10 的 `ctx[1]` 旁路条件**不是**由配对态决定的：
  `ctx[1]` 是 bt_notify 通道上下文的"按注册名路由"开关，
  已被确认的写点是 **`0x08148A82 strb r4(=0),[r3,#1]`** —— 通道复位/连接重建时**清零**
  （同一段 0x08148A80~96 把 ctx[0x0C]、ctx[0x434]、ctx[4]/[5]/[6] 一起清）。
  【未】谁把它置 1（静态只在 0x08148000-0x0814A000 找到这一处真实写入）。
  **反证**：官方 App 能正常绑定使用 ⇒ 该路径在真实会话里必然可达 ⇒ `ctx[1]` 运行期为非 0
  ⇒ 走的是 `0x0814965E` 名字表路由（即 §7.13 的 `EXCD`），而不是 5 命令字路径。

#### 7.14.4 Q4 · `@PHICOMM_3C` —— **FOTA 升级包文件名前缀，与 BLE 无关**【证】

`0x0823A56C` 位于 **`[DL]`（download/FOTA）字符串簇**：
```
0823A54F 'FT_NVDM_GROUP'   0823A55D 'DOWNLOAD_COUNT'   0823A56C '@PHICOMM_3C'
0823A578 '12345678'        0823A581 'emmc_data.bin'    0823A58F 'expand fota file error'
```
引用点 `0x080A2D70`（字面量池）所在函数调用 `0x080A2B24`，属固件下载模块。
⇒ **不是广播名、不是服务名**，是 OTA 包/文件的命名前缀。

BLE 侧的名字在同一批的 **BLE_APP 簇**：`PHICOMM_WATCH_XX`（`0x082412D6`，邻 `BLE_SP_DTX`/`BLE_APP`/`BT_APP`/`ble gap read rssi event`）
—— 这才是广播/设备名来源（模板，实际值可能被 NVDM 覆盖）。

#### 7.14.5 结论：未绑定/已绑定态要发的报文是否不同？

**不同，但差异只在"绑定"这条命令的应答上，不在链路层。**

| 层面 | 是否受配对态影响 | 依据 |
|---|---|---|
| GATT 布局 / CCCD / MTU | 否 | §1、§7.6 |
| L1 信封（`F0F0F0F1`） | 否 | §7.4.1 |
| 名字表路由（`EXCD`） | 否 | §7.12、本 §7.14.3 |
| `_mmi_bt_recv_cb` G1~G4 | 否 | §7.4.2 |
| **cmdID=0x01 的业务应答** | **是** | `0x080ADA04`：`"Device haven't been bound."` / `"Got bind request from app, user id = %d"` / `"The user id is valid, save it."` / `"The user id is invalid"` / `"Device DEBOUND msg"` / `"Got login request, user_id = %d, cur id = %d"` / `"The user id is matched, Login done."` / `"The user id is NOT matched, Login failed."`（0x0823FC51~0x0823FEB1） |

⇒ **未绑定态要过业务层 G1，不需要任何额外报文或参数**。握手（`EXCD` + `band_receiver` + `band_shaker`）
在两种状态下走的是同一段代码；绑定态只改变 cmdID=1 的返回文本。

> 真机上"配对态也失败"因此**不是配对态造成的**，而仍是 §7.12 那个原因：
> 之前所有包用的命令字是 `DATA`/`SYNC`，在 `0x08148028` 就 return 0，从未进入切分器。
> **请用 §7.13 的 `EXCD` 版 H1 再验一次**；判定看 `[BTnotify]PARSE EXCD`（0x082874C6）是否出现。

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

### 附录 B.2：§7 新增复核（DOGP → bt_notify → mmi_bt 衔接链）

| 地址 | 内容 |
|---|---|
| 0x080BA254 | `ios indication` 的唯一组包/发送点（19 字节记录，opcode 0x1B） |
| 0x080B9356 / 0x080B969E | 两处常量池取 `0x0824880F`（= 0x080B93B4 / 0x080B96F8） |
| 0x081522A8 | 运输层发送原语（`[u16 len][u8 type][data]` → 0x0815C700 / 0x0815988C / 0x0815C770） |
| 0x0814872A..94 | L1 信封组包：`F0F0F0F1 00 00 00 LEN text\0 extra`（LEN ≤ 60，总 ≤ 1024） |
| 0x08149774 | `bt_notify_parse_header`：滑动扫魔数；0x081497E2 找不到就全丢 |
| 0x08149834 | `ctx[0x438] > 60` → `error,cmd len too long!` + 丢 8 字节 |
| 0x08149608 | `bt_notify_parse_cmd`：负载 → ctx+0x43C，`cmd_buf_plain` = ctx+0x441 |
| 0x08147F70 | `bt_notify_parse_data_header`：命令字表 0x08287B78 = DATA/SYNC/ACKY/ACKN/VERN |
| 0x0814971A | `REQV`（0x08287552）是 SYNC 的**参数**而非命令字 |
| 0x08149518 | `DATA<n>` = 分片重组：`ctx[0x28]=n`、`ctx[0x2C]` 累加，未满停在 state=2 |
| 0x080AF3A6 | `_mmi_bt_recv_cb` 回调注册（指针常量 0x080AF3DC = 0x080AC4C5） |
| 0x080AC51A | G1：`strcmp(receiver_id,"band_receiver")` 失败即静默 return |
| 0x080AC57C | G2：`data_len > 120` 即静默 return |
| 0x080AC594 | G3：`(data[0]&0xF0) != 0xA0` → `Sync header error!` |
| 0x080AC5D6 | G4：累加和校验（Σ data[0..len-2] vs data[len-1]） |
| 0x080AC52E..578 | 握手应答：`sprintf("%s %s 0 %d band_shaker",…)` → 线上 51 字节信封 |
| 0x080AC598 | 帧长 = `data[5] + 6`（更正 §3 的"帧长-7"） |
| **0x080AF1AC / 0x080AF1B8** | **★ 回调触发点**：`ldr r3,[0x1039BFAC,#0x108]` 后 `blx r3`，实参 = `ctx+0x18`(receiver_id) / `ctx+0x2C`(data) / `u16[ctx+0x82E]`(len) — §7.4.4 结论 A |
| **0x080AC434~0x080AC486** | **★ 通用发送器**：`sprintf("%s %s 0 %d ","band_sender","band_receiver",len)` + 负载 → 0x08148954 套信封 — §7.4.4 结论 B |
| 0x0823F5B5 | 格式串 `%s %s 0 %d `（设备→手机文本头，全片仅 1 处引用 = 0x080AC4AC） |
| 0x08148028 / 0x0814805C~7E | L1 `ctx[1]!=0` 旁路：拿整段文本与 `ctx+0x880` 起 10 槽 × 32B 注册名表 `strcmp`；槽 = `+0x00` 名 A / `+0x05` 名 B / `+0x1C` 有效标志 |
| 0x081484DC / 0x080AF3A8~B8 | 通道注册：`(0, "band_sender", 0x080AEFC9)`；回调槽写 `[ctx+0x108]` |
| **0x08147F84** | **`strb r5(=0),[r1,#4]`：命令字匹配前强制把 payload[4] 清零 → 第 5 字节是分隔符**（§7.9.4） |
| **0x081483B4 / 0x081483D0** | `DATA <n>` 组装：附加段长度 = `收包总长-(LEN+8)`；`src = 接收缓冲 + LEN + 8`（§7.9.3） |
| 0x081483E0 / 0x08148432 | 附加段按 `strcat` 语义（`strlen` 取尾）逐字节追加；消费 `附加段+头` |
| 0x08148704~50 | `LEN = strlen(text)+1`，`sp+32..34` 硬编码 0，`sp+35` 写 LEN；`0x0814870C` 硬限 60 |
| 0x081485AE / 0x081485C2 | 分派器按状态字节 bit1 决定是否进 `0x080B9644`（决定发不发 `ios indication`） |
| 0x080B9650~5A | `0x080B9644` 的连接句柄校验：不等则 `conn id error` 并 return（不发回执） |
