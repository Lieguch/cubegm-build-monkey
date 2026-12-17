/* ============================================================
 * sram_persist.c —— 目的 2 升级①：SRAM / 记忆卡 / RTC 电池存档（默认不编入 1:1 主链）
 *
 * ── 用户要求（2026-10-22）────────────────────────────────────
 * 「SRAM 需要支持所有"支持无电池存档"或者"记忆卡存档"的游戏，也要支持部分游戏
 *   存档需要电池维持的特殊案例（也是用 SRAM 解决）。」
 * ⇒ 口径落成三条：
 *   ① **不按游戏白名单**：凡 core 报 size>0 就存/读；size==0 静默跳过（＝该 ROM 无存档）
 *   ② **两条通道**：SAVE_RAM(id=0) → `.srm`（PS1 记忆卡也走这条，通常 128KiB）；
 *                   RTC(id=1)      → `.rtc`（"需电池维持时钟"的特殊案例）
 *   ③ **及时落盘**：退出时必写之外，运行中每 ~5s 比对内容指纹，脏才写
 *      —— 真机 SD 直接断电是常态，"只在退出写"等于丢档
 *
 * ── libretro 机制（已核实，非印象）────────────────────────────
 * · `void *retro_get_memory_data(unsigned id)` / `size_t retro_get_memory_size(unsigned id)`
 * · **没有 retro_set_memory**：载入＝frontend 直接 fread 进 get_memory_data 返回的**可写视图**
 * · id: 0=SAVE_RAM  1=RTC  2=SYSTEM_RAM  3=VIDEO_RAM
 * · ★ R251 实测：`get_memory_size` 在 `retro_load_game` **之前恒为 0** ⇒ 必须 load 之后再调
 *
 * ── 与 1:1 的张力 ───────────────────────────────────────────
 * 属"有意偏离"。默认不编入；合入点见 report/L4-evdev-sram-design.md §8.4（各 1 行 ifdef）。
 * ============================================================ */
#include "cgm_upgrade.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <unistd.h>
#include <time.h>
#include <sys/stat.h>

#define RETRO_MEMORY_SAVE_RAM 0u
#define RETRO_MEMORY_RTC      1u

typedef void  *(*get_mem_data_t)(unsigned);
typedef size_t (*get_mem_size_t)(unsigned);

typedef struct {
    unsigned      id;
    const char   *ext;
    const char   *tag;
    size_t        size;
    unsigned char *ptr;
    unsigned long last_sum;
    int           has_sum;
} cgm_channel;

static cgm_channel g_chan[2] = {
    { RETRO_MEMORY_SAVE_RAM, ".srm", "SAVE_RAM", 0, NULL, 0, 0 },
    { RETRO_MEMORY_RTC,      ".rtc", "RTC",      0, NULL, 0, 0 },
};

static void       *g_core;
static get_mem_data_t g_gd;
static get_mem_size_t g_gs;
static time_t      g_last_poll;
static char        g_base[512];   /* 当前存档 base（不含扩展名）*/
/* ★ R557（审计 A2）：SRAM 延迟建立状态机。旧版 g_pending_load **从未被置 1**
 *   （cgm_sram_load_base 不写它）⇒ R256"每帧补读"路径是死桩。
 *   现在它由 cgm_sram_load() 在「ptr 已映射但 core 自报 size==0」时真实置位，
 *   cgm_sram_poll() 每次 refresh 查 size，size>0 后补读一次（幂等）。
 *   这覆盖 MD core 全零检测期：LoadDefaultState 当场已用 .srm 文件长度兜底读回
 *   （R331，真机 35 轮验证），size>0 后再按真实 size 重读一遍 —— 双保险。 */
static int         g_pending_load;

/* 全量 FNV-1a 指纹（R557 审计 A6：旧版只采样 256 点，n>256 时步长=n/256，
 *  两采样点之间单字节改动有概率漏检 ⇒ 改全量。128KiB×每 5s 的成本可忽略）。 */
static unsigned long cgm_sum(const unsigned char *p, size_t n)
{
    unsigned long s = 2166136261UL;
    size_t i;
    if (p == NULL || n == 0) return 0;
    for (i = 0; i < n; i++) s = (s ^ p[i]) * 16777619UL;
    return s;
}

static void cgm_refresh(void)
{
    int c;
    for (c = 0; c < 2; c++) {
        g_chan[c].size = 0;
        g_chan[c].ptr  = NULL;
        if (g_gs == NULL || g_gd == NULL) continue;
        /* ★ R333：ptr **独立于 size** 获取——MD core 的 retro_get_memory_data(id)
         *   无条件返回非空指针（反汇编 0xaabbc：SRAM 区 +0x110000+0x200，与 size 无关），
         *   而 get_memory_size 做「全零检测」全零返回 0。旧逻辑把 ptr 绑在 size>0 之后
         *   ⇒ SRAM 全零期 ptr==NULL ⇒ load 的文件长度兜底（R331）拿不到目标地址，
         *   .srm 永远读不进来 ⇒ 「游戏内记忆无效」的真正断点。 */
        g_chan[c].ptr = (unsigned char *)g_gd(g_chan[c].id);
        g_chan[c].size = g_gs(g_chan[c].id);
        if (g_chan[c].ptr == NULL) g_chan[c].size = 0;
    }
}

