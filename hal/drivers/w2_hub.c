/* ==================================================================
 * w2_hub.c —— cmh1000 传感器 hub（SPI3 通道）主机侧驱动实现
 *
 * 【协议帧格式的证据】（_re/disasm.txt，文件偏移 X ↔ 地址 0x08000000+X；
 * 全部由工程师寇豆码 2026-11-09 用 capstone 重新反汇编逐字节核实）：
 *
 *  · 读寄存器（官方函数 0x080224E8，经 0x0801E9FC 总线收发）：
 *      tx[0]=0x02, tx[1..4]=addr 大端；收 13 字节；
 *      值 = rx[9..12] 大端（官方以 rx[+0x20d..0x210] 拼 32 位）。
 *  · 写寄存器（官方函数 0x08022324，经 0x0801E968 总线单发）：
 *      发 10 字节：[0x03][addr 大端×4][val 大端×4][0x00]。
 *      （设计文档 §2.2 写的"13 字节事务"与实际不符，以此为准。）
 *  · 块写（官方函数 0x080223B4）：发 len+6+(len&7) 字节：
 *      [0x05][addr 大端×4] + 载荷；载荷 = 原数据先直拷，再把每个
 *      8 字节块倒序重排（尾部不足 8 字节的部分按官方尾部算法处理，
 *      见 w2_hub_blk_write 内注释）；尾部多出的字节保持 0xFF 填充。
 *  · 块读（官方函数 0x08022478）：发 5 字节 [0x0A][addr 大端×4]，
 *      收 len+9 字节，数据在 rx+9 起（rx 前 5 字节为命令回显、
 *      rx[5..8] 为状态）。
 *  · 邮箱下发（官方函数 0x0802236C，T3 用）：[0x0B][40 00 00 00][包体]。
 *
 * 【SPI 配置证据】官方 0x080226F4（总线初始化入口）在栈上构造
 *  hal_spi_master_config_t{6291456, slave=0, bit_order=1(MSB),
 *  polarity=0, phase=0} —— 即 CPOL=0/CPHA=0（mode 0）。
 *  设计文档 §2.1 结论表写的 "CPHA=1" 是把 bit_order 字节误读成
 *  phase（字面量池五元组 {0x600000,00,01,00,00} 逐项对照结构体
 *  {freq, slave, bit_order, polarity, phase} 即可澄清）。本驱动
 *  按反汇编实证用 PHASE0；真机若通不过再试 PHASE1（一处常量即可改）。
 * ================================================================== */
#include <string.h>

#include "hal_spi_master.h"
#include "hal_gpio.h"          /* hal_gpio_init / hal_pinmux_set_function */
#include "hal_wdt.h"           /* hal_wdt_feed：长活期间必须周期喂狗       */
#include "memory_attribute.h"  /* ATTR_ZIDATA_IN_NONCACHED_RAM_4BYTE_ALIGN */

#include "w2_hub.h"
#include "w2_hub_fw.h"         /* W2_HUB_FW_DRAM / W2_HUB_FW_IRAM         */

/* ---- SPI 通道参数（全部来自官方固件实证，见文件头注释） ---- */
#define W2_HUB_SPI_PORT     HAL_SPI_MASTER_3
#define W2_HUB_SPI_FREQ     6291456u   /* 0x600000，官方运行值 */

/* 调试期可一键改模式：官方实证 PHASE0；文档原判 PHASE1 备查 */
#define W2_HUB_SPI_PHASE    HAL_SPI_MASTER_CLOCK_PHASE0
#define W2_HUB_SPI_POL      HAL_SPI_MASTER_CLOCK_POLARITY0

/* pinmux：pin25-28 mode5 = MA_SPI3_A_CS/SCK/MOSI/MISO（hal_pinmux_define.h），
 * 上下拉已在 w2_gpio_init() 按 w2_pinmap.h 恢复官方状态（CS/SCK/MOSI 无
 * 上下拉、MISO 下拉），这里只管复用功能。 */
