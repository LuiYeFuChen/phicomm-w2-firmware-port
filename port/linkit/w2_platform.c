/*
 * 平台级数据表（linkit_sdk 要求由"项目"提供，不属于 SDK 本身）
 *
 * exception_handler.c 在崩溃时会遍历 memory_regions[] 把指定内存区间 dump 出来，
 * 但数组本身由每个工程自己定义（公开 SDK 里没有默认值）。
 * 这里只放一个结束标记 —— 即"暂不 dump 任何区域"，先保证能链接、能启动；
 * 等定位卡死/死机时再按需加入 RAM/flash 区间。
 */
#include "exception_handler.h"

memory_region_type memory_regions[] = {
    /* region_name == NULL 即数组结束标志 */
    { 0, 0, 0, 0 },
};