int cgm_sram_bind(void *core_handle)
{
    if (core_handle == NULL) return -1;
    if (core_handle == g_core && g_gd != NULL && g_gs != NULL) return 0;  /* 已绑定同句柄 */
    g_core = core_handle;
    g_gd = (get_mem_data_t)dlsym(core_handle, "retro_get_memory_data");
    g_gs = (get_mem_size_t)dlsym(core_handle, "retro_get_memory_size");
    if (g_gd == NULL || g_gs == NULL) {
        g_gd = NULL; g_gs = NULL;
        return -1;
    }
    cgm_refresh();
    g_last_poll = 0;
    return 0;
}

/* ★★★ R333（2026-11-30 第 25 轮 SIGSEGV 根因）：缺 core 卸载钩子。
 *   真机 25 轮铁证：crash pc=0xb3101af4（= retro_get_memory_size 地址，trace dlsym 记录）
 *   lr=0x005d5a30（= cgm_refresh+80）。即 libemu_md.so 被 dlclose 后（54112ms），
 *   cgm_refresh 仍调 g_gs/g_gd（55083ms，相隔 971ms）⇒ 野指针 ⇒ SIGSEGV。
 *   必须在 dlclose 之前清 g_gd/g_gs，否则下次 poll/KS 周期就崩。 */
void cgm_sram_unbind(void)
{
    g_core = NULL;
    g_gd = NULL;
    g_gs = NULL;
    g_chan[0].size = 0; g_chan[0].ptr = NULL;
    g_chan[1].size = 0; g_chan[1].ptr = NULL;
    g_pending_load = 0;
    g_last_poll = 0;
}

/* ★ R334：调用前确保存档文件父目录存在（原厂 .sav 走 saves/%03d/ 数字目录，
 *   但真机从没人 mkdir 过该数字目录 ⇒ fopen 恒失败 ⇒ SRAM/state 全部写不进）。
 *   原厂 mkdir 先例用 0x1ed = 0755 权限（见 SaveKeyMappingConfigFile / mui_save_state）。 */
static void cgm_ensure_dir(const char *path)
{
    char d[512];
    char *slash;
    size_t n = strlen(path);
    if (n >= sizeof d) return;
    memcpy(d, path, n + 1);
    slash = strrchr(d, '/');
    if (slash == NULL) return;
    *slash = '\0';
    if (d[0]) mkdir(d, 0755);
}

void *cgm_sram_ptr(int idx)
{
    if (idx < 0 || idx > 1) return NULL;
    return g_chan[idx].ptr;
}

size_t cgm_sram_size(int idx)
{
    if (idx < 0 || idx > 1) return 0;
    if (g_chan[idx].size == 0) cgm_refresh();   /* 延迟建立：0 时再查一次 */
    return g_chan[idx].size;
}

void cgm_sram_report(void)
{
    int c;
    cgm_refresh();
    for (c = 0; c < 2; c++)
        RARCH_LOG("[sram] %-8s id=%u size=%zu ptr=%p\n",
               g_chan[c].tag, g_chan[c].id, g_chan[c].size, (void *)g_chan[c].ptr);
}

int cgm_sram_load(const char *base)
{
    int c, got = 0;
    char path[512];
    if (base == NULL) return -1;
    cgm_refresh();
    /* ★ R331：MD core 的 retro_get_memory_size(0) 做「SRAM 全零检测」（反汇编
     *   0xaaaf4：扫描整个缓冲，全零 ⇒ 返回 0）。游戏启动清 SRAM ⇒ size==0
     *   是常态，R256 的「延迟建立」解释作废。ptr!=NULL（视图已映射）时用
     *   .srm 文件长度做读回长度（cap 64KB = MD SRAM 硬上限），把档在
     *   「游戏首帧检测 SRAM 之前」读回。 */
    for (c = 0; c < 2; c++) {
        FILE *f;
        size_t n, use;
        long flen;
        if (g_chan[c].ptr == NULL) continue;
        snprintf(path, sizeof path, "%s%s", base, g_chan[c].ext);
        cgm_ensure_dir(path);   /* R334：确保 saves/%03d 数字目录存在 */
        f = fopen(path, "rb");
        if (f == NULL) continue;
        fseek(f, 0, SEEK_END);
        flen = ftell(f);
        fseek(f, 0, SEEK_SET);
        use = (g_chan[c].size > 0)
            ? g_chan[c].size
            : (size_t)(flen > 65536 ? 65536 : (flen > 0 ? flen : 0));
        if (use == 0) { fclose(f); continue; }
        n = fread(g_chan[c].ptr, 1, use, f);
        fclose(f);
        if (n == use) {
            got++;
            /* ★ R557 A2：先判 core 自报 size（下面立即会被 use 覆盖）。
             *   core 报 0（MD 全零检测期）⇒ 登记延迟补读，poll 线 size>0 后重读。 */
            if (g_chan[c].size == 0) g_pending_load = 1;
            g_chan[c].size = use;   /* 记录实际视图大小，供后续 flush 使用 */
            g_chan[c].last_sum = cgm_sum(g_chan[c].ptr, use);  /* 读回后记指纹，避免 poll 立即回写 */
            g_chan[c].has_sum = 1;
            RARCH_LOG("[sram] load %s <- %s (%zu B)\n", (char*)g_chan[c].tag, path, n);
        } else {
            RARCH_LOG("[sram] load %s 短读 %zu/%zu\n", (char*)g_chan[c].tag, n, use);
        }
    }
    return got;
}

