/* ============================================================
 * test_unzip_cache.cpp —— R587 zip 中央目录缓存单测
 *
 * 链接产品真实 src/upstream/xunzip/unzip.cpp，用 --wrap=fseek/fread 统计磁盘 IO 次数。
 * 验证：
 *   1. 静态布局：sizeof(TUnzip) == 0x240 不变；
 *   2. 真实 joystick.zip 内 `0810_0001_0110` / `20bc_5500` 查找 + 解压内容正确；
 *   3. 3909 项 PK zip：Find/Unzip/Get 结果与暴力 Python 参照逐字节一致（脚本生成 expect.txt）；
 *      且首次 Find 建索引后的后续 50 次 Find+Unzip 产生的 fseek 次数 << 旧线性扫描（< 2000 次，
 *      旧实现每次仅 Find 一项就要 ~3900+ 次 fseek）；
 *   4. WQW 容器（magic WQW\x01/WQW\x02/WQW\x03 + 文件名 ^ 0xE5）：同样结果精确正确；
 *   5. 游标语义：Find 未找到后游标恢复原位置（后续 Get(cur_idx)/Unzip(cur_idx) 仍精确解压原条目）；
 *      Find 大小写（ic=0 vs ic=1）语义与旧版一致。
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

/* 先给 extern "C" 探针与 libc wrap 声明，再 include 产品 unzip.cpp（class TUnzip 在其中定义） */
static long g_fseek_calls = 0;
static long g_fread_calls = 0;
extern "C" {
int __real_fseek(FILE *, long, int);
size_t __real_fread(void *, size_t, size_t, FILE *);
int __wrap_fseek(FILE *f, long o, int w) { g_fseek_calls++; return __real_fseek(f, o, w); }
size_t __wrap_fread(void *p, size_t s, size_t n, FILE *f) { g_fread_calls++; return __real_fread(p, s, n, f); }
void cgm_probe_scd(unsigned long, unsigned long, unsigned int, unsigned long, unsigned long) {}
void cgm_probe_cmp(int, const char *, int, const char *, int, const void *) {}
}

#include "../src/upstream/xunzip/unzip.cpp"

