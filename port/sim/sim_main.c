/*
 * PC 仿真入口（main）
 *
 * 板级外设初始化（GNSS 回放 NMEA + 音频虚拟 sink）统一收在 w2_port_init()
 * 中，与真机版（port/linkit/w2_port_linkit.c 定义 w2_port_init）保持同一接口：
 * w2_app_main() 内部会调用 w2_port_init()。本文件只负责提供 main() 与
 * w2_port_init() 的仿真实现。
 *
 * 真机没有本文件——真机由 linkit_sdk 的启动代码进入 w2_app_main()。
 */
#include "w2_hal.h"
#include "apps/watchface/w2_watchface.h"
#include "apps/audio/w2_audio.h"
#include "hal/gnss/w2_gnss.h"

/* port 层初始化函数（仿真版） */
extern void w2_gnss_sim_init(void);
extern const w2_audio_sink_t *w2_audio_sim_sink(void);

/* 应用主流程（定义在 main.c） */
extern void w2_app_main(void);

/* 仿真版板级初始化：接好 GNSS（回放 NMEA）与音频（虚拟 sink），并演示播放 */
void w2_port_init(void)
{
    w2_gnss_sim_init();
    w2_audio_init(w2_audio_sim_sink());
    w2_audio_play_file("music.mp3");
}

int main(void)
{
    printf("=== W2 firmware-port PC simulator ===\n");
    w2_app_main();
    return 0;
}
