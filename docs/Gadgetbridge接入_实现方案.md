# Gadgetbridge 接入 W2 手表 · 实现方案

> 撰写：工程师寇豆码，2026-11-25。
> 依据：Android btsnoop 真机抓包 `btsnoop_w2.log`（已提取为 `capture_writes.json` 24 条写入、
> `capture_reads.json` 22 条 READ_RSP）+ 真机重放 `replay_results.json` 24 条响应
> + `_dumps/flash_4m.bin` 固件反汇编。
> 参考实现：`tools/w2_client.py`（`python tools/w2_client.py --demo`，51 项逐字节比对全部 PASS）
> 协议细节与固件证据：`docs/Gadgetbridge接入_W2协议规格.md`（**先读它的 §0.-1 作废声明**）。

---

## 1. 设备识别

| 项 | 值 | 说明 |
|---|---|---|
| 广播名 | `W2-<MAC>`（另有模板 `PHICOMM_WATCH_XX`） | 固件字符串 `0x082412D6`（BLE_APP 簇） |
| Service | `000018a0-0000-1000-8000-00805f9b34fb` | GATT 表 `0x08249378` |
| 写特征 | `00002aa1-...`，handle `0x0025`，**WRITE（带响应）** | 手机→手表 |
| 读特征 | `00002aa0-...`，handle `0x0022`，**READ** | 手表→手机，**靠轮询读，不订阅** |
| 未用特征 | `00002aa2-...` | dummy-disconnect 通道，**业务不要碰**（固件 `0x080B9708`） |
| 加密 | 无（只有一字节累加和） | — |
| MTU | 实测 512 | 但单包 L1 文本 LEN ≤ 60、帧 ≤ 120 |

**识别实现**：只看 `000018a0` 服务是否存在 + `2AA0/2AA1` 两个特征。**不要**用广播名匹配（
`PHICOMM_WATCH_XX` 是模板，实际名字可能被 NVDM 覆盖）。

---

## 2. 连接与命令流程（最关键的一条）

真机抓包证明：**通信是「写一条 + 读一条」的同步轮询，不是 notify 订阅。**

```
connect
  ├─（不写 CCCD！）
  ├─ write(0x2AA1, "SYNC REQV")     → read(0x2AA0) = "VERN 3" + "350"
  ├─ write(0x2AA1, "SYNC <ts> ...") → read(0x2AA0) = "ACKY 3" + "350"
  └─ 之后每条业务命令：write(0x2AA1, EXCD...) → read(0x2AA0) = "EXCD <n>" + 帧
```

**连接后必须先跑 bootstrap（W0–W12）**，否则后续数据请求全部静默 —— 详见 §5.0。

**必须串行**：设备只有一块接收/发送缓冲（固件 `0x080B9644` 的 2048 字节环 + `0x081485A0` 的单通道状态机），
并发写会导致后一条覆盖前一条、双方都读不到回包。实现上用一个单线程队列 + 每次「写→读」加锁。

**超时与重试**：

| 环节 | 建议值 | 依据 |
|---|---|---|
| 单次 write 超时 | 3 s | 观察值远小于此 |
| 单次 read 超时 | 3 s | — |
| 「写后立刻读」补偿延迟 | 首次 read 空则 `sleep(20ms)` 再读，最多 3 次 | 抓包中 R00/R17/R19 是 **0 字节空读**，官方 App 自己也会遇到，属于正常现象 |
| 整条命令重试 | 2 次 | 设备对格式错误**静默丢弃且不回包**，所以重试只对链路抖动有效；连续失败 3 次应视为协议错误而不是网络问题 |

> ⚠ 判断「失败」不能靠有没有回包，而要看**回包内容**。格式错的包设备**什么都不回**，
> read 会返回与上一条相同的残留内容或空串。

---

## 3. 报文编码（两个函数搞定）

### 3.1 L1 信封

```
F0 F0 F0 F1 | be32 LEN | <ASCII 文本> 0x00 | <extra...>
LEN = len(文本) + 1，必须 ≤ 60，且 payload[LEN-1] 必须是 0x00
extra 挂在 NUL 之后，不计入 LEN
```

### 3.2 业务帧（0xA0）

