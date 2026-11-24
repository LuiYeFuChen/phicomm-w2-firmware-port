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
  ├─ W0  write(0x2AA1, "SYNC REQV")     → read(0x2AA0) = "VERN 3" + "350"   ← 首次 read 特殊：500ms × 3
  ├─ W1  write(0x2AA1, "SYNC <ts> ...") → read(0x2AA0) = "ACKY 3" + "350"
  ├─ W2  write(0x2AA1, EXCD cmd01 bind) → read(0x2AA0) = "EXCD 41" + 帧
  ├─ W3  write(0x2AA1, EXCD cmd03 login)→ read(0x2AA0) = "EXCD 42" + 帧
  └─ 之后每条业务命令：write(0x2AA1, EXCD...) → read(0x2AA0) = "EXCD <n>" + 帧
```
（W0–W3 就是全部前置，共 4 条；官方 App 还发的 W4–W12 消融实测可省，见 §5.0.2）

**连接后必须先跑 bootstrap 最小集（W0–W3 共 4 条）**，否则后续数据请求全部静默 —— 详见 §5.0。

**必须串行**：设备只有一块接收/发送缓冲（固件 `0x080B9644` 的 2048 字节环 + `0x081485A0` 的单通道状态机），
并发写会导致后一条覆盖前一条、双方都读不到回包。实现上用一个单线程队列 + 每次「写→读」加锁。

**超时与重试**：

| 环节 | 建议值 | 依据 |
|---|---|---|
| 单次 write 超时 | 3 s | 观察值远小于此 |
| 单次 read 超时 | 3 s | — |
| **首次 read（连接后第一条命令）** | **超时 500 ms × 重试 3 次** | 真机现象：**每次连接的 W0 偶发 `MISS`（第一次 read 空读），重读一次就拿到 `VERN 3`**。首次 read 时链路/设备侧还没就绪，必须放宽并多给几次机会 |
| 「写后立刻读」补偿延迟 | 首次 read 空则 `sleep(20ms)` 再读，最多 3 次 | 抓包中 R00/R17/R19 是 **0 字节空读**，官方 App 自己也会遇到，属于正常现象 |
| 整条命令重试 | 2 次 | 设备对格式错误**静默丢弃且不回包**，所以重试只对链路抖动有效；连续失败 3 次应视为协议错误而不是网络问题 |

> **首次 read 特殊化是硬要求**：W0 是整条链路的第一次读写，实测有概率首次空读。
> 若按普通 20 ms × 3 的补偿去处理，很容易把 W0 判成 `MISS` 并在上层误报"连接失败"。
> 建议实现：`firstRead = true` 时用 `timeout=500ms, retries=3`，之后恢复常规值。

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

### 5.0 ★ bootstrap 序列：最小必须集只有 4 条（W0–W3）

**真机消融结论（2026-11-25 二次消融，已推翻上一版「W0–W12 整组必需」的说法）**

判据统一为：**走完某组 bootstrap 后发 W13（`cmd 0x20` type `0x20`），看是否仍有非空回包。**

| 消融组合 | W13 结果 | 结论 |
|---|---|---|
| 全序列 W0–W12 → W13 | `EXCD 62` 78 B（SAME） | 基线 |
| 跳过 W4–W8 → W13 | `EXCD 62` 78 B（SAME） | W4–W8 可省 |
| 跳过 W4–W12（只留 W0/W1/W2/W3）→ W13 | `EXCD 62` 78 B（SAME） | **W4–W12 全部可省** |

⇒ **最小必须集 = W0 + W1 + W2 + W3，共 4 条。**

> **上一版为什么判错**：第一次消融用的对照组是「`SYNC REQV` + `SYNC time` + `bind`」，
> 也就是 **{W0, W1, W2}**——它缺的是 **W3（login，cmd `0x03`）**。
> 所以当时"全静默"的根因是**少了登录**，而不是"少了 W4–W12"。
> 补上 W3 之后，W4–W12 一个都不需要。

#### 5.0.1 最小必须集（实现按这 4 条写）

| idx | 长度 | 命令 | 作用 | 期望响应 | 证据 |
|---|---|---|---|---|---|
| **W0** | 18 B | 文本 `SYNC REQV` | 取固件版本；同时让 `bt_notify` 通道进入 `EXCD` 路由模式 | `VERN 3` + `"350"`（18 B） | 【证·消融】 |
| **W1** | 45 B | 文本 `SYNC <unix秒> <tz毫秒> 1.2 ANDROID` | 对时（设备 RTC） | `ACKY 3` + `"350"`（18 B） | 【证·消融】 |
| **W2** | 98 B | `EXCD` + cmd `0x01` plen 42 tag 1 | **bind**：上报 uid，设备置「已绑定」 | `EXCD 41`（57 B，回 cmd `0x01` plen 1 `00`） | 【证·消融】 |
| **W3** | 98 B | `EXCD` + cmd `0x03` plen 42 tag 1 | **login**：同 42 B 载荷，完成登录握手 | `EXCD 42`（58 B，回 cmd `0x03` plen 2 `00 03`） | 【证·消融】 |
| → W13 | 57 B | cmd `0x20` plen 1 type `0x20` | 第一条数据请求，**必须在这 4 条之后** | `EXCD 62`（78 B，`cmd 0x21` plen 22） | 【证·消融】 |

实现顺序：`connect` → W0 → W1 → W2 → W3 →（可以立即发数据请求）。
每步之间建议 100–150 ms（设备是单通道串行状态机，固件 `0x081485A0`）。

#### 5.0.2 已证可省的初始化帧（W4–W12，官方 App 会发但我们不需要）

这 9 条**消融实测可以不发**，功能不受影响；但官方 App 每次都发，所以它们原本很可能承担下面这些职责。
**实现策略：先按最小集跑；若发现某项功能缺失（时间不对/目标步数不生效/设备信息缺失），再按需加回。**

| idx | 长度 | cmdid | 原可能作用 | 证据 |
|---|---|---|---|---|
| W4 | 57 B | `0x01` plen 1 tag 6 | 会话/状态查询 | 【证·消融可省】 |
| W5 | 57 B | `0x03` plen 1 tag 6 | 读设备信息串（回 23 B ASCII `W2_A1_V2.36_A00_0517_WH`） | 【证·消融可省】 |
| W6 | 62 B | `0x01` plen 6 tag 2 | **BCD 对时第二次**（`1a 0b 18 10 30 0d` = 26-11-24 16:48:13），可能落 RTC 硬件 | 【证·消融可省】 |
| W7 | 66 B | `0x04` plen 10 tag 2 | 写配置块（10 B） | 【证·消融可省】 |
| W8 | 64 B | `0x05` plen 8 tag 2 | 写目标（`0x1F40` = 8000 步等） | 【证·消融可省】 |
| W9 | 57 B | `0x08` plen 1 tag 2 | 写开关位 | 【证·消融可省】 |
| W10 | 57 B | `0x04` plen 1 tag 6 | 读回配置（4 B） | 【证·消融可省】 |
| W11 | 57 B | `0x06` plen 1 tag 6 | 读步数（4 B） | 【证·消融可省】 |
| W12 | 57 B | `0x28` plen 1 tag 2 | 读回某状态（1 B） | 【证·消融可省】 |

> 注意：「可省」指的是**不影响 W13 这类数据请求**，不等于「这些配置命令没用」。
> 想让手表真正被配置成 App 期望的状态（目标步数、开关位），W7–W9 还是有意义的，
> 它们属于**业务配置**而不是**链路前置**。实现上建议：最小集走完就算连接成功，
> 配置类命令放到"设置页"按需下发。

#### 5.0.3 复现/复核命令

```
# 全序列基线（应看到 W13 -> EXCD 62 78B SAME）
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14

