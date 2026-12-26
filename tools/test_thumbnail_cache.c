/* test_thumbnail_cache.c —— R587 缩略图像素缓存 + 精确负缓存单测（-no-pie 使 32 位强转安全） */
#include "ghidra_compat.h"
#include "globals.h"
#define main cgm_proto_main_decl
#include "proto.h"
#undef main

/* 定义所需全局（类型与 globals.h 完全一致） */
unsigned int DAT_003af280, DAT_003af27c, DAT_003af2a0, DAT_003af6b8, DAT_003af6bc, DAT_003af6c0, DAT_003af6c4;
gh_u4 * DAT_003af28c;
void * DAT_003af29c;
unsigned char file_info_list;
unsigned char root_path[256];

static int g_open_calls = 0, g_find_calls = 0, g_unzip_calls = 0;
static unsigned char s_hz_obj[16];

gh_u4 * OpenZipU(void *path, unsigned int a, unsigned int b)
{ (void)path; (void)a; (void)b; g_open_calls++; return (gh_u4 *)s_hz_obj; }
gh_u4 FindZipItemA(gh_u4 *hz, char *name, unsigned char ic, int *idx, void *ze_out)
{
    (void)hz; (void)ic;
    g_find_calls++;
    int fidx = 0;
    if (sscanf(name, "Game_%d_", &fidx) != 1) return 0x500;
    if (strstr(name, "_000.raw") == NULL) return 0x500;   /* 模拟 62号：_001.raw 均不存在 */
    if (fidx >= 10) return 0x500;                         /* fidx>=10 连 _000.raw 也不存在 */
    *idx = 100 + fidx;
    /* ILP32 ZIPENTRY unc_size@296（本测试编译带 -D_FILE_OFFSET_BITS=32；x86_64 也只用 ze_t 的 _296_4_） */
    ze_t *ze = (ze_t *)ze_out;
    ze->_296_4_ = DAT_003af6c0 * DAT_003af6c4 * 2u;
    return 0;
}
unsigned int UnzipItem(unsigned int *hz, int idx, void *dst, unsigned int l, unsigned int f)
{
    (void)hz; (void)l; (void)f;
    g_unzip_calls++;
    unsigned int fidx = (unsigned int)(idx - 100);
    unsigned int count = DAT_003af6c0 * DAT_003af6c4;
    unsigned short *p = (unsigned short *)dst;
    for (unsigned int i = 0; i < count; i++) p[i] = (unsigned short)(0x5000u + fidx);
    return 0;
}
unsigned int CloseZipU(unsigned int *hz) { (void)hz; return 0; }

void mui_extract_basepath(char *out, char *info, int cap) { (void)info; (void)cap; strcpy(out, "003"); }
void mui_extract_basename(char *out, char *info, int cap)
{
    (void)cap;
    char *base = (char *)&file_info_list;
    int fidx = (int)(info - base) / 0x404;
    snprintf(out, 128, "Game_%04d", fidx);
}
void mui_blockcopy(int *dst_blk, int *src_blk)
{
    int w = src_blk[3] - src_blk[1], h = src_blk[4] - src_blk[2];
    for (int r = 0; r < h; r++)
        memcpy((void *)(*dst_blk + dst_blk[5] * (dst_blk[2] + r) + dst_blk[1] * 2),
               (void *)(*src_blk + src_blk[5] * (src_blk[2] + r) + src_blk[1] * 2),
               (size_t)(w * 2));
}
void RARCH_LOG(char *f, ...) { (void)f; }
void cgm_probe_io(int tag, unsigned a, unsigned b) { (void)tag; (void)a; (void)b; }

#include "../src/proprietary/mui/FUN_00014f84_mui_DisplayThumbnail.c"

static unsigned short thumb_px(unsigned short *screen)
{
    return screen[DAT_003af6bc * DAT_003af2a0 + DAT_003af6b8];
}