static void w2_hub_pinmux(void)
{
    hal_gpio_init(HAL_GPIO_25);
    hal_gpio_init(HAL_GPIO_26);
    hal_gpio_init(HAL_GPIO_27);
    hal_gpio_init(HAL_GPIO_28);
    hal_pinmux_set_function(HAL_GPIO_25, HAL_GPIO_25_MA_SPI3_A_CS);
    hal_pinmux_set_function(HAL_GPIO_26, HAL_GPIO_26_MA_SPI3_A_SCK);
    hal_pinmux_set_function(HAL_GPIO_27, HAL_GPIO_27_MA_SPI3_A_MOSI);
    hal_pinmux_set_function(HAL_GPIO_28, HAL_GPIO_28_MA_SPI3_A_MISO);
}

/* ---- SPI DMA 缓冲 ----
 * 【真机实证 08944e8：st=1 wrc=-1 的根因】本工程 data/bss/heap 全部落
 * 在 0x100xxxxx（flash.ld 把 .cached_data/bss 偏移到 VRAM 基址），而
 * w2_cache.c 使能的 cache 区域正是 VRAM_BASE+VRAM_LENGTH = 0x10000000
 * +4MB —— 即普通静态缓冲在【可缓存】地址区间，SDK 的 DMA 入口对每个
 * 缓冲跑 hal_cache_is_cacheable() → true → 直接拒绝（-1 INVALID_
 * PARAMETER）。这就是"寄存器 polling 全通、块操作 DMA 全挂"的原因。
 *
 * 修复（对齐工程既有模式：LCD g_buf 的 .noncached_zidata、CDC s_tx 的
 * ATTR_RWDATA_IN_NONCACHED_RAM）：放 .noncached_zidata 段。该段链接在
 * RAM 区域（0x00000000+4MB），两个使能的 cache 区域（flash、VRAM）都
 * 不覆盖 → is_cacheable=false，DMA 放行；同时 CPU 对它的读写天然绕过
 * cache，DMA 一致性无忧。 */
ATTR_ZIDATA_IN_NONCACHED_RAM_4BYTE_ALIGN static uint8_t s_hub_tx[0x200];
ATTR_ZIDATA_IN_NONCACHED_RAM_4BYTE_ALIGN static uint8_t s_hub_rx[0x200];

/* ---- 结果快照 ---- */
static int32_t          s_init_rc = -1000;   /* -1000 = 尚未 init */
static w2_hub_dl_stat_t s_dl_stat;

int32_t w2_hub_init_rc(void)
{
    return s_init_rc;
}

const w2_hub_dl_stat_t *w2_hub_dl_stat(void)
{
    return &s_dl_stat;
}

int32_t w2_hub_init(void)
{
    hal_spi_master_config_t cfg;

    w2_hub_pinmux();

    cfg.clock_frequency = W2_HUB_SPI_FREQ;
    cfg.slave_port      = HAL_SPI_MASTER_SLAVE_0;
    cfg.bit_order       = HAL_SPI_MASTER_MSB_FIRST;
    cfg.polarity        = W2_HUB_SPI_POL;
    cfg.phase           = W2_HUB_SPI_PHASE;

    s_init_rc = (int32_t)hal_spi_master_init(W2_HUB_SPI_PORT, &cfg);
    return s_init_rc;
}

/* ------------------------------------------------------------------
 * 寄存器读：帧 = [0x02][addr 大端×4]，收 13 字节，值在 rx[9..12] 大端。
 * 官方 0x080224E8 逐行复刻。13 字节 < 32 字节 polling 上限，走轮询通道
 * （无需 DMA 对齐/缓存约束）。
 * ------------------------------------------------------------------ */
int32_t w2_hub_reg_read(uint32_t addr, uint32_t *val)
{
    hal_spi_master_send_and_receive_config_t xfer;
    uint8_t tx[8];    /* 帧头 5 字节（4 字节对齐无要求：polling 走 FIFO） */
    uint8_t rx[16];   /* 官方把 rx 放在 0x204 偏移的大缓冲里，语义等价 */
    int32_t rc;

    if (val == NULL) {
        return -1;
    }
    (void)memset(rx, 0, sizeof(rx));

    tx[0] = 0x02u;
    tx[1] = (uint8_t)(addr >> 24);
    tx[2] = (uint8_t)(addr >> 16);
    tx[3] = (uint8_t)(addr >> 8);
    tx[4] = (uint8_t)(addr);

    xfer.send_data      = tx;
    xfer.send_length    = 5u;
    xfer.receive_buffer = rx;
    /* SDK 语义：receive_length = 命令回显(5) + 状态(4) + 数据(4) = 13 */
    xfer.receive_length = 13u;

    rc = (int32_t)hal_spi_master_send_and_receive_polling(W2_HUB_SPI_PORT, &xfer);
    if (rc != 0) {
        return rc;
    }

    /* 官方 0x08022530-0x08022548：rx[9] 是最高字节 —— 大端 32 位 */
    *val = ((uint32_t)rx[9]  << 24) |
           ((uint32_t)rx[10] << 16) |
           ((uint32_t)rx[11] << 8)  |
           (uint32_t)rx[12];
    return 0;
}