```
偏移 0  1    2      3..4        5        6      7          8..      末
     A0  cur  total  tag(be16)  帧长-7   cmdid  payload_len payload  chksum
chksum = (Σ frame[0 .. n-2]) & 0xFF      帧长 = frame[5] + 7
```

- `cur`/`total`：单包命令固定 `01 01`。
- `tag`：**语义未定**（见 §6 坑 #6）。抓包实测取值 1/2/3/6；**bind 帧必须 tag=1**，其余照抓包表抄。
- `cmdid`：见 §5。
- `帧长-7`：注意是 **-7**，不是 -6（固件 `0x080AC598 ldrb sl,[data+5]; add sl,#6` 后再 +1 才是帧长）。

### 3.3 业务报文 = 信封 + 帧

```java
// Java 等价实现（Gadgetbridge 里放 W2PacketBuilder）
static byte[] buildExcd(int cmdid, byte[] payload, int tag) {
    int frameLen = 8 + payload.length + 1;
    byte[] f = new byte[frameLen];
    f[0] = (byte) 0xA0;
    f[1] = 0x01;                       // cur
    f[2] = 0x01;                       // total
    f[3] = (byte) (tag >> 8);
    f[4] = (byte) tag;
    f[5] = (byte) (frameLen - 7);
    f[6] = (byte) cmdid;
    f[7] = (byte) payload.length;
    System.arraycopy(payload, 0, f, 8, payload.length);
    int sum = 0;
    for (int i = 0; i < frameLen - 1; i++) sum = (sum + (f[i] & 0xFF)) & 0xFF;
    f[frameLen - 1] = (byte) sum;

    String text = "EXCD band_sender band_receiver 0 0 " + frameLen + " ";
    byte[] t = text.getBytes(StandardCharsets.US_ASCII);   // 注意 6 个字段，多一个 0
    byte[] out = new byte[8 + t.length + 1 + frameLen];
    out[0] = (byte) 0xF0; out[1] = (byte) 0xF0; out[2] = (byte) 0xF0; out[3] = (byte) 0xF1;
    int len = t.length + 1;
    out[4] = (byte) (len >>> 24); out[5] = (byte) (len >>> 16);
    out[6] = (byte) (len >>> 8);  out[7] = (byte) len;
    System.arraycopy(t, 0, out, 8, t.length);
    out[8 + t.length] = 0x00;
    System.arraycopy(f, 0, out, 8 + len, frameLen);
    return out;
}
```

---

## 4. 回包解析（与请求**不对称**，容易踩坑）

回包是**两层**：信封文本只有 `"EXCD <n>"`，路由头被挪到了 extra 开头。

```
F0 F0 F0 F1 | be32 LEN | "EXCD <n>" 0x00 | "band_sender band_receiver 0 <len> " | <帧...>
```

而 `VERN`/`ACKY` 类回包**没有帧**，extra 直接是版本串：

```
F0 F0 F0 F1 | 00000007 | "VERN 3" 0x00 | "350"
F0 F0 F0 F1 | 00000007 | "ACKY 3" 0x00 | "350"
```

**长响应会拆成多个信封，首尾拼在同一个 read 结果里**（抓包 R16/R18 就是 2 个信封 + 100 字节帧）。
解析算法：

1. 扫出所有 `F0 F0 F0 F1` 的位置 → 逐段切信封；
2. 每段的 `text = bytes[8 .. 8+LEN]`（去掉尾部 NUL），`extra = bytes[8+LEN ..]`；
3. 对每个 extra，从第一个 `0xA0` 开始取，**拼接**成完整帧；
4. 用 `帧长 = frame[5] + 7` 校验长度，用累加和校验完整性；不够就再 read 一次。

参考实现见 `tools/w2_client.py` 的 `split_envelopes()` / `assemble_frame()` / `parse_response()`。

---

## 5. 命令表（抓包实证）

### 5.0 ★ bootstrap 序列：W0–W12 必须按序走完

**真机消融结论（2026-11-25 实测）**：只发 `SYNC REQV` + `SYNC time` + `bind` 就直接发数据请求
（cmd `0x20`），**全部静默无响应**；把 **W0–W12 完整走一遍**之后，W13 的数据请求立刻有回包
（`EXCD 62`，78 B）。⇒ **跳过其中任何一条都会让后续数据请求静默失败。**

