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

#endif /* W2_HUB_H */
