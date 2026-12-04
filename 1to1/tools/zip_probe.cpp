/* zip_probe.cpp v2 —— 方向 A 最小实验（修正符号绑定与函数名）
 * 用重建 xunzip 对真实 ui_cn.zip（标准 zip）走 mui_LoadUIResource 同款调用序。
 * 判据：FindZipItem 返回 idx/unc_size；UnzipItem 返回值；缓冲是否被真实填充。
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef unsigned int DWORD;
typedef unsigned char BYTE;
typedef unsigned short WORD;
typedef char TCHAR;
typedef DWORD ZRESULT;   /* unzip.cpp:typedef DWORD ZRESULT */

/* ---- 工厂镜像符号替身（asm 标签绑到 unzip.cpp 期望的符号名）---- */
unsigned char key2[28] = {
    0x50,0x4b,0x05,0x06, 0x57,0x51,0x57,0x01,
    0x50,0x4b,0x01,0x02, 0x57,0x51,0x57,0x02,
    0x50,0x4b,0x03,0x04, 0x57,0x51,0x57,0x03, 0xE5,0,0,0};   /* R354 四槽对称真值表 */

/* zip_probe 补：unzip.cpp 的 extern 符号定义 */
ZRESULT lasterrorU = (ZRESULT)0;

static ZRESULT zopenerror_impl __asm__("_ZL10zopenerror") = (ZRESULT)0;
static unsigned long ucrc32_impl(unsigned long crc, const unsigned char *buf, unsigned int len) __asm__("ucrc32");
static unsigned long ucrc32_impl(unsigned long crc, const unsigned char *buf, unsigned int len) {
    unsigned long c = ~crc;
    for (unsigned int i = 0; i < len; i++) {
        c ^= buf[i];
        for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (unsigned)(-(int)(c & 1)));
    }
    return ~c;
}

#include "/data/workspace/1to1/src/upstream/xunzip/unzip.cpp"

static void hexdump(const char *tag, const unsigned char *p, int n) {
    printf("%s:", tag);
    for (int i = 0; i < n; i++) printf(" %02x", p[i]);
    printf("\n");
}

int main(int argc, char **argv) {
    const char *zipfn = (argc > 1) ? argv[1] : "ui_cn.zip";
    const char *want  = (argc > 2) ? argv[2] : "ui.cfg";

    printf("[probe] OpenZipU(%s)\n", zipfn);
    HZIP hz = OpenZipU((TCHAR*)zipfn, (const char*)0);
    if (hz == 0) { printf("[probe] FAIL OpenZipU=0 lasterror=0x%x\n", lasterrorU); return 1; }
    printf("[probe] OpenZipU OK hz=%p\n", (void*)hz);

    char ze_raw[304]; memset(ze_raw, 0, sizeof(ze_raw));
    int idx = -1;
    ZRESULT zr = FindZipItem(hz, want, true, &idx, (ZIPENTRY*)ze_raw);
    unsigned int unc = *(unsigned int*)(ze_raw + 296);
    unsigned int cmp = *(unsigned int*)(ze_raw + 292);
    printf("[probe] FindZipItem('%s') = 0x%x (ZR_OK=0)  idx=%d  unc_size@296=%u  comp_size@292=%u\n",
           want, zr, idx, unc, cmp);
    if (zr != 0) { printf("[probe] FAIL find\n"); return 2; }

    unsigned char *buf = (unsigned char*)malloc(unc + 0x10);
    printf("[probe] malloc(%u+0x10) = %p\n", unc, (void*)buf);
    memset(buf, 0xAA, unc + 0x10);

    zr = UnzipItem(hz, idx, buf, unc);
    printf("[probe] UnzipItem(idx=%d, buf, len) = 0x%x (ZR_OK=0)\n", idx, zr);

    hexdump("[probe] buf[0..31]", buf, 32);
    unsigned nz = 0; for (unsigned i = 0; i < unc && i < 65536; i++) if (buf[i] != 0xAA) nz++;
    printf("[probe] buf 非 0xAA 字节数（前 64K 内）= %u / %u\n", nz, (unc < 65536) ? unc : 65536u);
    printf("[probe] VERDICT: %s\n", (zr == 0 && nz > 0) ? "PASS（填充成功）"
            : (zr == 0 ? "FAIL（假成功：返回 OK 但缓冲未写）" : "FAIL（UnzipItem 报错）"));
    free(buf);
    CloseZipU(hz);
    return 0;
}