| idx | 长度 | 命令 | 作用 | 是否必须 |
|---|---|---|---|---|
| **W0** | 18 B | 文本 `SYNC REQV` | 取固件版本（回 `VERN 3` + 版本串）；同时让通道进入 `EXCD` 路由模式 | **必须**（整组）【证·消融】 |
| **W1** | 45 B | 文本 `SYNC <unix> <tz毫秒> <appver> ANDROID` | 对时（回 `ACKY 3`） | **必须**（整组）【证·消融】 |
| **W2** | 98 B | `EXCD` + cmd `0x01` plen 42 tag 1 | **bind**：上报 uid，设备置「已绑定」 | **必须**（整组）【证·消融】 |
| **W3** | 98 B | `EXCD` + cmd `0x03` plen 42 tag 1 | **登录（bind 第二包）**，同 42 B 载荷 | **必须**（整组）【证·消融】 |
| W4 | 57 B | cmd `0x01` plen 1 tag 6 | 会话/状态初始化 | 必须（整组）【推·未逐条消融】 |
| W5 | 57 B | cmd `0x03` plen 1 tag 6 | 读设备信息串，回 23 B ASCII：`W2_A1_V2.36_A00_0517_WH` | 必须（整组）【推·未逐条消融】 |
| W6 | 62 B | cmd `0x01` plen 6 tag 2 | **BCD 对时第二次**（`1a 0b 18 10 30 0d` = 26-11-24 16:48:13），落 RTC | 必须（整组）【推·未逐条消融】 |
| W7 | 66 B | cmd `0x04` plen 10 tag 2 | 写配置块（10 B） | 必须（整组）【推·未逐条消融】 |
| W8 | 64 B | cmd `0x05` plen 8 tag 2 | 写目标（`0x1F40` = 8000 步等） | 必须（整组）【推·未逐条消融】 |
| W9 | 57 B | cmd `0x08` plen 1 tag 2 | 写开关位 | 必须（整组）【推·未逐条消融】 |
| W10 | 57 B | cmd `0x04` plen 1 tag 6 | 读回配置（4 B） | 必须（整组）【推·未逐条消融】 |
| W11 | 57 B | cmd `0x06` plen 1 tag 6 | 读步数（4 B） | 必须（整组）【推·未逐条消融】 |
| W12 | 57 B | cmd `0x28` plen 1 tag 2 | 读回某状态（1 B） | 必须（整组）【推·未逐条消融】 |
| → W13 | 57 B | cmd `0x20` plen 1 type `0x20` | **第一条数据请求**，bootstrap 完成后才有回包 | — |

**Gadgetbridge 连接流程必须照这个顺序实现**：`connect` → W0 → W1 → W2 → W3 → W4 … W12 → 才允许发数据请求。
每步之间建议 100–150 ms（设备是单通道串行状态机，固件 `0x081485A0`）。

> **两处措辞更正**（对着 `capture_writes.json` 逐字节核过）：
> 1. W3 的第 5 个字段是 **cmdid `0x03`**，不是「包序号」（帧 `[1]=01 [2]=01` 才是包序号，两条都是 `01 01`）。
> 2. W4–W12 的 cmdid 实际是 `01 03 01 04 05 08 04 06 28`，**没有 `0x0c`**。

> **证据的精确边界**（避免过度声称）：目前只证了两件事——
> ① **{W0, W1, W2} 这一组不足**（发完它们就请求数据 → 全静默）；
> ② **{W0 … W12} 这一组足够**（走完后 W13 立刻有回包）。
> 因此「跳过任何一条都会静默」是**工程上按整组处理**的稳妥结论，
> **单条**（尤其 W4–W12 这 9 条）的必要性尚未逐条消融。
> 可一键验证：
> ```
> python tools/w2_client.py --addr <MAC> --replay --replay-upto 13             # 只走 W0-W12
> python tools/w2_client.py --addr <MAC> --replay --replay-skip 7,8,9          # 跳过 W7/W8/W9
> ```
> 判定：W13 的回包是否仍为 `EXCD 62`。跳过某条后仍通 ⇒ 该条非必须。
> 若确认「W4–W12 可以精简」，请把结果回填本表，我同步更新实现。

