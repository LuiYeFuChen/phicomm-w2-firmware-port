/* ==================================================================
 * w2_hub.h —— cmh1000 传感器 hub（SPI3 通道）主机侧驱动接口
 *
 * 协议与下载序列的逆向依据见 docs/传感器hub通道设计.md（§2.2 帧格式、
 * §2.3 开机下载序列）。所有帧格式均已对照官方固件反汇编逐字节确认
 * （证据地址见 w2_hub.c 内注释）。
 *
 * 线程模型：裸机主循环直调，无并发保护（与 w2_bmi160 等驱动一致）。
 * ================================================================== */
#ifndef W2_HUB_H
#define W2_HUB_H

#include <stdint.h>

/* hub 寄存器窗口（官方轮询的邮箱状态寄存器也在这里） */
#define W2_HUB_REG_BOOT      0x18001000u   /* 写入 iram 载荷长度触发启动 */
#define W2_HUB_REG_MAILBOX   0x180010C0u   /* 邮箱状态（事件计数）       */

/* hub RAM 窗口 */
#define W2_HUB_DRAM_BASE     0x40000400u   /* dram 镜像下载目的地址      */
#define W2_HUB_IRAM_BASE     0x40080000u   /* iram 镜像下载目的地址      */

/* 块传输单次上限：官方下载用 256 字节块；驱动内部帧缓冲按此设计 */
#define W2_HUB_BLK_MAX       256u

/* w2_hub_probe() 的"全过"返回值（0x40000400 起的地址不会撞上这个值） */
#define W2_HUB_PROBE_PASS    0xFFFFFFFFu

/**
 * @brief  初始化 SPI3 通道（pinmux 25-28 mode5 + hal_spi_master_init）。
 *         前置条件：GPIO22 传感器 LDO 已开（w2_sensor_power(1)）。
 * @return 0 = 成功；负数 = hal_spi_master_init 返回码。
 *         只做初始化，不做总线探测（probe 由 HUB? 命令按需触发）。
 */
int32_t w2_hub_init(void);

/**
 * @brief  读 hub 寄存器（SPI 帧 cmd 0x02：发 5 字节，收 13 字节，
 *         结果为大端 32 位，位于回包偏移 9..12）。
 * @return 0 = 成功，*val = 读回值；负数 = SPI 错误码。
 */
int32_t w2_hub_reg_read(uint32_t addr, uint32_t *val);

/**
 * @brief  写 hub 寄存器（SPI 帧 cmd 0x03：发 10 字节
 *         [0x03][addr 大端×4][val 大端×4][0x00]）。
 * @return 0 = 成功；负数 = SPI 错误码。
 */
int32_t w2_hub_reg_write(uint32_t addr, uint32_t val);

/**
 * @brief  块写 hub RAM（SPI 帧 cmd 0x05，官方实现含 8 字节交错重排，
 *         本驱动按反汇编逐字节复刻，见 w2_hub.c）。
 * @param  len ≤ W2_HUB_BLK_MAX。
 * @return 0 = 成功；负数 = SPI 错误码。
 */
int32_t w2_hub_blk_write(uint32_t addr, const uint8_t *buf, uint32_t len);

/**
 * @brief  块读 hub RAM（SPI 帧 cmd 0x0A：发 5 字节，收 len+9 字节，
 *         数据在回包偏移 9 起）。
 * @param  len ≤ W2_HUB_BLK_MAX。
 * @return 0 = 成功；负数 = SPI 错误码。
 */
int32_t w2_hub_blk_read(uint32_t addr, uint8_t *buf, uint32_t len);

/**
 * @brief  hub 存活探测（仿官方 ramtest 的最小版）：
 *         向 0x40000400 块写 256B 0x55 图案 → 块读回比对；再 0xAA 一轮。
 *         每轮之间喂狗。
 * @return 首个错配字节的 hub 侧地址；W2_HUB_PROBE_PASS = 全过。
 */
uint32_t w2_hub_probe(void);

/* 首错字节的期望值 / 实际值（仅在 probe 返回非 W2_HUB_PROBE_PASS 后有效，
 * 供 CDC HUB? 命令打印"期望/实际"对照。注意：act=0xFF 且 stage=1/2 时
 * 0xFF 是"通道错误无实际值"哨兵，不是真实读数） */
