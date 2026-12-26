/* test_audio_guard.c —— AudioProcess 对半初始化/空指针 MP3 槽位混音防崩溃单测（x86_64 + ARM32） */
#include <stdint.h>
#include <stdio.h>
#include <stdarg.h>
#include <string.h>
#include <sys/mman.h>

#include "ghidra_compat.h"
#include "globals.h"
#define main cgm_proto_main_decl
#include "proto.h"
#undef main

/* AudioProcess 内部把 SoundBuffer 末端硬编码为 0x3cf66c（0x3ceaf0+2940），故映射固定页 */
#define SOUND_BUF_FIXED_ADDR 0x3ceaf0u
#define SoundBuffer ((unsigned char *)SOUND_BUF_FIXED_ADDR)

unsigned char SoundPlayer[72];
unsigned int Soundplayflag = 3;
unsigned int errorcount = 0;

static int g_mp3_calls = 0, g_play_calls = 0;
gh_u4 Mp3DecodeLoop(int c) { (void)c; g_mp3_calls++; return 0; }
void PlaySound(void *b, unsigned n) { (void)b; (void)n; g_play_calls++; }
gh_uint __aeabi_idiv(gh_uint a, gh_uint b) { return b ? a / b : 0; }
void RARCH_LOG(char *fmt, ...) { (void)fmt; }

#include "../src/proprietary/hw/FUN_00026860_AudioProcess.c"

__attribute__((noinline)) static void audio_run(void)
{
#if defined(__x86_64__)
    /* AudioProcess 反编译含 (int)指针截断（ARM32 原生无问题），x86_64 切到 32 位地址空间栈执行 */
    static unsigned char *stk_top;
    if (!stk_top) {
        void *m = mmap((void *)0x10000000u, 0x100000, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
        stk_top = (unsigned char *)m + 0xff000u;
    }
    unsigned long old_rsp, new_rsp = (unsigned long)(uintptr_t)stk_top;
    __asm__ volatile(
        "mov %%rsp, %0\n\t"
        "mov %1, %%rsp\n\t"
        "call AudioProcess\n\t"
        "mov %0, %%rsp\n"
        : "=&r"(old_rsp) : "r"(new_rsp)
        : "rax", "rcx", "rdx", "rsi", "rdi", "r8", "r9", "r10", "r11", "memory", "cc");
#else
    AudioProcess();
#endif
}

int main(void)
{
    void *m = mmap((void *)0x3ce000u, 0x2000, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
    if (m == MAP_FAILED) { perror("mmap"); return 2; }

    memset(SoundPlayer, 0, sizeof SoundPlayer);
    int *sp = (int *)(void *)SoundPlayer;
    /* 复刻 QEMU ambig 趟崩溃现场：slot0 活跃、codec=1、+0x18=0、+0x1c=0（SoundPlay 刚写 +0x18=0） */
    sp[0] = 0x12345678; sp[1] = 1; sp[2] = 1; sp[3] = 1;
    sp[6] = 0; sp[7] = 0; sp[8] = 0;
    audio_run();   /* 无保护时在此读地址 0x2 SIGSEGV */
    printf("  PASS slot0 half-init MP3 (+0x18=0) AudioProcess completed (play=%d)\n", g_play_calls);
    if (g_play_calls == 0) return 1;

    /* 正常 PCM 槽仍正常混音并推进当前采样指针 */
    static short pcm[256];
    for (int i = 0; i < 256; i++) pcm[i] = 100;
    sp[0] = (int)(uintptr_t)pcm; sp[1] = 0; sp[2] = 1; sp[3] = 0;
    static short pcm_hi[256];
    (void)pcm_hi;
    /* pcm 静态数组在 0x420000 段（32 位可表示），低栈内指针强转不截断 */
    sp[4] = 44100; sp[5] = 0; sp[6] = (int)(uintptr_t)pcm; sp[7] = (int)(uintptr_t)(pcm + 256); sp[8] = 0;
    audio_run();
    printf("  PASS normal PCM slot advanced pointer: %p -> %p\n", (void *)pcm, (void *)(uintptr_t)sp[6]);
    return ((intptr_t)sp[6] > (intptr_t)pcm) ? 0 : 1;
}
