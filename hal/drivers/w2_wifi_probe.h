/* w2_wifi_probe.h — MT5931 SDIO 物理层探测结果 */
#ifndef W2_WIFI_PROBE_H
#define W2_WIFI_PROBE_H

#include <stdint.h>
#include <stdbool.h>

typedef struct {
    uint8_t  cccr_raw[4];    /* function0 CCCR 前 4 字节（SDIO 版本等） */
    uint16_t vendor;         /* SDIO Vendor ID @0x100（MTK 期望 0x0270） */
    uint16_t product;        /* SDIO Product ID @0x102 */
    uint32_t chipid;         /* MCR_WCIR @0x00（MT5931 期望 0x00005931） */
    int      init_status;    /* hal_sdio_init 返回码，0=成功 */
    uint8_t  card_detected;  /* init 成功即置 1 */
    uint8_t  mcr_ok;         /* MCR 寄存器读到 */
    uint8_t  chipid_ok;      /* chipid 低16位 == 0x5931 */
} w2_wifi_probe_t;

/* 执行一次探测（同步，可能耗时数百 ms），返回结果快照 */
const w2_wifi_probe_t *w2_wifi_probe_run(void);
/* 取最近一次结果（不触发探测） */
const w2_wifi_probe_t *w2_wifi_probe_get(void);

#endif /* W2_WIFI_PROBE_H */