uint8_t w2_hub_probe_exp(void);
uint8_t w2_hub_probe_act(void);

/* probe 失败阶段：0=PASS 1=块写 SPI 错 2=块读 SPI 错 3=块读比对错。
 * （b9ae976 版 exp/act 只在阶段 3 有值，阶段 1/2 裸 return 导致
 *  HUB? 打出 exp=0x00 act=0x00 的误导显示——本版补齐全部路径。） */
int32_t w2_hub_probe_stage(void);

/* probe 期间最近一次块写 / 块读的 SDK SPI 返回码
 * （0=OK，-1=INVALID_PARAMETER，-2=PORT 错，-3=BUSY，-4=ERROR）。
 * stage=1/2 时这两个值就是定位 DMA 路径问题的直接证据。 */
int32_t w2_hub_probe_wrc(void);
int32_t w2_hub_probe_rrc(void);

/* 最近一次块写帧 / 块读回包的前 16 字节快照（原始帧观测，HUB? 打印用）。
 * 块写快照在帧构造完成后、SPI 发送前采样；块读快照在 SPI 完成后采样
 * （含 5 字节命令回显 + 4 字节状态 + 数据区开头）。 */
const uint8_t *w2_hub_dbg_tx16(void);
const uint8_t *w2_hub_dbg_rx16(void);

/**
 * @brief  hub 固件下载（严格按官方 §2.3 序列）：
 *         ① 15 条寄存器初始化写；
 *         ② 块写 dram(0xA288B)→0x40000400、iram(0x5100DB)→0x40080000，
 *            256 字节块循环，每块写后块读回 memcmp 校验；
 *         ③ 写 reg 0x18001000 = 0x0005100D 触发启动；
 *         整包失败重试最多 3 次；每块之间喂看门狗。
 *         同步阻塞执行（总耗时约 1~2 秒），调用方负责之后才发 CDC 响应。
 * @return 0 = 成功；负数 = 失败（详见 w2_hub_dl_stat()）。
 */
int32_t w2_hub_download(void);

/* ---- 下载/初始化结果快照（CDC HUB? / HUBDL 命令用） ---- */

/* 下载统计：attempt = 第几次尝试（1 起），phase = 失败阶段（0=成功），
 *           1=寄存器初始化 2=dram 块 3=iram 块 4=启动写，
 *           blk_fail_idx = 失败块的序号（phase 2/3 时有效） */
typedef struct {
    uint32_t ok;            /* 1 = 最近一次下载成功 */
    uint32_t attempts;      /* 实际尝试次数 */
    uint32_t phase;         /* 失败阶段（见上） */
    uint32_t blk_fail_idx;  /* 失败块序号 */
    uint32_t blk_exp;       /* 失败块期望字节 */
    uint32_t blk_act;       /* 失败块实际字节 */
    uint32_t dram_blocks;   /* dram 成功校验块数 */
    uint32_t iram_blocks;   /* iram 成功校验块数 */
} w2_hub_dl_stat_t;

const w2_hub_dl_stat_t *w2_hub_dl_stat(void);

/* 最近一次 w2_hub_init() 的返回码（0 = 成功） */
int32_t w2_hub_init_rc(void);

/* ==================================================================
 * T3 —— hub 邮箱数据链路（2026-12-14 实现）
 *
 * 协议细节全部来自官方主控固件反汇编实证（见 w2_hub.c 文件头 T3 段），
 * 已确认项照抄；字段语义未确认的部分只做「原始包快照 + 计数」，
 * 绝不臆造步数/心率字段——需真机抓包后再逐字段对齐。
 * ================================================================== */

/* hub 邮箱命令字（官方 0x08020E60 / 0x08020DE0 实证） */
#define W2_HUB_CMD_QUERY_SENSORS   0x1090u   /* 查询传感器列表 */
#define W2_HUB_CMD_CONFIG_SENSOR   0x1091u   /* 配置传感器 enable/rate/latency */

/* hub 上报事件 type（官方 nanohub 包 pkt[0..3] 命令字，字段语义待真机确认） */
#define W2_HUB_EVT_DATA_SYNC       0x0021u   /* 0x21 数据同步（41B 记录，卡点1） */