# 只留 W0-W3 + W13（最小集）
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14 --replay-skip 4,5,6,7,8,9,10,11,12

# 只跳 W4-W8
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14 --replay-skip 4,5,6,7,8
```

判定：把 `--replay` 输出里 **W13 那一行**的结论码与回包长度对一下，
`sent=57 resp=78` 且结论 `SAME`/`OK` 即通过。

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
偏移  长度  内容
0     8     uid 十进制 ASCII，8 字节（抓包 "00000000"）
8     4     00 00 00 00                 保留
12    8     7e ff 53 f6 6d 6e 5c 18     8 字节时间戳，大端
20    2     76 84                       固定
22    20    58 00 69 00 61 00 6f 00 6d 00 69 00 20 00 31 00 33 00 20
                                       昵称 "MyPhone   "，**UTF-16BE**，20 字节 = 10 字符
```

逐字节 hex（42 B）：

```
34 33 36 33 30 30 39 39 00 00 00 00 7e ff 53 f6
6d 6e 5c 18 76 84 58 00 69 00 61 00 6f 00 6d 00
69 00 20 00 31 00 33 00 20
```

`tools/w2_client.py::build_bind_payload(uid, nick="MyPhone   ", ts=...)` 按此生成，
已用 `build_excd(0x01/0x03, payload, tag=1)` 与抓包 W2/W3 **整包逐字节比对通过**。

