/* ============================================================
 * thumb_flag_test.c —— QEMU 复现「47号：主线程卡 DisplayThumbnailflag 等待」
 *
 * 真机证据（47 号 trace.log，11s 窗口）：
 *   IOEV=0 / fstat=0 / read=0、usleep(1000)×16981、
 *   只有缩略图线程在扫 ZIP（18 ZIPOPEN / 94670 ZIPNAME）——
 *   主线程没回到 mui_ReadJoystick()，卡在
 *      mui_menu.c:174-177  DisplayThumbnailflag &= 0xfe;
 *                          while (DisplayThumbnailflag != 0) usleep(1000);
 *
 * 本测试直接链接产品的 `build/obj/FUN_0001972c_mui_DisplayThumbnailThread.o`
 * （同一份对象、同一份机器码），主线程按完全相同的两条语句发起「停机+等 0」，
 * 观察 bit0 是否会被缩略图线程的 **非原子 RMW**
 *      DisplayThumbnailflag = DisplayThumbnailflag | 0xc;
 *      DisplayThumbnailflag = uVar4 (flag|8);
 *      DisplayThumbnailflag = DisplayThumbnailflag & 0xf7;
 * 写回来（清掉后又置 1）⇒ 主线程永久 while。
 *
 * 需要 QEMU ≥2 vCPU（真机 cpuinfo 两核；单核时 RMW 序列在内核不抢占的中断边界内不会撕裂）。
 * ============================================================ */
#include <stdio.h>
#include <pthread.h>
#include <unistd.h>
#include <time.h>

/* —— 产品全局（与 globals.h 同名同型；函数 .o 以符号引用） —— */
unsigned int DisplayThumbnailflag;
unsigned int DAT_003af274;
unsigned int DAT_003af280;

int GetTicks(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

/* 占位：产品对象只要求符号存在；能让线程每 64 次迭代「做一次事」 */
static volatile unsigned long g_thumb_calls;
void mui_DisplayThumbnail(void)
{
    g_thumb_calls++;
    usleep(50);
}

extern void mui_DisplayThumbnailThread(void);

int main(void)
{
    int it, hangs = 0;
    setbuf(stdout, NULL);
    printf("THUMBFLAG_TEST START ncpu=%ld\n", sysconf(_SC_NPROCESSORS_ONLN));

    for (it = 0; it < 3000; it++) {
        pthread_t th;
        int ms;
        DisplayThumbnailflag = 3;          /* mui_menu.c:89 进入的初始值 */
        if (pthread_create(&th, NULL, (void *(*)(void *))mui_DisplayThumbnailThread, NULL) != 0)
            break;
        /* 错开相位：让 main 的 clear 落在缩略图线程循环的不同位置 */
        usleep((useconds_t)((it * 37) % 1500));
        DisplayThumbnailflag = DisplayThumbnailflag & 0xfe;   /* mui_menu.c:174 */
        ms = 0;
        while (DisplayThumbnailflag != 0) {                    /* mui_menu.c:177 */
            usleep(1000);
            if (++ms > 150) {                                  /* 150ms 未归零 = 卡死 */
                hangs++;
                if (hangs <= 8)
                    printf("HANG it=%d flag=0x%x thumb_calls=%lu\n",
                           it, DisplayThumbnailflag, g_thumb_calls);
                break;
            }
        }
        if (ms > 150) {
            DisplayThumbnailflag = 0;                          /* 解锁，让线程退出 */
            usleep(30000);
        } else {
            usleep(3000);                                      /* 等线程 detach 结束 */
        }
    }
    printf("THUMBFLAG_RESULT it=%d hangs=%d thumb_calls=%lu\n", it, hangs, g_thumb_calls);

    /* ---- 场景 B（确定性）：线程已退出后，菜单把 flag 置 3 但「没创建新线程」 ---- */
    {
        int ms2 = 0;
        DisplayThumbnailflag = 3;              /* mui_menu.c:89/300/335 置 3 */
        DisplayThumbnailflag = DisplayThumbnailflag & 0xfe;   /* mui_menu.c:174 */
        while (DisplayThumbnailflag != 0) {    /* 无人清 → 永久 */
            usleep(1000);
            if (++ms2 > 100) break;
        }
        printf("SCENARIO_B dead-thread flag=0x%x ms=%d -> %s\n",
               DisplayThumbnailflag, ms2, ms2 > 100 ? "DEADLOCK(确定复现)" : "no-hang");
        DisplayThumbnailflag = 0;
    }
    return 0;
}
