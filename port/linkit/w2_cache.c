/* ==================================================================
 * T08：开 CPU cache（移植官方 sys_init.c 的 cache_init()）
 *
 * 背景：startup_mt2523.s 在复位入口明确 disable cache（"make region init
 * safer"），官方工程随后在 sys_init() 里重新使能，我们的固件一直没移植
 * 这一步 —— XIP 取指全走 uncached，CPU 性能大幅缩水（整帧 flush 数百 ms
 * 的主因之一）。
 *
 * 可缓存区域（照官方配置）：
 *   ① flash  BL_BASE 起 BL_LENGTH+CM4_LENGTH（0x08000000 ~ 0x083E0000）
 *      —— 我们的固件镜像在 CM4 区，XIP 代码/常量取指走 cache，收益最大。
 *   ② VRAM   0x10000000 起 4MB（0x10000000 ~ 0x10400000）。
 *
 * 【注意】data/bss/heap 也链接在 0x100xxxxx（flash.ld 把 .cached_data
 * 偏移到 VRAM 基址），所以普通静态变量也在上面这个可缓存区域内！
 * 任何要被硬件 DMA 读写的缓冲必须放 .noncached 段（链接在 RAM 区域
 * 0x00000000+4MB，两个 cache 区域都不覆盖）：
 *   - LCD 帧缓冲 g_buf 在 .noncached_zidata；
 *   - CDC 发送缓冲 s_tx 在 ATTR_RWDATA_IN_NONCACHED_RAM；
 *   - SPI master 的 DMA 入口还会对每个缓冲跑 hal_cache_is_cacheable()
 *     检查，可缓存地址直接拒绝（-1）—— w2_hub.c 的 SPI DMA 缓冲
 *     因此必须用 ATTR_ZIDATA_IN_NONCACHED_RAM_4BYTE_ALIGN。
 * ================================================================== */
#include "hal_cache.h"
#include "memory_map.h"   /* BL_BASE/BL_LENGTH/CM4_LENGTH/VRAM_BASE/VRAM_LENGTH
                             （SDK audio_mp3_play/inc，已在 -I 路径上） */

void w2_cache_init(void)
{
    hal_cache_region_t region, region_number;

    /* 最多 16 个区域，官方只配这 2 个 */
    hal_cache_region_config_t region_cfg_tbl[] = {
        /* cacheable address, cacheable size（两者都必须 4KB 对齐） */
        {BL_BASE,  BL_LENGTH + CM4_LENGTH},   /* flash：XIP 取指 */
        {VRAM_BASE, VRAM_LENGTH}              /* 显存 */
    };

    region_number = (hal_cache_region_t)(sizeof(region_cfg_tbl) / sizeof(region_cfg_tbl[0]));

    hal_cache_init();
    hal_cache_set_size(HAL_CACHE_SIZE_32KB);
    for (region = HAL_CACHE_REGION_0; region < region_number; region++) {
        hal_cache_region_config(region, &region_cfg_tbl[region]);
        hal_cache_region_enable(region);
    }
    for (; region < HAL_CACHE_REGION_MAX; region++) {
        hal_cache_region_disable(region);
    }
    hal_cache_enable();
}