int main(void)
{
    int fails = 0, passes = 0;
#define CHK(c, m) do { if (c) { passes++; printf("  PASS %s\n", m); } else { fails++; printf("  FAIL %s\n", m); } } while (0)

    DAT_003af6c0 = 16; DAT_003af6c4 = 8;
    DAT_003af6b8 = 2; DAT_003af6bc = 3;
    DAT_003af2a0 = 64;
    static unsigned short screen[64 * 64];
    static gh_u4 menu_buf[32 + 64 * 32];
    /* menu.raw 首字段 *DAT_003af28c = 像素数据偏移（64），像素内容填 0x1111 */
    for (int i = 0; i < 32 + 64 * 32; i++) menu_buf[i] = 0x11111111u;
    menu_buf[0] = 16;   /* 字节偏移 16，使 thumb_px 命中 0x1111 */
    DAT_003af29c = screen;
    DAT_003af28c = menu_buf;
    /* 预先把 menu.raw 对应区填 0x1111 以便与 _000 像素区分 */

    memset(screen, 0xAA, sizeof screen);
    DAT_003af27c = 3; DAT_003af280 = 0;
    mui_DisplayThumbnail();
    CHK(g_open_calls == 1 && thumb_px(screen) == 0x5003u && DAT_003af280 == 1,
        "T1 seq=0 首拍 _000 命中：贴 _000 像素且 DAT_003af280->1，开包 1 次");

    int o0 = g_open_calls;
    mui_DisplayThumbnail();   /* DAT_003af280=1 -> _001 miss -> 回退 seq=0 */
    CHK(g_open_calls == o0 + 1 && thumb_px(screen) == 0x5003u && DAT_003af280 == 1,
        "T2 第二拍 _001 miss：仅开包 1 次回退贴 _000 像素（不被 menu.raw 盖掉），计数回 1");

    o0 = g_open_calls; int f0 = g_find_calls;
    for (int i = 0; i < 20; i++) mui_DisplayThumbnail();
    CHK(g_open_calls == o0 && g_find_calls == f0 && thumb_px(screen) == 0x5003u,
        "T3 后续 20 拍同目标：0 次开包、0 次 Find（像素缓存命中）");

    /* T4 无缩略图目标（fidx=15，_000 也不存在） */
    memset(screen, 0xBB, sizeof screen);
    DAT_003af27c = 15; DAT_003af280 = 0;
    mui_DisplayThumbnail();
    CHK(thumb_px(screen) == 0x1111u, "T4 fidx=15 seq=0 miss 贴 menu.raw 像素");
    /* seq=1 尚未被查询过 ⇒ 第一次查到它允许 1 次开包学习（同包内回退 seq=0 不二次开包）；
     * 一旦 seq 0 与 1 都进负缓存，后续任意交替必须 0 次开包、0 次 Find。 */
    o0 = g_open_calls;
    DAT_003af280 = 1; mui_DisplayThumbnail();   /* 学习 seq=1 不存在 */
    int o1 = g_open_calls;
    CHK(o1 == o0 + 1, "T4 seq=1 首次查询：仅 1 次开包即学会（seq 1 与回退 seq 0 同包内查，开包不重复）");
    for (int i = 0; i < 20; i++) { DAT_003af280 = (unsigned)i % 2; mui_DisplayThumbnail(); }
    CHK(g_open_calls == o1, "T4 学会 seq 0/1 均缺失后 20 拍交替：0 次开包");

    /* T5 切回原 file_idx（fidx=3 的 seq 1 负缓存也仍然保留！） */
    DAT_003af27c = 3; DAT_003af280 = 0;
    mui_DisplayThumbnail();
    CHK(g_open_calls == o1 && thumb_px(screen) == 0x5003u,
        "T5 切回原 fidx=3 命中像素缓存恢复 _000 像素，仍 0 次开包");

    printf("== SUMMARY: pass=%d fail=%d ==\n", passes, fails);
    return fails ? 1 : 0;
}
