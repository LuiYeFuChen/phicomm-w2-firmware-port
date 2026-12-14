/* w2_wifi_kal.c — MT5931 WiFi KAL 适配层（Linux → MT2523 FreeRTOS + hal_sdio）
 *
 * 将 GitHub MTK5931 驱动的 kalDev* SDIO 操作替换为 MT2523 hal_sdio CMD52/CMD53。
 * 参考：
 *   _refs/MTK5931/wifi/mtk_5931/os/linux/gl_kal.c  （原 Linux 版）
 *   driver/chip/mt2523/src/hal_sdio.c              （MT2523 SDIO API）
 *   driver/chip/inc/hal_sdio.h                     （command52/53 config 结构）
 *
 * 移植核心：HAL_MCR_RD/WR(hal.h) → kalDevRegRead/Write → hal_sdio CMD52
 *           HAL_PORT_WR(hal.h)   → kalDevPortWrite    → hal_sdio CMD53 DMA
 *
 * 状态：框架代码，核心 SDIO 适配已实现，KAL 函数部分待补全（标注 TODO）
 */

/* ===== hal_sdio + FreeRTOS 头文件 ===== */
#include "hal_sdio.h"
#include "hal_gpio.h"
#include "hal_gpt.h"
#include "hal_log.h"
/* FreeRTOS */
#include "FreeRTOS.h"
#include "task.h"
#include "semphr.h"
#include <string.h>

/* MT5931 驱动类型（从 include/ 引入，编译时需配 include path）*/
/* #include "gl_kal.h"  ← 原 Linux 版，需用本文件替代 */

#define W2_WIFI_SDIO_PORT    HAL_SDIO_PORT_1   /* MSDC1 = pin4-9 mode2 */
#define W2_WIFI_SDIO_FUNC    HAL_SDIO_FUNCTION_1

/*=========================================================================
 * SDIO 底层适配：kalDev* → hal_sdio CMD52/CMD53
 *=======================================================================*/

/*
 * kalDevRegRead — 读 32 位 MCR 寄存器
 * 原 Linux: sdio_readl(func, offset) 一次读 32 位
 * MT2523:   CMD52 读 4 字节（每次 1 字节），小端组合
 * TODO: 可优化为 CMD53 读 4 字节（1 次事务代替 4 次）
 */