> **上一版这节写错了三处**（对着 hex 数出来的）：
> 1. 没有 `01 2a` 前缀——那是帧头 `[6]=cmdid [7]=payload_len`，不属于载荷；
> 2. uid 是 **8 位**（"00000000"），不是"9 位"；
> 3. 昵称是 **UTF-16BE 的 "MyPhone   "**（`58 00 69 00 …` 按大端读是 `0058 0069 …`），
>    不是"UTF-16LE 的 小米 13"。
> 【未】uid 不足 8 位时怎么补（当前实现左补 `0`），只有 8 位 uid 有真机数据。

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
| 12 | **首次 read 用常规超时** | W0 偶发空读 → 误判连接失败 | 连接后第一条命令用 **500 ms × 重试 3 次**，之后恢复常规值（§2 超时表） |
| 13 | 以为要发全 W0–W12 | 白等 9 条命令（约 1.1 s）且多 9 次失败风险 | **最小集只有 W0–W3**，W4–W12 消融实测可省（§5.0.2） |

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
| 重放结构自检 | `--replay --dry-run` | 否 | 62 项：抓包完整性 + `judge_replay` 自洽 + 判定矩阵 + 最小集断言 + 绑定载荷复现 |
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
# 结构自检（不连设备，62 项）
python tools/w2_client.py --replay --dry-run

# 真机端到端回归
python tools/w2_client.py --addr AA:BB:CC:DD:EE:FF --replay --replay-out replay_live.json

# bootstrap 消融（见 §5.0 / §10.5）
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14 --replay-skip 4,5,6,7,8,9,10,11,12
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

`--replay --dry-run` 另外做四件事：
1. 校验 `sent` 与 `capture_writes.json` 逐字节一致（防手改）；
2. 用录制的回包反过来考 `judge_replay()`，24 条必须全判 `SAME`——保证判定逻辑本身没写错；
3. **判定矩阵**：SAME / ERR（翻转帧校验字节）/ MISS（期望有回包却空读）/ EXTRA（期望空读却有回包）
   各造一个样本，必须判对。这四条覆盖了判定的全部分支；
4. **最小集断言**：构造只含 `W0/W1/W2/W3/W13` 的 5 条序列，校验每一条都是合法信封、
   idx 与 `capture_writes.json` 对得上——防止以后有人把最小集写错；
5. **绑定载荷复现**：`build_bind_payload(00000000, "MyPhone   ", 0x0000000000000000)`
   经 `build_excd(0x01/0x03, …, tag=1)` 必须与抓包 **W2/W3 整包逐字节相同**。

---

### 10.5 bootstrap 消融实验（2026-11-25 二次消融）

**判定方法**：每轮裁剪后都发一次 **W13**（`cmd 0x20` type `0x20`），看它是否仍有非空回包。
有回包 ⇒ 被裁掉的那几条对该功能非必须；静默 ⇒ 裁多了。

| 消融组合 | W13 结果 | 结论 |
|---|---|---|
| 全序列 W0–W12 → W13（基线） | `EXCD 62`，78 B，`SAME` | 基线 |
| 跳过 W4–W8 → W13 | `EXCD 62`，78 B，`SAME` | W4–W8 可省 |
| **只留 W0/W1/W2/W3** → W13 | `EXCD 62`，78 B，`SAME` | **W4–W12 全部可省** |

命令原文（`--replay-upto 14` 表示「跑 W0…W13，W13 就是判据那一发」）：

```bash
# 基线
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14

# 跳过 W4-W8
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14 --replay-skip 4,5,6,7,8

# 最小集（只留 W0-W3）
python tools/w2_client.py --addr <MAC> --replay --replay-upto 14 --replay-skip 4,5,6,7,8,9,10,11,12
```

**结论**：bootstrap 从 13 条压到 **4 条**（W0 `SYNC REQV` → W1 `SYNC time` → W2 bind → W3 login）。

**顺带发现（已写进 §2 超时表与 §6 坑 #12）**：每次连接的 **W0 偶发 `MISS`**——
第一次 read 空读、重读一次就拿到 `VERN 3`。所以**首次 read 必须用 500 ms × 重试 3 次**，
否则会把 W0 误判成连接失败。

> 上一版「W0–W12 整组必需」的判断已作废：那次的对照组是 {W0,W1,W2}，
> 缺的是 **W3（login）**，不是 W4–W12。详见 §5.0 的说明。