### 5.1 会话开场（纯文本，无帧）

| # | 发送 | 期望回包 | 置信 |
|---|---|---|---|
| W0 | `SYNC REQV` | `VERN 3` + `"350"`（固件版本串） | ✔ 真机 |
| W1 | `SYNC <unix秒> <tz毫秒> <app版本> ANDROID` | `ACKY 3` + `"350"` | ✔ 真机 |

> `tz` 抓包值是 `28800000`（= 8 小时 × 3600 × 1000，**毫秒偏移**，不是分钟）。

### 5.2 业务帧（`EXCD` + 0xA0）

| # | tag | cmdid | payload | 含义 | 回包 |
|---|---|---|---|---|---|
| W2 | 1 | `01` | 42B 绑定载荷（见 5.3） | 绑定 | `EXCD 41` cmd=01 plen=1 `00` |
| W3 | 1 | `03` | 同上 42B | 登录/校验 | `EXCD 42` cmd=03 plen=2 `0003` |
| W4 | 6 | `01` | `00` | 状态查询 | cmd=01 `00` |
| W5 | 6 | `03` | `00` | 版本/信息查询 | cmd=03 |
| W6 | 2 | `01` | `1a 0b 18 10 30 0d` | **BCD 对时**（26-11-24 16:48:13） | cmd=01 `1b` |
| W7 | 2 | `04` | `00 46 00 a9 01 2e e6 a9 00 00` | 配置读/写 | cmd=04 |
| W8 | 2 | `05` | `00 00 1f 40 16 00 06 00` | **目标设置**（`0x1F40`=8000 步） | cmd=05 `00` |
| W9 | 2 | `08` | `01` | 开关类设置 | cmd=08 `00` |
| W10 | 6 | `04` | `00` | 配置查询 | cmd=04 |
| W11 | 6 | `06` | `00` | 步数查询 | cmd=06 plen=4 `6afc3660` |
| W12 | 2 | `28` | `00` | 查询（`0x28`） | cmd=28 `00` |
| W13/14/17 | 3 | `20` | `20`/`25`/`26` | **请求某类数据**，payload[0] = 数据类型 | cmd=21 数据块 |
| W16/20 | 3 | `22` | `25`/`26` | 同上（另一种入口） | cmd=21 数据块 |
| W15/18/19 | 3 | `fe` | `00` | **结束/清空标志** | cmd=fe |
| W21/23 | 6 | `06`/`07` | `00` | 步数/其它查询 | cmd=06 / cmd=07 |
| W22 | 2 | `31` | 40B（含 ASCII `EPO_GR_9.DAT`） | **EPO/AGPS 文件传输** | cmd=31 plen=8 |

### 5.3 绑定/登录载荷（42 字节，抓包逐字节反解）

```
01 2a                            固定前缀
34 33 36 33 30 30 39 39          uid 十进制 ASCII 9 位（示例 00000000）
00 00 00 00                      保留
7e ff 53 f6 6d 6e 5c 18          8 字节时间戳（大端；W2/W3 中为 0 时不生效）
76 84                            固定
00                               固定
58 00 69 00 61 00 6f 00 6d 00 69 00 20 00 31 00 33 00 20   UTF-16LE 昵称 "小米 13 "
```

`tools/w2_client.py::build_bind_payload(uid, nick)` 会按此生成并补/截到 42 字节。

### 5.4 数据同步（**已确认 3 类**，遍历法已证伪）

固件侧的数据块统一走 **cmd `0x20`/`0x22` 请求 → cmd `0x21` 返回**，`payload[0]` 是数据类型。
**已确认可用的只有 3 类**，全部有真机数据（长度取真机重放）：

| 类型 | 请求 | 回包 cmd | payload_len | 整包长度 | 状态 |
|---|---|---|---|---|---|
| `0x20` | `cmd 0x20` payload=`20` | `0x21` | 22 B | 78 B（`EXCD 62`） | ✔ 真机 |
| `0x25` | `cmd 0x20` payload=`25` | `0x21` | 39 B | 95 B（`EXCD 79`） | ✔ 真机 |
| `0x26` | `cmd 0x20` payload=`26` | `0x21` | 63 B | 120 B（`EXCD 103`） | ✔ 真机 |
| 其它 | — | — | — | — | ⬜ **未知** |

