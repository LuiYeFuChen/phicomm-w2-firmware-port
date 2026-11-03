/*
 * W2 音频 — PC 仿真 sink
 *
 * 把 PCM 写入“虚拟耳机”（这里只是打印统计信息），使 PC 仿真器能演示
 * 播放管线的接线，无需真实声卡或蓝牙。
 */
#include "w2_audio.h"

#include <stdio.h>

static int sim_open(uint32_t sr, uint8_t ch)
{
    printf("[audio-sim] open sink: %lu Hz, %d ch\n", (unsigned long)sr, ch);
    return 0;
}

static int sim_write(const int16_t *pcm, size_t samples)
{
    (void)pcm;
    printf("[audio-sim] wrote %lu PCM samples\n", (unsigned long)samples);
    return (int)(samples * sizeof(int16_t));
}

static void sim_close(void)
{
    printf("[audio-sim] close sink\n");
}

static const w2_audio_sink_t g_sim_sink = {
    .open   = sim_open,
    .write  = sim_write,
    .close  = sim_close,
    .name   = "sim-file",
};

const w2_audio_sink_t *w2_audio_sim_sink(void)
{
    return &g_sim_sink;
}
