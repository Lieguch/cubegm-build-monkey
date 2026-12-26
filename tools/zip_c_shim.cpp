/* zip_c_shim.cpp —— 离线测试用 C 包装：转发到产品真实 TUnzip（unzip.cpp）。
 * 注意：产品 ZIPENTRY 为 ILP32 304B 布局（unc_size 在偏移 296）。在 LP64 x86_64 上
 * TUnzip 的 ZIPENTRY 因 long=8 变为 312B（unc_size@300），因此这里显式把结果转换为
 * 与 ARM32 产品**逐字节相同**的 304B 缓冲布局，保证 evdev_gamepad.c 的偏移 296 读取在
 * 两种宿主机上都测到真实语义。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

static long g_shim_fseek_calls = 0;
static long g_shim_fread_calls = 0;
extern "C" long test_zip_fseek_calls(void) { return g_shim_fseek_calls; }
extern "C" long test_zip_fread_calls(void) { return g_shim_fread_calls; }
extern "C" void test_zip_reset_io_counters(void) { g_shim_fseek_calls = 0; g_shim_fread_calls = 0; }

extern "C" {
int __real_fseek(FILE *, long, int);
size_t __real_fread(void *, size_t, size_t, FILE *);
int __wrap_fseek(FILE *f, long o, int w) { g_shim_fseek_calls++; return __real_fseek(f, o, w); }
size_t __wrap_fread(void *p, size_t s, size_t n, FILE *f) { g_shim_fread_calls++; return __real_fread(p, s, n, f); }
void cgm_probe_scd(unsigned long, unsigned long, unsigned int, unsigned long, unsigned long) {}
void cgm_probe_cmp(int, const char *, int, const char *, int, const void *) {}
}

#include "../src/upstream/xunzip/unzip.cpp"

/* 自包含 CRC-32（多项式 0xEDB88320，与 ZIP/zlib 一致；不依赖 factory_image 的 crc_table 或 -lz） */
extern "C" unsigned int ucrc32(unsigned int crc, const unsigned char *buf, unsigned int len)
{
    crc = ~crc;
    for (unsigned int i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

unsigned char key2[28] = {
    0x50, 0x4b, 0x05, 0x06, 0x57, 0x51, 0x57, 0x01,
    0x50, 0x4b, 0x01, 0x02, 0x57, 0x51, 0x57, 0x02,
    0x50, 0x4b, 0x03, 0x04, 0x57, 0x51, 0x57, 0x03,
    0xe5, 0x00, 0x00, 0x00
};
ZRESULT lasterrorU = 0;
extern ZRESULT s_zopenerror_test asm("_ZL10zopenerror") = 0;

extern "C" {
void *OpenZipU(void *z, unsigned int len, unsigned int flags)
{
    TUnzip *t = new TUnzip((const char *)0);
    if (t->Open(z, len, 2) != ZR_OK) { delete t; return NULL; }
    void **hz = (void **)malloc(sizeof(void *) * 2);
    if (!hz) { t->Close(); delete t; return NULL; }
    hz[0] = (void *)1; hz[1] = t;
    return hz;
}
unsigned int FindZipItemA(void **hz, char *name, unsigned char ic, int *index, void *ze_out)
{
    if (!hz || hz[0] != (void *)1) return 0x10000;
    TUnzip *t = (TUnzip *)hz[1];
    ZIPENTRY ze;
    memset(&ze, 0, sizeof ze);
    ZRESULT r = t->Find(name, ic, index, &ze);
    if (r == ZR_OK && ze_out) {
        /* 按产品 ILP32 304B 布局写：name@4 (TCHAR[256])，comp_size@292，unc_size@296，crc@300 */
        unsigned char *o = (unsigned char *)ze_out;
        memset(o, 0, 304);
        int ii = (int)ze.index; memcpy(o + 0, &ii, 4);
        strncpy((char *)(o + 4), ze.name, 255);
        unsigned int csz = (unsigned int)ze.comp_size; memcpy(o + 292, &csz, 4);
        unsigned int usz = (unsigned int)ze.unc_size;  memcpy(o + 296, &usz, 4);
        unsigned int crc = (unsigned int)ze.crc;       memcpy(o + 300, &crc, 4);
    }
    return (unsigned int)r;
}
unsigned int UnzipItem(void **hz, int index, void *dst, unsigned int len, unsigned int flags)
{
    if (!hz || hz[0] != (void *)1) return 0x10000;
    TUnzip *t = (TUnzip *)hz[1];
    return (unsigned int)t->Unzip(index, dst, len, flags);
}
unsigned int CloseZipU(void **hz)
{
    if (!hz || hz[0] != (void *)1) return 0x10000;
    TUnzip *t = (TUnzip *)hz[1];
    t->Close(); delete t; free(hz);
    return 0;
}
}