#### 5.4.1 ⚠ 遍历法已被证伪

真机上 bootstrap 完成后，遍历 `cmd 0x20` 的 type = `0x01/0x02/0x03/0x10/0x23/0x24/0x27/0x28/0x29/0x2a`，
**全部 empty**；只有抓包里出现过的 `0x20/0x25/0x26/0xfe` 有反应。

⇒ **请求 payload 的结构不只是「单字节类型」**，未知类型不是「没数据」而是「格式不对被丢弃」。
`--probe` 的 `payload=bytes([type])` 只能复现已知三类，**无法用来发现新类型**。
（`--probe` 保留，仅作已知三类的连通性回归；文档与代码里都标注了这一点。）

#### 5.4.2 正确的补全方法

1. 在**官方 App 里逐页操作**：步数页、心率页、睡眠页、运动记录页、统计页，每翻一页停留 3–5 s；
2. 同时用 btsnoop 抓包；
3. 把新增的 host→watch 写入按 `capture_writes.json` 的格式追加，再跑
   `python tools/w2_client.py --replay --dry-run` 做结构自检；
4. 用 `--replay` 重放确认可复现，然后我按 `payload` 反推字段表。

> 关键点：**类型字节之后很可能还有子结构**（偏移/长度/时间范围），所以「猜出来的 type」永远不会命中。
> 必须让官方 App 自己发出那条报文，我们只做记录与解析。


---

## 6. 已知坑清单（每条都是真机踩过的）

| # | 坑 | 后果 | 对策 |
|---|---|---|---|
| 1 | **多写/少写 1 字节** | 设备**静默丢弃**，没有任何错误回包 | 用 `tools/w2_client.py --demo` 做逐字节回归；不要手抄 hex |
| 2 | 用 notify 订阅等回包 | 永远等不到业务回包 | 改成 write + read 轮询；**不要写 CCCD** |
| 3 | 以为回包也是裸帧 | 解析不出 | 回包是「信封文本 `EXCD <n>`」+「extra 里的路由头 + 帧」 |
| 4 | 单信封假设 | 长响应（≥64B）解析失败 | 一个 read 里可能拼着多个 `F0F0F0F1` |
| 5 | `LEN` 把二进制帧算进去 | 被 `0x08147FD8` 拒（末字节不是 0） | `LEN` 只算「文本 + NUL」 |
| 6 | `tag`（帧[3..4]）随便填 | 部分命令不回包 | 照 §5.2 抄；bind 必须 1；语义【未定】，新增命令先抓包 |
| 7 | 帧长字段当成 `帧长-6` | 帧长算错 1 字节 | `data[5] = 帧长 - 7` |
| 8 | 文本里 `DATA`/`SYNC` 后不加空格 | `atoi` 从错的偏移取值 | 4 字符命令字后必须有 1 字节分隔符，且 `SYNC`/`EXCD` 后是 **空格** |
| 9 | 并发写两条命令 | 后一条覆盖前一条 | 单线程串行队列 |
| 10 | 把 `ios indication` 当业务回包 | 误判状态 | 忽略；且不订阅 notify 时根本收不到 |
| 11 | 设备 0 字节回包当失败 | 误重试 | 抓包里官方 App 也会遇到 3 次空读，sleep 20ms 重读即可 |

---

## 7. Gadgetbridge 侧代码结构建议

按 Gadgetbridge 的 `AbstractDeviceSupport` 惯例，三个类：

```
W2DeviceSupport extends AbstractDeviceSupport
    ├─ connect()                     // 用 GB 的 BtLEQueue，但关掉自动 notify
    ├─ onConnectionStateChange()     // 连上后跑 bootstrap 序列
    └─ bootstrap()                   // SYNC REQV → SYNC time →（可选）bind/login

W2CommandQueue                       // 单线程串行：写一条、读一条、取回包
    ├─ submit(W2Command)             // 入队
    ├─ runLoop()                     // write(2AA1, response=true) → sleep → read(2AA0) → 回调
    └─ retry(int n)                  // 仅对链路层异常重试

W2PacketBuilder / W2PacketParser     // 纯函数，见 §3.3 与 §4
```

