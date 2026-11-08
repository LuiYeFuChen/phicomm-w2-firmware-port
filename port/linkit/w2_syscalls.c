/*
 * newlib 系统调用桩（裸机必需）
 *
 * 链接 newlib 时，printf/malloc 这类函数会引用 _write/_sbrk/_read/_fstat 等
 * 一组"系统调用"。裸机上没有操作系统提供它们，必须由工程自己实现，
 * 否则链接期会报 undefined reference to `_write' / `_sbrk' 等。
 *
 * 这里给的是最小可用实现：
 *   - 输出：默认丢弃（避免 UART 未初始化时阻塞）
 *   - 堆：从链接脚本的 _end 之后按需向上增长
 * 真机上要把 _write 接到串口/syslog 才能看到 printf 的内容。
 */
#include <errno.h>
#include <stddef.h>
#include <sys/stat.h>
#include <sys/types.h>

/* 链接脚本（CMSIS 的 flash.ld）里标记的 RAM 末尾符号 */
extern char _end;

/* printf 日志经 CDC 串口发出：w2_cdc_write() 把数据追加进非缓存累加缓冲，
 * 由 w2_usb_cmd_poll() 每轮主循环经 USB 批量端点做一次 DMA 发出。USB 未
 * 就绪时数据留在缓冲里、不会阻塞（见 w2_usb_cmd.c 说明）。 */
extern void w2_cdc_write(const char *s, int len);

int _write(int fd, const char *buf, int len)
{
    (void)fd;
    if (buf && len > 0) {
        w2_cdc_write(buf, len);
    }
    return len;
}

int _read(int fd, char *buf, int len)
{
    (void)fd;
    (void)buf;
    (void)len;
    return 0;
}

int _close(int fd)
{
    (void)fd;
    return -1;
}

int _lseek(int fd, int ptr, int dir)
{
    (void)fd;
    (void)ptr;
    (void)dir;
    return 0;
}

int _fstat(int fd, struct stat *st)
{
    (void)fd;
    st->st_mode = S_IFCHR;   /* 当作字符设备 */
    return 0;
}

int _isatty(int fd)
{
    (void)fd;
    return 1;
}

int _getpid(void)
{
    return 1;
}

int _kill(int pid, int sig)
{
    (void)pid;
    (void)sig;
    errno = EINVAL;
    return -1;
}

/* newlib 的 abort() 会调 _exit，裸机上通常直接死循环等看门狗复位 */
void _exit(int status)
{
    (void)status;
    for (;;) {
        /* TODO(真机)：可在此触发 hal_wdt_restart() 主动复位，便于定位卡死 */
    }
}

/* 简易 bump 分配器：从 .bss 之后向上增长。
 * 注意本工程 LVGL 用自带 TLSF 内存池（LV_MEM_CUSTOM=0），并不走这里；
 * 只有 newlib 的 malloc（如 minimp3 内部）会用到。真机上如果堆和栈冲突，
 * 应换成 FreeRTOS 的 pvPortMalloc 或给堆设上限。 */
void *_sbrk(ptrdiff_t incr)
{
    static char *heap_end = NULL;
    char *prev;

    if (heap_end == NULL) heap_end = &_end;

    prev = heap_end;
    heap_end += incr;
    return prev;
}