/* ------------------------------------------------------------------
 * 寄存器写：帧 = [0x03][addr 大端×4][val 大端×4][0x00]，共 10 字节。
 * 官方 0x08022324 逐行复刻（注意：官方在 buf[9] 填 0，凑齐 4 字节对齐
 * 的 10 字节事务）。10 字节 < polling 上限，走轮询通道。
 * ------------------------------------------------------------------ */
int32_t w2_hub_reg_write(uint32_t addr, uint32_t val)
{
    uint8_t tx[12];

    tx[0]  = 0x03u;
    tx[1]  = (uint8_t)(addr >> 24);
    tx[2]  = (uint8_t)(addr >> 16);
    tx[3]  = (uint8_t)(addr >> 8);
    tx[4]  = (uint8_t)(addr);
    tx[5]  = (uint8_t)(val >> 24);
    tx[6]  = (uint8_t)(val >> 16);
    tx[7]  = (uint8_t)(val >> 8);
    tx[8]  = (uint8_t)(val);
    tx[9]  = 0x00u;                       /* 官方固定填 0 */

    return (int32_t)hal_spi_master_send_polling(W2_HUB_SPI_PORT, tx, 10u);
}

/* ------------------------------------------------------------------
 * 块写：帧 = [0x05][addr 大端×4] + 载荷（官方 0x080223B4 逐字节复刻）。
 *
 * 官方载荷构造（对照反汇编 0x080223C2-0x08022456）：
 *   1) 0x200 缓冲 memset 0xFF；
 *   2) buf[0]=0x05，buf[1..4]=addr 大端，memcpy(buf+5, data, len)；
 *   3) 交错重排：i 从 0 步进 8，只要 i+8 < len，就把 data[i..i+7] 倒序
 *      写到 buf[5+i..5+i+7]（8 字节块内首尾互换）；
 *   4) 尾部（i 停在 len-rem，rem = len-i ∈ 1..8）：buf[5+i+7-j] = data[i+j]
 *      （j=0..rem-1）—— 官方尾部就是这么写的：rem 个字节倒序放进窗口的
 *      高位槽，低位槽保持 memcpy 的直拷值；rem=8 时与整块倒序等价。
 *   5) 发送长度 = len + 6 + (len&7)，比"5+载荷"多出的字节保持 0xFF
 *      （官方原样发送，照抄，不做"优化"）。
 *
 * len=256（本驱动所有调用都是整块）时：rem=8，等价于 32 个 8 字节块
 * 全部倒序，发送 262 字节（末尾 1 字节 0xFF 填充）。
 * ------------------------------------------------------------------ */
/* ---- 原始帧观测快照（HUB? 打印用，真机定位块通道问题） ---- */
static uint8_t s_dbg_tx16[16];   /* 最近块写帧前 16 字节（发送前采样）   */
static uint8_t s_dbg_rx16[16];   /* 最近块读回包前 16 字节（完成后采样） */

const uint8_t *w2_hub_dbg_tx16(void)
{
    return s_dbg_tx16;
}

const uint8_t *w2_hub_dbg_rx16(void)
{
    return s_dbg_rx16;
}