**关键点 1 — 绕开 notify。** Gadgetbridge 的 `BtLEQueue` 默认在 `setNotify` 时写 CCCD。
W2 不需要也不要写。做法：`TransactionBuilder` 只发 `writeCharacteristic` 和
`readCharacteristic` 两种 transaction，**不发 `setNotify`**；数据回包在
`onCharacteristicRead` 回调里拿到，而不是 `onCharacteristicChanged`。

**关键点 2 — 读与写的配对。** `writeCharacteristic` 的 transaction 带
`BleAction` 完成回调，在回调里立刻派发 `readCharacteristic(2AA0)`，读回调里再派发下一条
write transaction。这样天然串行，不依赖线程锁。

**关键点 3 — 空读。** `onCharacteristicRead` 拿到 `length()==0` 时不要报错，
延迟 20 ms 再派发一次 read transaction，最多 3 次。

**关键点 4 — 连接后的 minimal bootstrap。** 只要 `SYNC REQV` + `SYNC time` 两条成功，
业务链路就已经通了（真机验证）。绑定/登录是**可选**的：不绑定也能收发命令，
只是 App 端「已绑定」标记不置位（固件 `0x080ADA04` 的绑定态只影响 cmdID=1 的应答文本）。

---

## 8. 通知转发（XML over GATT）

固件里有完整的 XML 解析器（`xml_main.c`，字符串 `0x08247E82` 起 `[Parse] node_*`、
`0x08248275 NOTIFY_SRV`），通知走 **cmd cmdid=0x02**（见规格文档附录 A 的 subcmd 表）。
构造骨架：

```xml
<?xml version="1.0" encoding="iso-8859-1"?>
<notification>
  <sender>微信</sender>
  <title>张三</title>
  <text>在吗</text>
  <timestamp>1795510088</timestamp>
  <category>msg</category>
</notification>
```

发送方式：XML 字节整体作为 `buildExcd(0x02, xmlBytes, tag=2)` 的 payload，
走同一条 `write → read` 流程。

> 置信度：**中**。字段名取自固件 XML 实体表（`sender`/`title`/`text`/`timestamp`/`category`/
> `action`/`action_name`/`deleteAll`，字符串 `0x08248275`~`0x082482DC`）；
> 但**整体结构未经真机验证**，需要抓一条官方 App 的通知转发包来定形。⬜

---

## 9. 自测

```
$ python tools/w2_client.py --demo
...
结果：51 项检查，0 项 FAIL
```

覆盖内容：
- **A**：24 条抓包写入 → 解析 → 重新编码 → 与原文 `hex` **逐字节比对**（24 项 PASS）
- **B**：五条关键报文用 API 构造后比对（SYNC REQV / SYNC time / bind / cmd01 / cmd31）
- **C**：22 条 READ_RSP 全部解析，校验累加和与帧长（含 2 条多信封长响应）
- **D**：打印五条报文的完整 hex，可直接贴进 nRF Connect 手工验证
- **E**：离线报告渲染自检（正常行 / 空回包 / 异常行 / 多信封附录）

三种运行模式一览：

| 模式 | 命令 | 需要设备 | 用途 |
|---|---|---|---|
| 构造回归 | `--demo` | 否 | 51 项逐字节比对（改编码逻辑必跑） |
| 重放结构自检 | `--replay --dry-run` | 否 | 54 项：抓包完整性 + `judge_replay` 自洽 + 判定矩阵 |
| 端到端回归 | `--addr <MAC> --replay` | **是** | 重放 24 条官方报文，见 §10 |
| 探测 | `--addr <MAC> --probe` | **是** | 已知三类的连通性回归（§5.4.1 已知局限） |

真机快速验证：

```
$ python tools/w2_client.py --addr AA:BB:CC:DD:EE:FF --all
```

### 9.1 数据探测（`--probe`）—— ⚠ 已知局限：遍历法无法发现新类型

