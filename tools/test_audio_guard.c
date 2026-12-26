/* test_audio_guard.c —— AudioProcess 对半初始化/空指针 MP3 槽位混音防崩溃单测 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/time.h>
#define gh_byte unsigned char
#define gh_u1 unsigned char
#define gh_u2 unsigned short
#define gh_u4 uint32_t
#define SoundPlayer_blob (*(sp_blob_t *)SoundPlayer)
typedef struct { int _0_4_; int _4_4_; int _8_4_; int _32_4_; int _36_4_; int _40_4_; int _68_4_; } sp_blob_t;

static int sp_words[64];  /* SoundPlayer 数组（按字节偏移 0x00.. 访问） */
static unsigned char SoundPlayer_buf[512];
static char SoundBuffer_buf[32768];
#define SoundPlayer ((int)SoundPlayer_buf)
#define SoundBuffer ((int)SoundBuffer_buf)
static int Soundplayflag = 3;
static int errorcount = 0;

static int g_mp3_calls = 0, g_play_calls = 0;
void Mp3DecodeLoop(int c) { (void)c; g_mp3_calls++; }
void PlaySound(void *b, unsigned n) { (void)b; (void)n; g_play_calls++; }
int __aeabi_idiv(int a, int b) { return b ? a / b : 0; }
int VectorSignedToFloat(int v, unsigned m) { (void)m; return v; }

#include "../src/proprietary/hw/FUN_00026860_AudioProcess.c"

int main(void)
{
    memset(SoundPlayer_buf, 0, sizeof SoundPlayer_buf);
    int *sp = (int *)SoundPlayer_buf;
    /* 复刻 62/QEMU 崩溃现场：slot0 活跃(*sp!=0)、codec=1、+0x18=0、+0x1c=0（SoundPlay 刚写 +0x18=0） */
    sp[0] = 0x12345678; sp[1] = 1; sp[2] = 1; sp[3] = 1;
    sp[6] = 0; sp[7] = 0; sp[8] = 1000; sp[5] = 0;
    Soundplayflag = 3;
    AudioProcess();   /* 旧代码必在此读地址 0x2 SIGSEGV */
    printf("  PASS slot0 half-init MP3 (+0x18=0) AudioProcess completed without crash (play=%d)\n", g_play_calls);
    if (g_play_calls == 0) return 1;

    /* 正常 PCM 槽仍正常混音（不抛异常且推进指针） */
    short pcm[256]; for (int i = 0; i < 256; i++) pcm[i] = 100;
    sp[0] = (int)pcm; sp[1] = 0; sp[2] = 1; sp[3] = 1;
    sp[5] = 0; sp[6] = (int)pcm; sp[7] = (int)(pcm + 256); sp[8] = 0;
    AudioProcess();
    printf("  PASS normal PCM slot advanced pointer from %p to %p\n", (void*)pcm, (void*)sp[6]);
    return (sp[6] > (int)pcm) ? 0 : 1;
}
