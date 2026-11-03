/*
 * W2 音频 — 应用层播放接口（可移植）
 *
 * 翻案结论：W2（MT2523）硬件内置 AAC/SBC 解码 + A2DP + 立体声 DAC + I2S，
 * 公开 SDK 自带 libbt_a2dp 预编译库 + MTK_BT_A2DP_ENABLE 开关，因此
 * 「连蓝牙耳机放歌」完全可行。
 *
 * 架构：应用层只认一个 PCM sink（w2_audio_sink_t），把解码出的 16bit PCM 喂给它。
 *   - 真机：port/linkit/w2_audio_port.c 把 sink 接到 libbt_a2dp（A2DP->耳机）
 *   - 仿真：port/sim/w2_audio_sim.c 把 sink 接到文件/打印
 * MP3 解码用开源 minimp3（单头文件，C99，Cortex-M 友好）；
 * AAC 则直接走芯片内置硬件解码。本接口与具体蓝牙栈解耦。
 */
#ifndef W2_AUDIO_H
#define W2_AUDIO_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* PCM 接收端 —— 由 port 层实现（A2DP/耳机，或仿真文件/打印） */
typedef struct {
    /* 打开 sink；返回 0 成功。sample_rate=Hz, channels=1/2 */
    int  (*open)(uint32_t sample_rate, uint8_t channels);
    /* 写入交错的 16bit PCM；返回接受的字节数（<0 表示错误） */
    int  (*write)(const int16_t *pcm, size_t samples);
    void (*close)(void);
    const char *name;
} w2_audio_sink_t;

/* 用指定的 sink 初始化播放器 */
bool w2_audio_init(const w2_audio_sink_t *sink);

/* 解码并播放一个音频文件（MP3 用 minimp3；AAC 走硬件解码）。
 * 返回 true 表示已成功送入播放管线。 */
bool w2_audio_play_file(const char *path);

/* 是否正在播放 */
bool w2_audio_is_playing(void);

/* 停止播放 */
void w2_audio_stop(void);

#endif /* W2_AUDIO_H */