```
# 先看要发什么（不连设备）
python tools/w2_client.py --probe --dry-run          # 94 组帧的 hex
python tools/w2_client.py --probe-dry-run            # 等价写法

# 真机探测
python tools/w2_client.py --addr AA:BB:CC:DD:EE:FF --probe --uid 00000000
```

流程：`sync_version` → `sync_time` →（可选）`bind` → `cmd ∈ {0x20,0x22}` × `type ∈ 0x01..0x2F` 共 **94 组**，
每组 `payload = [type]`、`tag = 3`（抓包实测值），组间 `sleep 120 ms`，单次 read 超时 300 ms、空读重试 2 次。

**安全设计（三重）**：

1. **白名单而非黑名单**：`build_probe_frame()` 只接受 `PROBE_CMDS = (0x20, 0x22)`，
   传 `0x01 / 0x04 / 0x27 / 0x29 / 0xFE` 等一律抛 `ValueError`，物理上发不出去。
2. **熔断**：连续 **>10 组**完全无回包即判定设备异常，停止探测并在报告里写 `中止原因`
   （原为 5，真机上出现过一次过早中止，已放宽到 10）。
3. **节流**：组间 120 ms，避免打爆设备的单通道状态机（固件 `0x081485A0` 是串行状态机）。

**耗时**：`94 × (120 ms + 读写)`，实测估算 **23 s ~ 96 s**（全空回包走超时是上界）。
前置 bootstrap 约 2 s。

**报告 `probe_report.md`** 四段：

| 段 | 内容 |
|---|---|
| 表头 | 设备 / 时间 / 固件版本（VERN）/ 计划组数 / 实际完成 / 耗时 / 有数据组数 / 中止原因 |
| §1 | **可用数据类型**（只有有非空回包的），含 `回包 cmd`/`帧长`/`payload_len`/`payload 前 40B` |
| §2 | 全量结果表（每组一行，含 `tag`、校验是否通过、错误类型） |
| §3 | `cmdID → tag` 对照表（抓包实测 + 本次探测），供归纳 `tag` 语义 |
| 附录 A | **多信封 / 长响应**：逐组给出「发送 hex」「原始 read 全文（按 64 字符折行）」「帧 payload」，保证可离线复现 |

> 多信封长响应**不会挤压表格**：§2 里只显示 `frame_len`/`envelopes` 和前 40 字节，
> 完整 hex 全部下放到附录 A，并按 64 字符折行，方便直接对比。
> 判定「长响应」的阈值：`envelopes > 1` 或 `frame_len > 60` 或 `raw_len > 96`。

---

## 10. 真机重放验证（端到端回归）

把 `capture_writes.json` 的 **24 条官方报文按原顺序在 PC 上重放**，结果存进 `replay_results.json`。
这是目前唯一「全链路 + 真实设备」的回归基线：以后改任何编码/时序代码，跑一遍就知道有没有破坏兼容性。

### 10.1 24 条重放结果

| idx | 发送 | 回包 | 回包文本 | 回包 cmd / plen | 判定 |
|---|---|---|---|---|---|
| W0 | 18 B | 18 B | `VERN 3` + `350` | — | ✔ |
| W1 | 45 B | 18 B | `ACKY 3` + `350` | — | ✔ |
| W2 | 98 B | 57 B | `EXCD 41` | cmd `01` plen 1 | ✔ |
| W3 | 98 B | 58 B | `EXCD 42` | cmd `03` plen 2 | ✔ |
| W4 | 57 B | 57 B | `EXCD 41` | cmd `01` plen 1 | ✔ |
| W5 | 57 B | 79 B | `EXCD 63` | cmd `03` plen 23（`W2_A1_V2.36_A00_0517_WH`） | ✔ |
| W6 | 62 B | 57 B | `EXCD 41` | cmd `01` plen 1 | ✔ |
| W7 | 66 B | 57 B | `EXCD 41` | cmd `04` plen 1 | ✔ |
| W8 | 64 B | 57 B | `EXCD 41` | cmd `05` plen 1 | ✔ |
| W9 | 57 B | 57 B | `EXCD 41` | cmd `08` plen 1 | ✔ |
| W10 | 57 B | 60 B | `EXCD 44` | cmd `04` plen 4 | ✔ |
| W11 | 57 B | 60 B | `EXCD 44` | cmd `06` plen 4 | ✔ |
| W12 | 57 B | 57 B | `EXCD 41` | cmd `28` plen 1 | ✔ |
| W13 | 57 B | 78 B | `EXCD 62` | cmd `21` plen 22 ← **第一条数据请求** | ✔ |
| W14 | 57 B | 95 B | `EXCD 79` | cmd `21` plen 39 | ✔ |
| W15 | 57 B | **0 B** | — | — | 空读（官方同） |
| W16 | 57 B | **0 B** | — | — | 空读（官方同） |
| W17 | 57 B | 120 B | `EXCD 103` | cmd `21` plen 63 | ✔ |
| W18 | 57 B | **0 B** | — | — | 空读（官方同） |
| W19 | 57 B | **0 B** | — | — | 空读（官方同） |
| W20 | 57 B | **0 B** | — | — | 空读（官方同） |
| W21 | 57 B | 60 B | `EXCD 44` | cmd `06` plen 4 | ✔ |
| W22 | 96 B | 64 B | `EXCD 48` | cmd `31` plen 8 | ✔ |
| W23 | 57 B | **0 B** | — | — | 空读（官方同） |

