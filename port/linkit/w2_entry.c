/*
 * 真机入口桥接
 *
 * linkit_sdk 的 startup_mt2523.s（GCC 版）在完成 .data/.bss 初始化后跳到 main()。
 * 本工程的应用主流程叫 w2_app_main()（main.c），所以需要这一层把 main 桥过去。
 * 仿真构建不需要本文件（port/sim/sim_main.c 自己提供 main）。
 */
#include <stdint.h>

extern void w2_app_main(void);

int main(void)
{
    w2_app_main();          /* 内部是 for(;;)，正常情况下不返回 */
    for (;;) {
        /* 兜底：即便 w2_app_main 返回也不让 CPU 跑飞 */
    }
}

/* 注意：vApplicationStackOverflowHook / vApplicationMallocFailedHook 由 SDK 的
 * kernel/service/src/os_port_callback.c 提供，本工程不要再定义，否则链接期会报
 * multiple definition。 */
