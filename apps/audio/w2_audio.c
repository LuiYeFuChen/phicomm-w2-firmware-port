/*
 * W2 音频 — 应用层播放实现（可移植）
 *
 * 真机编译时定义 W2_AUDIO_USE_MINIMP3 即可启用 MP3 解码（需 minimp3_ex.h，
 * 由 scripts/fetch_deps.sh 拉取）。若未启用，则保留“打开->关闭”的调用骨架，
 * 二进制仍能链接，便于先做系统集成与 UI 联调。
 */
#include "w2_audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef W2_AUDIO_USE_MINIMP3
#include "minimp3_ex.h"
#endif

static const w2_audio_sink_t *g_sink = NULL;
static bool                   g_playing = false;

bool w2_audio_init(const w2_audio_sink_t *sink)
{
    g_sink = sink;
    return sink != NULL;
}

bool w2_audio_is_playing(void)
{
    return g_playing;
}

void w2_audio_stop(void)
{
    if (g_sink && g_sink->close) g_sink->close();
    g_playing = false;
}

bool w2_audio_play_file(const char *path)
{
    if (!g_sink || !g_sink->open) return false;

#ifdef W2_AUDIO_USE_MINIMP3
    /* MP3 解码：minimp3 单头文件库，输出交错的 16bit PCM。
     * mp3dec_t / mp3dec_load / mp3dec_file_info_t 来自 minimp3_ex.h。 */
    static mp3dec_t mp3;
    mp3dec_file_info_t info;
    if (mp3dec_load(&mp3, path, &info, NULL, NULL) != 0 || info.buffer == NULL)
        return false;

    if (g_sink->open(info.hz, info.channels) != 0) {
        free(info.buffer);
        return false;
    }

    const int16_t *p = info.buffer;
    size_t total = info.samples;
    while (total > 0) {
        size_t chunk = total > 4096 ? 4096 : total;
        int written = g_sink->write(p, chunk);
        if (written < 0) {
            free(info.buffer);
            if (g_sink->close) g_sink->close();
            return false;
        }
        p += chunk;
        total -= chunk;
    }

    if (g_sink->close) g_sink->close();
    free(info.buffer);

    /* 实际播放状态应由 sink 的回调/中断维护；此处简化为“已送出”。 */
    g_playing = true;
    return true;
#else
    /* 未启用 minimp3：仅演示“打开->关闭”的播放管线接线，不真正解码。
     * 接入真实解码只需在编译时定义 W2_AUDIO_USE_MINIMP3 并拉取 minimp3。 */
    (void)path;
    if (g_sink->open(44100, 2) == 0 && g_sink->close)
        g_sink->close();
    return false;
#endif
}
