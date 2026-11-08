/*
 * 官方表盘资源接口
 *
 * 数据来自手表数据分区里的 .ob 文件（原厂表盘），由 tools/ob2c.py
 * 转成 RLE 压缩的 C 数组编进固件。这样界面用的是原厂设计稿，
 * 不存在"自己画得难看"的问题，也不用担心画到钢圈底下。
 *
 * .ob 格式（见 tools/ob_tool.py 头注释）：
 *   0x00  32B  文件名
 *   0x20  u32  宽      0x24  u32  高
 *   0x38  w*h*2 RGB565 小端
 *   其后  w*h   alpha 平面（全 0 表示不透明）
 */
#ifndef W2_FACES_H
#define W2_FACES_H

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char    *name;      /* 资源名，如 "d2" */
    unsigned short w;
    unsigned short h;
    const unsigned char *rle; /* RLE 数据：[count][lo][hi] 循环 */
    unsigned int   rle_len;
} w2_face_asset_t;

extern const w2_face_asset_t w2_faces[];
extern const unsigned int    w2_face_count;

/*
 * 解压到 dst（RGB565，小端，w*h 个 uint16）。
 * cap 是 dst 的容量（像素数）。返回写入的像素数，0 表示失败。
 * 注意：不做任何颜色通道调整 —— 送显前的 R/G 修正在显示驱动里统一做。
 */
unsigned int w2_face_decode(const w2_face_asset_t *a,
                            unsigned short *dst, unsigned int cap);

/* 按名字查表，找不到返回 -1 */
int w2_face_index(const char *name);

#ifdef __cplusplus
}
#endif

#endif /* W2_FACES_H */