BOOL kalDevRegRead(P_GLUE_INFO_T prGlueInfo, UINT_32 u4Offset, PUINT_32 pu4Value)
{
    hal_sdio_command52_config_t cmd52;
    uint8_t b[4];
    int i;

    cmd52.function         = W2_WIFI_SDIO_FUNC;
    cmd52.direction        = HAL_SDIO_DIRECTION_READ;
    cmd52.read_after_write = false;
    cmd52.stop             = false;

    for (i = 0; i < 4; i++) {
        cmd52.address = u4Offset + i;
        if (hal_sdio_execute_command52(W2_WIFI_SDIO_PORT, &cmd52) != HAL_SDIO_STATUS_OK) {
            log_hal_error("kalDevRegRead fail @0x%x\n", u4Offset);
            return FALSE;
        }
        b[i] = cmd52.data;
    }
    *pu4Value = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
                ((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);
    return TRUE;
}

/*
 * kalDevRegWrite — 写 32 位 MCR 寄存器
 * 原 Linux: sdio_writel(func, val, offset)
 * MT2523:   CMD52 写 4 字节
 */
BOOL kalDevRegWrite(P_GLUE_INFO_T prGlueInfo, UINT_32 u4Offset, UINT_32 u4Value)
{
    hal_sdio_command52_config_t cmd52;
    uint8_t b[4];
    int i;

    b[0] = (uint8_t)(u4Value & 0xFF);
    b[1] = (uint8_t)((u4Value >> 8) & 0xFF);
    b[2] = (uint8_t)((u4Value >> 16) & 0xFF);
    b[3] = (uint8_t)((u4Value >> 24) & 0xFF);

    cmd52.function         = W2_WIFI_SDIO_FUNC;
    cmd52.direction        = HAL_SDIO_DIRECTION_WRITE;
    cmd52.read_after_write = false;
    cmd52.stop             = false;

    for (i = 0; i < 4; i++) {
        cmd52.address = u4Offset + i;
        cmd52.data    = b[i];
        if (hal_sdio_execute_command52(W2_WIFI_SDIO_PORT, &cmd52) != HAL_SDIO_STATUS_OK) {
            log_hal_error("kalDevRegWrite fail @0x%x\n", u4Offset);
            return FALSE;
        }
    }
    return TRUE;
}

/*
 * kalDevPortWrite — SDIO 端口写（固件下载用，HAL_PORT_WR → MCR_FWDLDR=0x80）
 * 原 Linux: sdio_memcpy_toio(func, addr, buf, len)  CMD53
 * MT2523:   hal_sdio_execute_command53_dma_blocking CMD53
 * 注意：buffer 必须非缓存 + 4 字节对齐（DMA 约束）
 */
BOOL kalDevPortWrite(P_GLUE_INFO_T prGlueInfo, UINT_32 u4Port, UINT_32 u4Len,
                     PUINT_8 pucBuf, UINT_32 u4ValidBufSize)
{
    hal_sdio_command53_config_t cmd53;

    /* TODO: u4Len > 512 时用块模式（block=true, count=块数）
     * 真实 SDK 字段（hal_sdio.h:411）为 block + operation，不是 is_block。 */
    cmd53.direction = HAL_SDIO_DIRECTION_WRITE;
    cmd53.function  = W2_WIFI_SDIO_FUNC;
    cmd53.address   = u4Port;                /* MCR_FWDLDR = 0x80 */
    cmd53.count     = (uint16_t)u4Len;       /* 字节计数 */
    cmd53.buffer    = (uint32_t)pucBuf;      /* 非缓存+4字节对齐 */
    cmd53.block     = false;                 /* 字节模式 */
    cmd53.operation = HAL_SDIO_INCREMENTING_ADDRESS;  /* 地址自增 */

    if (hal_sdio_execute_command53_dma_blocking(W2_WIFI_SDIO_PORT, &cmd53) != HAL_SDIO_STATUS_OK) {
        log_hal_error("kalDevPortWrite fail port=0x%x len=%u\n", u4Port, u4Len);
        return FALSE;
    }
    return TRUE;
}

/*
 * kalDevPortRead — SDIO 端口读（接收数据用）
 * 原 Linux: sdio_memcpy_fromio(func, buf, addr, len)  CMD53
 */
BOOL kalDevPortRead(P_GLUE_INFO_T prGlueInfo, UINT_32 u4Port, UINT_32 u4Len,
                    PUINT_8 pucBuf, UINT_32 u4ValidBufSize)
{
    hal_sdio_command53_config_t cmd53;

    cmd53.direction = HAL_SDIO_DIRECTION_READ;
    cmd53.function  = W2_WIFI_SDIO_FUNC;
    cmd53.address   = u4Port;
    cmd53.count     = (uint16_t)u4Len;
    cmd53.buffer    = (uint32_t)pucBuf;
    cmd53.block     = false;
    cmd53.operation = HAL_SDIO_INCREMENTING_ADDRESS;

    if (hal_sdio_execute_command53_dma_blocking(W2_WIFI_SDIO_PORT, &cmd53) != HAL_SDIO_STATUS_OK) {
        log_hal_error("kalDevPortRead fail port=0x%x\n", u4Port);
        return FALSE;
    }
    return TRUE;
}

/*
 * kalDevWriteWithSdioCmd52 — 写单字节（HAL_BYTE_WR 用）
 */
BOOL kalDevWriteWithSdioCmd52(P_GLUE_INFO_T prGlueInfo, UINT_32 u4Port, UINT_8 ucData)
{
    hal_sdio_command52_config_t cmd52;
    cmd52.direction        = HAL_SDIO_DIRECTION_WRITE;
    cmd52.function         = W2_WIFI_SDIO_FUNC;
    cmd52.read_after_write = false;
    cmd52.stop             = false;
    cmd52.address          = u4Port;
    cmd52.data             = ucData;
    return (hal_sdio_execute_command52(W2_WIFI_SDIO_PORT, &cmd52) == HAL_SDIO_STATUS_OK);
}

/*=========================================================================
 * KAL 内存 / 延时 / 锁 → FreeRTOS
 *=======================================================================*/

PVOID kalMemAlloc(UINT_32 u4Size, UINT_32 u4Type)
{
    (void)u4Type;
    return pvPortMalloc(u4Size);
}

VOID kalMemFree(PVOID pvPtr, UINT_32 u4Type, UINT_32 u4Size)
{
    (void)u4Type; (void)u4Size;
    vPortFree(pvPtr);
}

VOID kalMemSet(PVOID pvPtr, UINT_8 ucValue, UINT_32 u4Size)
{
    memset(pvPtr, ucValue, u4Size);
}

VOID kalMemCopy(PVOID pvDest, const VOID *pvSrc, UINT_32 u4Size)
{
    memcpy(pvDest, pvSrc, u4Size);
}

VOID kalMsleep(UINT_32 u4Ms)
{
    vTaskDelay(pdMS_TO_TICKS(u4Ms));
}

UINT_32 kalGetTimeTick(VOID)
{
    return (UINT_32)xTaskGetTickCount();
}

/*=========================================================================
 * TODO: 待实现（标注优先级）
 *=======================================================================
 *
 * [高] kalFirmwareImageMapping — 返回内嵌 WiFi 固件数组
 *      → extern const uint8_t WIFI_FW[]; extern const uint32_t WIFI_FW_SIZE;
 *      → *ppucAddr = WIFI_FW; *pu4Size = WIFI_FW_SIZE;
 *
 * [高] kalSpinLock / kalSpinUnlock — 自旋锁
 *      → xSemaphoreTake(mutex, portMAX_DELAY) / xSemaphoreGive(mutex)
 *      → 或 taskENTER_CRITICAL() / taskEXIT_CRITICAL()
 *
 * [中] kalSemSignal / kalSemWait — 信号量
 *      → xSemaphoreGive / xSemaphoreTake
 *
 * [中] kthread_run — 创建线程
 *      → xTaskCreate(wifi_tx_thread, "wifi_tx", stack, NULL, prio, &handle)
 *
 * [中] init_completion / wait_for_completion — 完成量
 *      → xSemaphoreCreateBinary + xSemaphoreTake(timeout)
 *
 * [低] kalCfgDataRead16 — NVRAM 读取
 *      → hal_nvdm_read(group, item, buf)
 *
 * [低] kalGetMacAddress — MAC 地址
 *      → hal_nvdm_read 或固定地址
 */

/*=========================================================================
 * WiFi 初始化入口（精简版，替代 gl_init.c 的 initWlan）
 *=======================================================================*/

/* WiFi 电源控制 GPIO：无定论，默认为 -1（不动任何电源脚）。
 * 注意：GPIO22 已实证为「传感器 LDO 使能」，绝不可当 WiFi 电源复用。
 * 若真机确认某个 GPIO 控制 MT5931 电源/复位，用 -DW2_WIFI_PWR_GPIO=N 传入。 */
#ifndef W2_WIFI_PWR_GPIO
#define W2_WIFI_PWR_GPIO    (-1)
#endif

/* WiFi 固件（从 oem/mt5931/wifi_fw_0x203000.bin 转 C 数组）*/
/* #include "wifi_fw.h"  ← TODO: 用 tools/ob2c.py 生成 */

extern int w2_wifi_sdio_init(void);

/*
 * w2_wifi_init — WiFi 初始化入口
 * 调用顺序参考 gl_init.c 的 initWlan → wlanProbe → wlanAdapterStart
 */
int w2_wifi_init(void)
{
    hal_sdio_config_t sdio_cfg;
    hal_sdio_status_t status;

    /* 1. WiFi 电源控制：默认不动（电源脚无定论）。
     * 仅当编译时用 -DW2_WIFI_PWR_GPIO=N 明确指定后才做断电→上电脉冲。 */
#if W2_WIFI_PWR_GPIO >= 0
    hal_gpio_set_output((hal_gpio_pin_t)W2_WIFI_PWR_GPIO, HAL_GPIO_DATA_LOW);
    vTaskDelay(pdMS_TO_TICKS(200));
    hal_gpio_set_output((hal_gpio_pin_t)W2_WIFI_PWR_GPIO, HAL_GPIO_DATA_HIGH);
    vTaskDelay(pdMS_TO_TICKS(200));
#endif

    /* 2. SDIO 总线初始化（MSDC1, pin4-9 mode2）*/
    /* TODO: pinmux 配置 pin4-9 为 MC1_A_* mode2 */
    sdio_cfg.bus_width = HAL_SDIO_BUS_WIDTH_4;
    sdio_cfg.clock     = 25000000;  /* 25MHz，可调 */
    status = hal_sdio_init(W2_WIFI_SDIO_PORT, &sdio_cfg);
    if (status != HAL_SDIO_STATUS_OK) {
        log_hal_error("hal_sdio_init fail: %d\n", status);
        return -1;
    }

    /* 3. 设置块大小（MT5931 function1）*/
    hal_sdio_set_block_size(W2_WIFI_SDIO_PORT, HAL_SDIO_FUNCTION_1, 512);

    /* 4. TODO: 创建 Adapter + 下载固件 + 启动
     *    prAdapter = wlanAdapterCreate(prGlueInfo);
     *    wlanAdapterStart(prAdapter, &regInfo, WIFI_FW, WIFI_FW_SIZE);
     *    wlanoidQueryCurrentAddr(prAdapter, ...);
     *    → 需要把 MTK5931 的 nic/+common/+mgmt/ 加入编译
     */

    log_hal_info("w2_wifi_init: SDIO OK, TODO: firmware download\n");
    return 0;
}
