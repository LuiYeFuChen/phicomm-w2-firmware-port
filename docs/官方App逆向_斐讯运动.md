# 官方 App 逆向 ·《斐讯运动》3.1.3043.0（2026-11-07）

> 目标：从手机端 App 补齐固件侧协议的【未】项（payload 字段 / 外层信封 / 加密疑云）。
> 结论先行：**空中传输层是 ASCII 文本信封 + 业务层 0xA0 分包帧；libCommand.so 的 RC4 是假加密**。

## 1. APK 来源与工具链

- 文件：`C:/Users/Clevo/Downloads/斐讯手环同步app破解版.zip`
  → `2.斐讯运动_3.1.3043.0.apk`（33.7 MB，官方主 App，同时支持 W1 手环/W2 手表）
  → `1.斐讯添加工具.apk`（绑码辅助工具）
- 工作目录：`C:/Users/Clevo/Downloads/_app_apk/`
- 本机无 Java，工具链 = **androguard 4.1.2**（dex 分析/字节码 dump）+ **pyelftools + capstone**（so 反汇编）
- DAD 反编译器输出为空（4.x 已知问题），全部走 smali 字节码 + ARM 反汇编人工分析

## 2. 包结构（ProGuard 全混淆，单字母类名）

| 包 | 角色 |
|---|---|
| `com.mediatek.wearable.*`（52 类） | **MTK Wearable 中间件 App 端**，与固件 bt_notify/dogp 配对，协议核心 |
| `com.phicomm.link.common.transaction.bluetooth.*`（362 类） | 斐讯事务层：数据同步 / FOTA 分包 / 通知 |
| `com.phicomm.link.common.data.model.*` | 数据模型（Sport 等，ByteBuffer 序列化） |

关键类：
- `wearable.d` — GATT UUID 管理：硬编码 `000018A0 / 00002AA0 / 00002AA1`（与固件逆向**双源印证**；**App 完全不使用 0x2AA2**，该特征确系 W2 固件自定义）
- `wearable.n` — 收发分发/解帧状态机（tag `[wearable]ReadDataParser`）
- `wearable.LoadJniFunction` — JNI 桥，加载 `libCommand.so`
- `wearable.o` — SPPLinker（SPP 通道，验证串 `MTKSPPForMMI`）
- `transaction.bluetooth.a` — 同步事务（"走DOGP流程开始同步数据"）
- `transaction.bluetooth.d/f` — Sport 数据序列化（`打包的压缩数据`/`压缩的校验结果，前后%s一致` → 同步数据有 LZW/Zlib 压缩层）

## 3. libCommand.so —— 帧编解码核心（13.6 KB ARM32）

导出符号：
```
Java_..._getCmdTypeFromJni   @0x0e85  解析命令类型
Java_..._getDataLenthFromJni @0x0fc9  解析数据长度
Java_..._getDataCmdFromJni   @0x11f1  构造发送帧
Java_..._setKeyFromJni       @0x112d  拷贝密钥到全局
getTheDataBuffer             @0x1171  分配发送缓冲
che_rc4_set_key              @0x12d7  【空函数，仅 bx lr】
che_rc4_process              @0x12c5  【纯 memcpy 循环】
```
导入：`atoi`、`asprintf`、`strlen`、`malloc`、`memcpy`；字符串 `rc4_key_mtk`、`key`。

### 3.1 "加密"是伪装【证】

`che_rc4_set_key` 是 `bx lr`（什么也不做），`che_rc4_process` 就是逐字节
`ldrb/strb` 拷贝循环。密钥符号 `rc4_key_mtk` 纯属唬人——**BLE/SPP 空中数据
自始至终是明文 ASCII 信封**。

### 3.2 外层信封 = ASCII 文本【证】

**发送**（getDataCmdFromJni，asprintf 格式串）：
```
"DATA %s"   (1)     "SYNC %s"  (2)     "MAPX %s" (5)
"MAPD %s"   (6)     "CAPC %s"  (7)     "MREE %s" (8)     "EXCD %s" (9)
```
即 `<4字节魔数> <空格> <内容字符串>`；`NewByteArray(strlen(内容)+9)`，
9 = 4(魔数)+1(空格)+4(保留/长度区)。

**接收**（getCmdTypeFromJni / getDataLenthFromJni）：
- `memcmp(buf, "DATA", 4)` → 类型码 1..9，未知 → -1
- 长度 = `atoi(buf + 5)`（跳过魔数+空格，从数字区开始解析）
- 类型 2(SYNC)/3(ACKY) 不做长度解析

魔数→类型码全表【证】：

| 魔数 | 码 | 用途（结合状态机/日志） |
|---|---|---|
| `DATA` | 1 | 数据主通道（同步数据等） |
| `SYNC` | 2 | 同步控制 |
| `ACKY` | 3 | **握手应答**（收到即 `isHandshake=true`） |
| `VERN` | 4 | 版本交换（VERSION 流程） |
| `MAPX` | 5 | EPO/星历头部 |
| `MAPD` | 6 | EPO/星历数据 |
| `CAPC` | 7 | 未知（容量/能力？） |
| `MARE` | 8 | 未知 |
| `EXCD` | 9 | 未知 |
| `REQV` | — | App→固件 **SPP 通道握手**：`getDataCmdFromJni(REQV, "MTKSPPForMMI")` |