int32_t w2_hub_blk_write(uint32_t addr, const uint8_t *buf, uint32_t len)
{
    uint32_t i, j;
    uint32_t send_len;

    if (buf == NULL || len == 0u || len > W2_HUB_BLK_MAX) {
        return -1;
    }

    (void)memset(s_hub_tx, 0xFF, sizeof(s_hub_tx));
    s_hub_tx[0] = 0x05u;
    s_hub_tx[1] = (uint8_t)(addr >> 24);
    s_hub_tx[2] = (uint8_t)(addr >> 16);
    s_hub_tx[3] = (uint8_t)(addr >> 8);
    s_hub_tx[4] = (uint8_t)(addr);
    (void)memcpy(&s_hub_tx[5], buf, len);

    /* 官方交错重排：条件与步进严格对照 0x080223F2-0x08022448 */
    i = 0u;
    while (i + 8u < len) {
        for (j = 0u; j < 8u; j++) {
            s_hub_tx[5u + i + j] = buf[i + 7u - j];
        }
        i += 8u;
    }
    /* 尾部：0x0802242C-0x0802243C（含 rem=8 与 rem<8 两种情况） */
    for (j = 0u; j < len - i; j++) {
        s_hub_tx[5u + i + 7u - j] = buf[i + j];
    }

    /* 官方发送长度：0x0802244A-0x08022452（adds r2,r5,#6; and r5,#7; add） */
    send_len = len + 6u + (len & 7u);

    /* 帧快照在发送前采样：不管 SPI 成败，HUB? 都能看到帧内容 */
    (void)memcpy(s_dbg_tx16, s_hub_tx, sizeof(s_dbg_tx16));

    /* 262 字节 > 32 字节 polling 上限 → 必须 DMA（阻塞式，裸机可用）。
     * DMA 硬约束：4 字节对齐 + 非缓存 —— 两者都由缓冲所在段保证，
     * 见文件头 s_hub_tx/s_hub_rx 的注释（08944e8 真机实证）。 */
    return (int32_t)hal_spi_master_send_dma_blocking(W2_HUB_SPI_PORT,
                                                     s_hub_tx, send_len);
}

/* ------------------------------------------------------------------
 * 块读：帧 = [0x0A][addr 大端×4]，收 len+9 字节，数据在 rx+9。
 * 官方 0x08022478 逐字节复刻（官方 memset 两个 len+9 缓冲后
 * send_and_receive，随后 memcpy(dst, rx+9, len)）。
 *
 * SDK 全双工 DMA 的传输规模由 receive_length 决定，发送侧 DMA 会以同一
 * 长度从 send_data 取数 —— 所以发送缓冲必须铺满 len+9（0xFF 填充），
 * 否则会越界读。官方正是这么做的。
 * ------------------------------------------------------------------ */
int32_t w2_hub_blk_read(uint32_t addr, uint8_t *buf, uint32_t len)
{
    hal_spi_master_send_and_receive_config_t xfer;
    uint32_t total;
    int32_t  rc;

    if (buf == NULL || len == 0u || len > W2_HUB_BLK_MAX) {
        return -1;
    }
    total = len + 9u;

    (void)memset(s_hub_tx, 0xFF, total);
    (void)memset(s_hub_rx, 0x00, total);

    s_hub_tx[0] = 0x0Au;
    s_hub_tx[1] = (uint8_t)(addr >> 24);
    s_hub_tx[2] = (uint8_t)(addr >> 16);
    s_hub_tx[3] = (uint8_t)(addr >> 8);
    s_hub_tx[4] = (uint8_t)(addr);

    xfer.send_data      = s_hub_tx;
    xfer.send_length    = total;   /* SDK DMA 路径只按 receive_length 计规模，
                                    * 发送侧给满长度防止越界取数 */
    xfer.receive_buffer = s_hub_rx;
    xfer.receive_length = total;

    rc = (int32_t)hal_spi_master_send_and_receive_dma_blocking(W2_HUB_SPI_PORT,
                                                               &xfer);
    /* 回包快照：成功与否都采样（前 5 字节命令回显 + 4 字节状态 + 数据头） */
    (void)memcpy(s_dbg_rx16, s_hub_rx, sizeof(s_dbg_rx16));
    if (rc != 0) {
        return rc;
    }
    (void)memcpy(buf, &s_hub_rx[9], len);
    return 0;
}

/* 存活探测：0x55 / 0xAA 两轮 256B 写读比对（仿官方 ramtest 0x08020968
 * 的最小版）。返回首错地址，全过返回 W2_HUB_PROBE_PASS。
 * 失败阶段（stage 1/2/3）与 SPI 返回码另存静态量，全部路径都必须
 * 记录——b9ae976 版阶段 1/2（块写/块读 SPI 错）裸 return，HUB? 打出
 * exp=0x00 act=0x00 的误导显示（真机复现），本版修正。 */
