/*
 * 指针资源查表
 *
 * 数据和查表分开两个文件：w2_hands.c 由 tools/ob2c_alpha.py 生成，
 * 每次重新导出会被整份覆盖，所以把代码放在这里，避免被冲掉。
 */
#include "w2_hands.h"

#include <string.h>

const w2_hand_asset_t *w2_hand_get(const char *name)
{
    unsigned int i;

    if (name == NULL) {
        return NULL;
    }
    for (i = 0; i < w2_hand_count; i++) {
        if (strcmp(w2_hands[i].name, name) == 0) {
            return &w2_hands[i];
        }
    }
    return NULL;
}