### 3.3 接收状态机（wearable.n，ReadDataParser）【证】

```
1. 接收缓冲累计，满 a 字节信封头 → cmdBuffer
2. getCmdTypeFromJni(cmdBuffer) → mCommandType
   -1 → 抛异常 "[getCmdAndDataLenth] CMD156789 Parse error"
     （日志串证实 1/5/6/7/8/9 为数据组）
3. 类型 3(ACKY) → 置 isHandshake=true，握手流程推进
4. 类型 1/5/6/7/8/9 → getDataLenthFromJni → 数据长度
   → 继续收满长度 → 交给上层分发
5. 类型 4(VERN) → 版本流程（Get the Version Success）
错误路径广播 Intent "Wearable.ReadDataParser.Error"
```

## 4. 与固件侧 0xA0 分包帧的关系【推】

- 固件 `mmi_bt_protocal` 收发的 0xA0 帧（`cur_pack/total_pack/chk_pos/subcmd/checksum`）
  是**业务层帧**；MTK 中间件在 GATT 空中再包一层 ASCII 信封。
- 两端证据互扣：固件 `band_sender @0x080AC434` 用 `"%s %s 0 %d "` 拼内部消息
  —— 与 App 侧 `"DATA %s"` 同构（魔数、数字区、"0"、数值）；固件 `[dt]2dt_send`
  日志的 `left_size / dt_unite_size / dt_offset_send_size` 就是信封里的数字区语义
  （剩余长度 / 单包大小 / 已发偏移）。
- **数字区语义**：由固件 dt 层变量推断为 `总长 单包大小 已发偏移`，精确格式
  （字段顺序、是否 %05d 定宽）需一次 HCI 抓包实锤【未】。

## 5. 对复刻自研固件的意义

1. BLE `0x2AA1` 写入 / `0x2AA0` notify 的载荷是明文 ASCII 信封，无需实现任何加密。
2. 自研固件要兼容原厂 App：
   - 收：解析 `魔数(4B) + 空格 + atoi 数字区 + 数据体`
   - 发：`asprintf` 同构格式拼回
   - 握手：应答 `ACKY`；版本：`VERN` 流程
3. SPP 通道：连接后第一包必须是 `REQV MTKSPPForMMI` 应答验证。
4. 数据同步有压缩层（App 侧日志 `打包的压缩数据`/`压缩的校验结果`），
   与固件 FOTA LZW 同族，待逐字段实锤。

## 6. 本轮产物

| 文件 | 内容 |
|---|---|
| `Downloads/_app_apk/out/libCommand_funcs.txt` | 7 个协议函数完整 ARM 反汇编 |
| `Downloads/_app_apk/out/com_mediatek_wearable_*.smali` | MTK 中间件 52 类字节码 |
| `Downloads/_app_apk/out/smali_com_phicomm_link_common_transaction_*.smali` | 斐讯事务层关键类 |
| `Downloads/_app_apk/out/_hits.txt` | 协议日志字符串 → 类/方法映射 |
| `Downloads/_app_apk/*.py` | androguard/capstone 分析脚本（可复用） |

## 7. 剩余【未】项（按价值排序）

1. 信封数字区精确语义（固件 dt 层 / HCI 抓包）
2. 同步数据压缩算法与帧（App d/f 类 ByteBuffer 逻辑 + 固件 lzw.c 对照）
3. `CAPC/MARE/EXCD` 三个魔数的用途（EXCD 已知用于 `bnsrv_time` 新格式对时）
4. ~~对时 0x01（6B）/用户信息 0x04（10B）字段序~~
   → **已解（2026-11-07 第二轮）**，见 `docs/官方App通讯协议逆向.md` §3.2b：
   - 0x04 = 体重 u16 / 身高 u16 / 生日 YYYYMMDD u32 / 性别 u8 / 保留 u8，全部大端
   - 0x01 语义 = UTC 秒 + 时区偏移（App 发文本信封，固件 dt 层转 6B 二进制）
5. 0x2AA2 特征用途（App 不使用，疑为表盘推送等 W2 私有功能）

## 8. 第二轮补充（同日）：payload 打包端

- 打包工具类 `transaction.bluetooth.d`：`b`=写 byte、`a`=写 **short 大端**、
  `k`=写 **int 大端** —— 所有 payload 多字节整数一律大端【证】。
- 用户信息 0x04 打包 = `transaction.bluetooth.a.NU()[B`【证】：
  `[0..1]体重 / [2..3]身高(BQ) / [4..7]生日YYYYMMDD / [8]性别 / [9]=0`。
- 对时打包 = `wearable.n` 私有方法（useNewFormat 分支）【证】：
  - 旧：`SYNC` 类型，文本 `"<UTC秒> <时区毫秒>"[ + "1"]`
  - 新：`EXCD` 类型，文本 `"bnsrv_time mtk_bnapk 0 0 <len> <UTC秒> <时区毫秒>"`
- 顺带解出：设备能力位图（5B，8bit 位图）、睡眠目标（8B：目标值/入睡时:分/起床时:分）。
- 调用点：`NU()[B` 被 `bluetooth.a` 主类 1028/1719 行两处引用（0x04 帧组装）。