static uint8_t s_probe_tx[W2_HUB_BLK_MAX];   /* 图案缓冲（不用 DMA，无须对齐） */
static uint8_t s_probe_rx[W2_HUB_BLK_MAX];
static uint8_t s_probe_exp;
static uint8_t s_probe_act;
static int32_t s_probe_stage;   /* 0=PASS 1=块写SPI错 2=块读SPI错 3=比对错 */
static int32_t s_probe_wrc;     /* 最近一次块写 SPI rc */
static int32_t s_probe_rrc;     /* 最近一次块读 SPI rc */

uint8_t w2_hub_probe_exp(void)
{
    return s_probe_exp;
}

uint8_t w2_hub_probe_act(void)
{
    return s_probe_act;
}

int32_t w2_hub_probe_stage(void)
{
    return s_probe_stage;
}

int32_t w2_hub_probe_wrc(void)
{
    return s_probe_wrc;
}

int32_t w2_hub_probe_rrc(void)
{
    return s_probe_rrc;
}

uint32_t w2_hub_probe(void)
{
    static const uint8_t pattern[2] = { 0x55u, 0xAAu };
    uint32_t round, k;

    s_probe_stage = 0;
    s_probe_wrc   = 0;
    s_probe_rrc   = 0;

    for (round = 0u; round < 2u; round++) {
        (void)memset(s_probe_tx, pattern[round], sizeof(s_probe_tx));

        s_probe_wrc = w2_hub_blk_write(W2_HUB_DRAM_BASE, s_probe_tx,
                                       W2_HUB_BLK_MAX);
        if (s_probe_wrc != 0) {
            s_probe_stage = 1;
            s_probe_exp   = pattern[round];
            s_probe_act   = 0xFFu;   /* 通道错无实际值：哨兵，见 stage */
            hal_wdt_feed(HAL_WDT_FEED_MAGIC);
            return W2_HUB_DRAM_BASE; /* 写失败：通道本身不通 */
        }
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);

        s_probe_rrc = w2_hub_blk_read(W2_HUB_DRAM_BASE, s_probe_rx,
                                      W2_HUB_BLK_MAX);
        if (s_probe_rrc != 0) {
            s_probe_stage = 2;
            s_probe_exp   = pattern[round];
            s_probe_act   = 0xFFu;   /* 同上：哨兵 */
            hal_wdt_feed(HAL_WDT_FEED_MAGIC);
            return W2_HUB_DRAM_BASE;
        }
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);

        for (k = 0u; k < W2_HUB_BLK_MAX; k++) {
            if (s_probe_rx[k] != pattern[round]) {
                s_probe_stage = 3;
                s_probe_exp   = pattern[round];
                s_probe_act   = s_probe_rx[k];
                return W2_HUB_DRAM_BASE + k;   /* 首错字节地址 */
            }
        }
    }
    return W2_HUB_PROBE_PASS;
}

/* ------------------------------------------------------------------
 * 固件下载：官方 0x0801F164（主流程）+ 0x0801EFF4（块循环）复刻。
 *
 * 寄存器初始化表 15 条：地址/值取自字面量池 0x0801F2C8-0x0801F31C
 * 逐对核实。注意设计文档表格有一处笔误：0x1800AE3C 的值是 0x00410400
 * （文档写成 0x00041040，字位对调），以字面量池为准。
 * ------------------------------------------------------------------ */
static const struct {
    uint32_t addr;
    uint32_t val;
} s_hub_reg_init[15] = {
    { 0x18001018u, 0x00188534u },
    { 0x1800AE3Cu, 0x00410400u },   /* 文档 §2.3 表此条笔误，见上 */
    { 0x1800A068u, 0x00300003u },
    { 0x1800A060u, 0x00000005u },
    { 0x1800A064u, 0x00030000u },
    { 0x1800AE60u, 0x06A03F02u },
    { 0x1800AE44u, 0x0003A05Bu },
    { 0x1800A074u, 0x00DDD178u },
    { 0x18001100u, 0xFFFFFFFFu },
    { 0x18001104u, 0xFFFFFFFFu },
    { 0x18001164u, 0x00000007u },
    { 0x18001094u, 0x00000007u },
    { 0x18009430u, 0x00000001u },
    { 0x1800AEF0u, 0x001C0000u },
    { 0x1800A100u, 0x44002000u },
};

