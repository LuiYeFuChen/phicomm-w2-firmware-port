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
 *   ② VRAM   0x10000000 起 4MB（显存，本工程 CPU 只读不 DMA 写）。
 * RAM 不在区域表里 → 保持 uncached：
 *   - 帧缓冲 g_buf 在 .noncached_zidata，LCD DMA 读它不受 cache 影响；
 *   - CDC 发送缓冲 s_tx 在 ATTR_RWDATA_IN_NONCACHED_RAM，同理；
 *   - 其余 RAM 里的变量本来就是 uncached 访问，没有一致性风险。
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
