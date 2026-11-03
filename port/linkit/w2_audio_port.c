/*
 * W2 音频 — 真机桥接层（linkit_sdk + libbt_a2dp）
 *
 * 这里是唯一接触蓝牙 A2DP 栈的地方。MT2523 的 A2DP 由联发科预编译库提供
 * （prebuilt/middleware/MTK/bluetooth/lib/libbt_a2dp.a），属于"闭源二进制
 * 可用"的范畴 —— 不影响"连耳机放歌"这一目标的达成。
 *
 * ============================================================
 * 重要：本 SDK 的 A2DP 不是 start_stream()/send_media() 这种简单接口
 * ============================================================
 * 它是"BT 栈回调 + media data node（媒体数据节点）"模型：
 *
 *   1) 用 bt_a2dp_get_init_params() 把 SBC codec 能力注册给 BT 栈；
 *   2) 远端/本地发起 START_STREAMING，在 BT 回调里调
 *      bt_a2dp_start_streaming_response(handle, true) 接受；
 *   3) 送 PCM 要 bt_a2dp_hold_media_data_node(&node) 拿到节点，
 *      填数据后再 bt_a2dp_release_media_data_node(node) 交还；
 *   4) SBC 编码由 libbt_a2dp 在节点内部完成，应用层只给 PCM；
 *   5) 角色由 bt_a2dp_role_t 决定（对耳机放歌 = source）。
 *
 * 所以下面只保留 w2_audio_sink_t 的接线骨架：函数签名、失败语义都真实，
 * 具体 BT 栈交互留 TODO，等 BT 初始化与角色配置落地后填入。
 * 刻意让 open() 返回失败 —— 宁可明确"没在放歌"，也不要假装成功。
 */
#include "w2_audio.h"

#include "bt_a2dp.h"   /* 来自 prebuilt/middleware/MTK/bluetooth/inc */

/* A2DP 流是否真的建立（由 BT 回调置位，目前未接入恒为 false） */
static bool g_a2dp_streaming = false;

static int a2dp_open(uint32_t sample_rate, uint8_t channels)
{
    (void)sample_rate;
    (void)channels;

    /* TODO(真机)：
     *   1) 确认 W2 的角色（bt_a2dp_role_t：对耳机放歌应为 source）
     *   2) bt_a2dp_get_init_params() 注册 SBC codec 能力
     *   3) 等 BT_A2DP_START_STREAMING_CNF 回调后再把 g_a2dp_streaming 置 true */
    g_a2dp_streaming = false;
    return -1;
}

static int a2dp_write(const int16_t *pcm, size_t samples)
{
    if (!g_a2dp_streaming) return -1;

    /* TODO(真机)：
     *   bt_a2dp_hold_media_data_node(&node);
     *   memcpy(node->data, pcm, samples * sizeof(int16_t));
     *   bt_a2dp_release_media_data_node(node);   // 消费完必须释放 */
    (void)pcm;
    return (int)(samples * sizeof(int16_t));
}

static void a2dp_close(void)
{
    g_a2dp_streaming = false;
    /* TODO(真机)：bt_a2dp_suspend_streaming_response() / 主动断开连接 */
}

static const w2_audio_sink_t g_a2dp_sink = {
    .open   = a2dp_open,
    .write  = a2dp_write,
    .close  = a2dp_close,
    .name   = "bt-a2dp",
};

const w2_audio_sink_t *w2_audio_port_sink(void)
{
    return &g_a2dp_sink;
}