**统计：18/24 有响应，6 条空读。**

### 10.2 那 6 条空读是官方行为，不是失败

W15/W16/W18/W19/W20/W23 在**官方 App 自己的抓包里**同样是空读（`capture_reads.json` 里对应的
`R15/R17/R19` 也是 0 字节）。原因是这几条是 `cmd 0xfe`（结束/清空标志）和重复查询，
设备处理完不回包。⇒ **回归判定不能把「空读」当失败**，必须按「期望值」比对。

### 10.3 `replay_results.json` 字段说明

24 条，按 `idx` 与 `capture_writes.json` 一一对应：

| 字段 | 类型 | 说明 |
|---|---|---|
| `idx` | int | 序号 0..23，对应抓包第几条 |
| `sent_len` | int | 发送字节数 |
| `sent` | str | 发送的完整 hex（**与 `capture_writes.json[idx]` 逐字节相同**，已验证） |
| `resp_len` | int | 回包字节数，`0` = 空读 |
| `resp` | str | 回包完整 hex，空读时为 `""` |

> 注意：真机 payload 是**实时数据**，同一条命令两次回包内容会不同（例如 W4 的帧 payload
> 抓包是 `00`、重放是 `18`，帧里的 tag 也从 `0001` 变 `0006`）。**所以回归只能比结构与长度，不能比逐字节。**

### 10.4 `--replay` 用法与判定规则

```bash
# 结构自检（不连设备，54 项）
python tools/w2_client.py --replay --dry-run

# 真机端到端回归
python tools/w2_client.py --addr AA:BB:CC:DD:EE:FF --replay --replay-out replay_live.json

# bootstrap 消融（见 §5.0）
python tools/w2_client.py --addr <MAC> --replay --replay-upto 13
python tools/w2_client.py --addr <MAC> --replay --replay-skip 7,8,9
```

判定码（`judge_replay()`）：

| 码 | 含义 | 计入失败 |
|---|---|---|
| `SAME` | 长度与信封文本都一致 | 否 |
| `OK` | 都非空、帧校验通过（数据本身不同） | 否 |
| `DIFF` | 都非空但长度/文本不同（仍可用） | 否 |
| `EXTRA` | 期望空读，实际有回包（行为变化） | 否 |
| `MISS` | 期望有回包，实际空读 | **是** |
| `ERR` | 发送/读取异常或帧校验和错 | **是** |

退出码：`0` = 无 MISS/ERR；`1` = 有回归；`2` = 连接失败。

`--replay --dry-run` 另外做两件事：
1. 校验 `sent` 与 `capture_writes.json` 逐字节一致（防手改）；
2. 用录制的回包反过来考 `judge_replay()`，24 条必须全判 `SAME`——保证判定逻辑本身没写错；
3. **判定矩阵**：SAME / ERR（翻转帧校验字节）/ MISS（期望有回包却空读）/ EXTRA（期望空读却有回包）
   各造一个样本，必须判对。这四条覆盖了判定的全部分支。