/* 单块下载 + 回读校验。返回 0 = 校验通过；-2 = SPI 错；-3 = 校验失败 */
static int32_t w2_hub_dl_block(uint32_t dst, const uint8_t *src, uint32_t len)
{
    int32_t  rc;
    uint32_t k;

    rc = w2_hub_blk_write(dst, src, len);
    if (rc != 0) {
        return -2;
    }
    rc = w2_hub_blk_read(dst, s_probe_rx, len);
    if (rc != 0) {
        return -2;
    }
    for (k = 0u; k < len; k++) {
        if (s_probe_rx[k] != src[k]) {
            s_dl_stat.blk_exp = src[k];
            s_dl_stat.blk_act = s_probe_rx[k];
            return -3;
        }
    }
    return 0;
}

/* 单次完整下载尝试。返回 0 = 成功；负数 = 失败（phase 已记录） */
static int32_t w2_hub_dl_once(void)
{
    uint32_t i;
    uint32_t off;
    uint32_t chunk;
    int32_t  rc;

    /* ① 15 条寄存器初始化写 */
    for (i = 0u; i < 15u; i++) {
        rc = w2_hub_reg_write(s_hub_reg_init[i].addr, s_hub_reg_init[i].val);
        if (rc != 0) {
            s_dl_stat.phase = 1u;
            return rc;
        }
    }
    hal_wdt_feed(HAL_WDT_FEED_MAGIC);

    /* ② dram：0xA288 字节 → 0x40000400，256 字节块，逐块回读校验 */
    s_dl_stat.dram_blocks = 0u;
    for (off = 0u; off < W2_HUB_FW_DRAM_LEN; off += W2_HUB_BLK_MAX) {
        chunk = W2_HUB_FW_DRAM_LEN - off;
        if (chunk > W2_HUB_BLK_MAX) {
            chunk = W2_HUB_BLK_MAX;
        }
        rc = w2_hub_dl_block(W2_HUB_DRAM_BASE + off,
                             &W2_HUB_FW_DRAM[off], chunk);
        if (rc != 0) {
            s_dl_stat.phase        = 2u;
            s_dl_stat.blk_fail_idx = off / W2_HUB_BLK_MAX;
            return rc;
        }
        s_dl_stat.dram_blocks++;
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);   /* 硬约束：长活周期喂狗 */
    }

    /* ② iram：0x5100D 字节 → 0x40080000（末块 13 字节，blk_write/read
     *    都支持非整块长度，官方交错重排的尾部算法已照抄） */
    s_dl_stat.iram_blocks = 0u;
    for (off = 0u; off < W2_HUB_FW_IRAM_LEN; off += W2_HUB_BLK_MAX) {
        chunk = W2_HUB_FW_IRAM_LEN - off;
        if (chunk > W2_HUB_BLK_MAX) {
            chunk = W2_HUB_BLK_MAX;
        }
        rc = w2_hub_dl_block(W2_HUB_IRAM_BASE + off,
                             &W2_HUB_FW_IRAM[off], chunk);
        if (rc != 0) {
            s_dl_stat.phase        = 3u;
            s_dl_stat.blk_fail_idx = off / W2_HUB_BLK_MAX;
            return rc;
        }
        s_dl_stat.iram_blocks++;
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);
    }

    /* ③ 写启动寄存器：0x18001000 = 0x0005100D（iram 载荷长度） */
    rc = w2_hub_reg_write(W2_HUB_REG_BOOT, W2_HUB_FW_IRAM_LEN);
    if (rc != 0) {
        s_dl_stat.phase = 4u;
        return rc;
    }
    hal_wdt_feed(HAL_WDT_FEED_MAGIC);
    return 0;
}

int32_t w2_hub_download(void)
{
    uint32_t attempt;
    int32_t  rc = -1;

    (void)memset(&s_dl_stat, 0, sizeof(s_dl_stat));

    /* 官方 init 任务 0x0801F794：整包失败重试最多 3 次 */
    for (attempt = 1u; attempt <= 3u; attempt++) {
        s_dl_stat.attempts = attempt;
        rc = w2_hub_dl_once();
        if (rc == 0) {
            s_dl_stat.ok = 1u;
            break;
        }
        hal_wdt_feed(HAL_WDT_FEED_MAGIC);
    }
    return (s_dl_stat.ok != 0u) ? 0 : rc;
}