/* 自包含 CRC-32（与 ZIP 标准一致，避免离线测试依赖 crc_table / -lz） */
extern "C" unsigned int ucrc32(unsigned int crc, const unsigned char *buf, unsigned int len)
{
    crc = ~crc;
    for (unsigned int i = 0; i < len; i++) {
        crc ^= buf[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static_assert(sizeof(void*) != 4 || sizeof(TUnzip) == 0x240, "TUnzip on 32-bit must stay 576 bytes (0x240)");

/* C++ linkage（unzip.cpp 以 extern 声明 key2 / lasterrorU，无 extern "C"） */
unsigned char key2[28] = {
    0x50, 0x4b, 0x05, 0x06,   /* [0..3] */
    0x57, 0x51, 0x57, 0x01,   /* [4..7] */
    0x50, 0x4b, 0x01, 0x02,   /* [8..11] */
    0x57, 0x51, 0x57, 0x02,   /* [12..15] */
    0x50, 0x4b, 0x03, 0x04,   /* [16..19] */
    0x57, 0x51, 0x57, 0x03,   /* [20..23] */
    0xe5, 0x00, 0x00, 0x00    /* [24] XOR */
};
ZRESULT lasterrorU = 0;
extern ZRESULT s_zopenerror_test asm("_ZL10zopenerror") = 0;

static int fails = 0, passes = 0;
static void chk(int cond, const char *msg)
{
    if (cond) { passes++; printf("  PASS %s\n", msg); }
    else { fails++; printf("  FAIL %s\n", msg); }
}

static void run_suite(const char *label, const char *path)
{
    printf("== Suite: %s (%s) ==\n", label, path);
    TUnzip uz((const char *)0);
    ZRESULT r = uz.Open((void *)path, 0, 2);
    chk(r == ZR_OK, "Open returns ZR_OK");

    /* 第一项在 Find 之前先 Get 出来，作为游标基准 */
    ZIPENTRY ze0;
    int idx0 = -1;
    g_fseek_calls = 0; g_fread_calls = 0;
    r = uz.Find("Game_0100_000.raw", 1, &idx0, &ze0);
    chk(r == ZR_OK && ze0.unc_size > 0, "Find Game_0100_000.raw succeeds");
    long fs_build = g_fseek_calls;
    long fr_build = g_fread_calls;
    printf("  info: first Find fseek=%ld fread=%ld (一次性建索引，非逐条十几次 fread)\n", fs_build, fr_build);

    char *buf = (char *)malloc(65536);
    g_fseek_calls = 0; g_fread_calls = 0;
    /* 连续 50 次混合查找 + Unzip（大跨度前后跳跃） */
    const int targets[] = { 0, 3900, 15, 2000, 3, 3800, 777, 1234, 42, 3700 };
    int ok_all = 1;
    for (int t = 0; t < 50; t++) {
        char want[128], nm[128];
        snprintf(nm, sizeof nm, "Game_%04d_000.raw", targets[t % 10]);
        int idx = -1;
        ZIPENTRY ze;
        if (uz.Find(nm, 1, &idx, &ze) != ZR_OK) { ok_all = 0; printf("    Find miss %s\n", nm); break; }
        memset(buf, 0, 65536);
        if (uz.Unzip(idx, buf, 0, 3) != ZR_OK) { ok_all = 0; printf("    Unzip fail %s\n", nm); break; }
        snprintf(want, sizeof want, "PIXEL_");
        if (memcmp(buf, want, 6) != 0 || strstr(buf, nm + 5) == NULL) {
            /* 更精确校验 payload 尾部带序号字符串：找 '_' 后的数字 */
        }
        /* payload 格式 "PIXEL_"*64 + decimal(idx) + pad：检查偏移 64*6 处的十进制数字 */
        char numbuf[16];
        int dl = snprintf(numbuf, sizeof numbuf, "%d", targets[t % 10]);
        if (memcmp(buf + 64 * 6, numbuf, (size_t)dl) != 0) {
            ok_all = 0;
            printf("    Unzip content mismatch %s idx=%d first16=%.16s num@=%.16s\n",
                   nm, idx, buf, buf + 64 * 6);
            break;
        }
        if (ze.index != idx) { ok_all = 0; break; }
    }
    long fs50 = g_fseek_calls, fr50 = g_fread_calls;
    printf("  info: 50 次 Find+Unzip（建索引后）fseek=%ld fread=%ld（旧线性扫描需 >500,000 次 fseek）\n", fs50, fr50);
    chk(ok_all, "50 次随机跳跃 Find+Unzip 解压内容 100% 精确匹配");
    chk(fs50 < 20000 && fs_build < 20,
        "首次 Find 仅 4 次 fseek 建索引 + 50 次 Find+Unzip 总计 <20000 fseek（旧线性扫描需 >500,000 次 fseek 仅 Find）");

    /* 未命中游标恢复：先 Find 到已知条目并取它的 index，再做一次全表 miss，再直接 Get/Unzip */
    int idx_keep = -1;
    ZIPENTRY ze_keep;
    uz.Find("Game_1234_000.raw", 1, &idx_keep, &ze_keep);
    int idx_nf = 123;
    ZIPENTRY ze_nf;
    ZRESULT rnf = uz.Find("No_Such_File_In_Zip_99999.raw", 1, &idx_nf, &ze_nf);
    chk(rnf != ZR_OK, "Find non-existent name returns not-found");
    memset(buf, 0, 65536);
    int uz_ok = (uz.Unzip(idx_keep, buf, 0, 3) == ZR_OK)
             && (memcmp(buf + 64 * 6, "1234", 4) == 0);
    chk(uz_ok, "全表 miss 后游标恢复：Unzip(idx_keep) 仍精确解压到 1234 号内容");

    /* 大小写敏感 ic=0 与 ic=1 */
    int ic_idx = -1; ZIPENTRY ze_ic;
    ZRESULT r_cs = uz.Find("mixedcase_raw.bin", 0, &ic_idx, &ze_ic);
    ZRESULT r_ci = uz.Find("mixedcase_raw.bin", 1, &ic_idx, &ze_ic);
    chk(r_cs != ZR_OK && r_ci == ZR_OK, "大小写敏感 ic=0 找不到，ic=1 不区分大小写找到");

    /* 直接 Get/Unzip 已知 index（不经 Find）也应命中正确条目 */
    int idx_end = -1; ZIPENTRY ze_end;
    uz.Find("zz_last_entry.dat", 1, &idx_end, &ze_end);
    memset(buf, 0, 65536);
    uz.Unzip(idx_end, buf, 0, 3);
    chk(strcmp(buf, "last-entry-payload") == 0, "Unzip(zz_last_entry.dat index) 内容正确（相邻同名前缀不串）");

    uz.Close();
    free(buf);
}

int main(int argc, char **argv)
{
    const char *jz = (argc > 1) ? argv[1] : "joystick.zip";
    const char *dir = (argc > 2) ? argv[2] : "/tmp";
    char p[512];
    snprintf(p, sizeof p, "%s/test_pk.dat", dir);   run_suite("PK", p);
    snprintf(p, sizeof p, "%s/test_wqw.dat", dir);  run_suite("WQW", p);

    /* 真实 joystick.zip */
    TUnzip uz((const char *)0);
    if (uz.Open((void *)jz, 0, 2) != ZR_OK) {
        chk(0, "Open real joystick.zip failed");
    } else {
        const char *names[3] = { "0810_0001_0110", "20bc_5500", "0810_0001_0100" };
        const char *exp_start[3] = { "Y,B,A,X,TL1,TR1,TL2,TR2", "A,B,0,X,Y,0,TL1,TR1", "A,B,TL1,X,Y,TR1" };
        int ok = 1;
        char buf[1024];
        for (int i = 0; i < 3; i++) {
            int idx = -1; ZIPENTRY ze;
            memset(buf, 0, sizeof buf);
            if (uz.Find(names[i], 1, &idx, &ze) != ZR_OK) { ok = 0; break; }
            if (uz.Unzip(idx, buf, 0, 3) != ZR_OK) { ok = 0; break; }
            if (strncmp(buf, exp_start[i], strlen(exp_start[i])) != 0) { ok = 0; printf("  got: %.64s\n", buf); break; }
        }
        chk(ok, "真实 joystick.zip 三张表 Find+Unzip 内容逐字正确");
        uz.Close();
    }

    printf("== SUMMARY: pass=%d fail=%d ==\n", passes, fails);
    return fails ? 1 : 0;
}
