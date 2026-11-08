/*
 * 官方表盘资源加载：RLE 解码 + 查表
 *
 * 编码格式（tools/ob2c.py 生成，两边必须一致）：
 *     [count:1B][rgb565_lo:1B][rgb565_hi:1B]  重复 n 次
 * count 按像素计，1..255，顺序遍历（逐行）。
 */
#include "w2_faces.h"
#include <string.h>

unsigned int w2_face_decode(const w2_face_asset_t *a,
                            unsigned short *dst, unsigned int cap)
{
    const unsigned char *p;
    unsigned char *o;
    unsigned int total;
    unsigned int i;

    if (a == NULL || dst == NULL) {
        return 0u;
    }
    if (a->w == 0u || a->h == 0u) {
        return 0u;
    }

    total = (unsigned int)a->w * (unsigned int)a->h;
    if (total > cap) {
        return 0u;
    }

    p = a->rle;
    o = (unsigned char *)dst;
    i = 0u;
    while (i < a->rle_len) {
        unsigned int cnt = p[i];
        unsigned char lo, hi;

        if (cnt == 0u || i + 3u > a->rle_len) {
            break;                       /* 数据损坏，能解多少算多少 */
        }
        lo = p[i + 1];
        hi = p[i + 2];

        while (cnt-- > 0u) {
            unsigned int px = (o - (unsigned char *)dst) >> 1;

            if (px >= total) {
                return total;
            }
            o[0] = lo;
            o[1] = hi;
            o += 2;
        }
        i += 3u;
    }

    return (unsigned int)((o - (unsigned char *)dst) >> 1);
}

int w2_face_index(const char *name)
{
    unsigned int i;

    if (name == NULL) {
        return -1;
    }
    for (i = 0u; i < w2_face_count; i++) {
        if (strcmp(w2_faces[i].name, name) == 0) {
            return (int)i;
        }
    }
    return -1;
}