#define W2_HUB_T3_PKT_MAX          268u      /* 官方收包扫描上限 0x10C */
#define W2_HUB_T3_SNAP_MAX         32u       /* 原始包快照保留前 32 字节 */

/* T3 运行统计（CDC HUBT3 命令打印用） */
typedef struct {
    uint32_t poll_calls;    /* w2_hub_poll() 调用次数 */
    uint32_t mbox_seen;     /* 邮箱寄存器非零（有包）次数 */
    uint32_t pkt_ok;        /* 收到并通过 CRC 的事件包数 */
    uint32_t pkt_crc_fail;  /* CRC 校验失败包数 */
    uint32_t pkt_bad_hdr;   /* 包头同步失败次数 */
    uint32_t cmd_sent;      /* 下发命令累计成功数 */
    uint32_t cmd_fail;      /* 下发命令累计失败数 */
    uint32_t last_cmd;      /* 最近一次下发命令字 */
    uint32_t last_seq;      /* 最近一次下发序列号 */
    uint32_t last_evt_cmd;  /* 最近一包的事件命令字（未确认语义，原样记录） */
    uint32_t last_pkt_len;  /* 最近一包长度（pkt[9]+14） */
    uint32_t last_crc_ok;   /* 最近一包 CRC 是否通过 */
    uint8_t  last_pkt[W2_HUB_T3_SNAP_MAX];  /* 最近一包前 32 字节原始 hex */
} w2_hub_t3_stat_t;

/**
 * @brief  CRC-32（poly=0x04C11DB7，init=0xFFFFFFFF，xorout=0，非反射，
 *         nibble 表法）。官方 0x0801ED4C 逐行复刻，表 @0x081902CC。
 *         注意是「小端 word 变体」：官方用 ldr 小端读 4 字节再 crc^=word，
 *         与标准 CRC-32/MPEG-2 的大端注入不同（"123456789" 自检值
 *         0xAFF19057，而非标准 0x0376E6E7）；构造与校验同函数故自洽。
 *         覆盖长度参数 len 是「从 pkt[0] 起、含 data 的字节数」，
 *         官方在构造包时传 data_len+10（见 0x0801EE56）。
 */
uint32_t w2_hub_crc32(const uint8_t *data, uint32_t len);

/**
 * @brief  下发一条 hub 邮箱命令（构造 0x0B 帧，内部完成 0x31 包头/seq/
 *         cmd/len/data/CRC 组装，send_length = payload_len + 5）。
 * @param  cmd  命令字（W2_HUB_CMD_QUERY_SENSORS / CONFIG_SENSOR / 原样命令号）
 * @param  data 命令数据（可为 NULL，此时 data_len 必须为 0）
 * @return 0 = 成功；负数 = SPI 失败
 */
int32_t w2_hub_mailbox_send(uint32_t cmd, const uint8_t *data, uint32_t data_len);

/**
 * @brief  读一包 hub 事件（轮询 0x180010C0 最多 timeout 次 → 块读
 *         0x40000200/282B → 扫 0xFF+0x31 → 长度 pkt[9]+14 → CRC 校验）。
 * @param  out      输出缓冲（至少 W2_HUB_T3_PKT_MAX 字节）
 * @param  out_len  输入=缓冲容量，输出=包长度
 * @return 0 = 收到合法包；1 = 邮箱无包/超时；<0 = SPI 或 CRC 错
 */
int32_t w2_hub_event_recv(uint8_t *out, uint32_t *out_len, uint32_t timeout);

/**
 * @brief  一次性 T3 bootstrap：下发 0x1090 查询传感器列表。
 *         真机 HUBT3 命令调用；下发后由后续 w2_hub_poll() 收事件。
 */
int32_t w2_hub_t3_start(void);

/**
 * @brief  主循环周期调用（建议 1Hz）：非阻塞地尝试收一包事件并更新统计。
 *         内部 timeout=0（只读一次邮箱寄存器，无包立即返回），不影响主循环节奏。
 */
void w2_hub_poll(void);

const w2_hub_t3_stat_t *w2_hub_t3_stat(void);

#endif /* W2_HUB_H */