int cgm_sram_flush(const char *base)
{
    int c, wrote = 0;
    char path[512];
    if (base == NULL) return -1;
    /* ★★ R255 根因：md core 的 SRAM 是**延迟建立**的 —— retro_load_game 返回后立刻查
     *   get_memory_size 仍是 0，稍后才变 16384（实测）。所以每次操作前必须重查，
     *   绝不能沿用 bind 时缓存的 size（那会是 0 ⇒ 永远不落盘）。 */
    cgm_refresh();
    /* ★ R330：每次 flush 先报 size 快照——第 23 轮「退出游戏无 wb」时 size 状态
     *   不可见（size==0 静默 continue），无法区分「游戏没存档」vs「退出时 size 归零丢档」。 */
    RARCH_LOG("[sram] flush enter base=%s size0=%zu size1=%zu\n",
              base, g_chan[0].size, g_chan[1].size);
    for (c = 0; c < 2; c++) {
        FILE *f;
        size_t n;
        int fd;
        if (g_chan[c].size == 0 || g_chan[c].ptr == NULL) continue;
        snprintf(path, sizeof path, "%s%s", base, g_chan[c].ext);
        cgm_ensure_dir(path);   /* R334：确保 saves/%03d 数字目录存在 */
        f = fopen(path, "wb");
        if (f == NULL) {
            RARCH_LOG("[sram] flush %s FAIL fopen %s\n", (char*)g_chan[c].tag, path);
            continue;
        }
        n = fwrite(g_chan[c].ptr, 1, g_chan[c].size, f);
        fflush(f);
        fd = fileno(f);
        if (fd >= 0) fsync(fd);                 /* 真机断电场景：必须 fsync */
        fclose(f);
        if (n == g_chan[c].size) {
            wrote++;
            g_chan[c].last_sum = cgm_sum(g_chan[c].ptr, g_chan[c].size);
            g_chan[c].has_sum  = 1;
            RARCH_LOG("[sram] flush %s -> %s (%zu B)\n", (char*)g_chan[c].tag, path, n);
        }
    }
    return wrote;
}

int cgm_sram_poll(const char *base)
{
    int c, dirty = 0;
    time_t now;
    if (base == NULL) return 0;
    /* ★ R256/R557：SRAM 延迟建立——只要还有 pending load 就每帧 refresh 查 size，size>0 立即补读 .srm。
     *   · cgm_refresh 只是 4 次缓存函数指针间接调用（非 dlsym），每帧成本可忽略；
     *   · 不设壁钟超时：qemu 下 guest 时间远慢于 wall clock，3s 壁钟窗口会在 SRAM 建立前就过期
     *     （正是 R256 首次验证 .srm 读回 O_RDONLY 一直没出现的原因）。
     *   · pending 由 cgm_sram_load() 在「core 自报 size==0 但 .srm 已读回」时置位（R557 A2
     *     把这个曾经的死桩接上）；cgm_sram_unbind() 清零。 */
    if (g_pending_load) {
        cgm_refresh();
        if (g_chan[0].size > 0 || g_chan[1].size > 0) {
            g_pending_load = 0;
            (void)cgm_sram_load(base);                           /* 内部会 refresh + 记指纹 */
        }
    }
    now = time(NULL);
    if (g_last_poll != 0 && (now - g_last_poll) < 5) return 0;   /* ~5s 节流（只节流脏检查+写） */
    g_last_poll = now;
    cgm_refresh();                                               /* size 可能刚变（延迟建立） */
    for (c = 0; c < 2; c++) {
        unsigned long s;
        if (g_chan[c].size == 0 || g_chan[c].ptr == NULL) continue;
        s = cgm_sum(g_chan[c].ptr, g_chan[c].size);
        if (!g_chan[c].has_sum || s != g_chan[c].last_sum) {
            dirty = 1;
            break;
        }
    }
    if (!dirty) return 0;
    (void)cgm_sram_flush(base);
    return 1;
}

void cgm_sram_set_base(const char *base)
{
    if (base == NULL) { g_base[0] = 0; return; }
    strncpy(g_base, base, sizeof g_base - 1);
    g_base[sizeof g_base - 1] = 0;
}

int cgm_sram_load_base(void)  { return g_base[0] ? cgm_sram_load(g_base)  : 0; }
int cgm_sram_flush_base(void) { return g_base[0] ? cgm_sram_flush(g_base) : 0; }
int cgm_sram_poll_base(void)  { return g_base[0] ? cgm_sram_poll(g_base)  : 0; }
