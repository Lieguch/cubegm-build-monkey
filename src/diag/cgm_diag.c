/* ============================================================
 * cgm_diag.c —— 设备端诊断仪核心实现
 *
 * 铁律：本文件**只允许**通过 syscall() 与外界交互。
 *       绝不调用 open/printf/malloc/... —— 那些可能被 --wrap 重定向 ⇒ 无限递归。
 * ============================================================ */
#include "cgm_diag.h"

#include <stdarg.h>
#include <stdint.h>
#include <errno.h>
#include <signal.h>
#include <ucontext.h>
#include <sys/syscall.h>
#include <unistd.h>

#ifndef SYS_mkdirat
#define SYS_mkdirat __NR_mkdirat
#endif

/* ---------------- 极简 syscall 封装 ---------------- */
static long sc3(long n, long a, long b, long c) { return syscall(n, a, b, c); }
static long sc4(long n, long a, long b, long c, long d) { return syscall(n, a, b, c, d); }

static int  sys_open(const char *p, int fl, int mode) {
    return (int)sc4(SYS_openat, -100 /*AT_FDCWD*/, (long)p, fl, mode);
}
static int  sys_close(int fd) { return (int)sc3(SYS_close, fd, 0, 0); }
static int  sys_mkdir1(const char *p) { return (int)sc3(SYS_mkdirat, -100, (long)p, 0755); }

/* ★★★★★ R303（2026-11-02）：写盘失败必须**可见**。
 *   旧实现 `if (r <= 0) return;` 把错误**静默吞掉** ⇒ 真机第 4/7/8/11 轮
 *   「frames.snap.bin = 0 字节、却存在 25~35 条 ## snapshot 记录」无法区分
 *   「没触发」与「触发了但写失败」；trace.log 尾部"干净停住"同样不可判读。
 *   现在记录错误次数 + errno（libc 的 syscall() 失败返回 -1 并置 errno），
 *   由 5 s 周期行带出（见 cgm_do_snap）。 */
static volatile unsigned g_werr;
static volatile int      g_werr_no;
static void wraw(int fd, const void *p, unsigned n) {
    if (fd < 0) return;
    const char *c = (const char *)p;
    while (n) {
        long r = sc3(SYS_write, fd, (long)c, (long)n);
        if (r <= 0) { g_werr++; g_werr_no = errno; return; }
        c += r; n -= (unsigned)r;
    }
}
static void wstr(int fd, const char *s) { unsigned n = 0; while (s[n]) n++; wraw(fd, s, n); }

/* ---------------- 全局状态 ---------------- */
static int      g_booted;
static int      g_lvl = CGM_LVL_IO;
static int      g_logfd  = -1;
static int      g_snapfd = -1;
static int      g_framefd = -1;
static unsigned g_logbytes;
static unsigned g_rot;

/* ★★★★★ R332（2026-11-30 第 24 轮：写风暴定案）。
 *   症状：真机 2 分钟必崩重启，3 次仅 1 份 trace.log 完整、其余写坏。
 *   铁证（24 轮 trace 36172 行，tag 分布）：IO=29423 + TM usleep=5763
 *   ⇒ 每分钟 ~1.1 万次 SYS_write 小写（音频/手柄线程每 16ms 各一条）。
 *   + SD 卡 VFAT 4KB 读改写放大（WAF 4~10x，联网核实）⇒ 写放大拖垮 IO。
 *   治本：trace.log 加 64KB 用户态缓冲，攒满 56KB 才一次 SYS_write 批量落盘；
 *   syscall 次数从 ~1.1 万/分钟 → 个位数。进程崩/退出时 cgm_log_flush 强制落盘
 *   （不丢崩溃前尾部证据），由 cgm_lifecycle / on_crash / on_timer_sig 调用。 */
#define CGM_LOGBUF_SZ    (64u << 10)   /* 64 KB 用户态日志缓冲 */
#define CGM_LOGBUF_FLUSH (56u << 10)   /* 攒到此值即批量落盘（留 8KB 余量防单条溢出） */
static char         g_logbuf[CGM_LOGBUF_SZ];
static unsigned     g_logbuf_len;
static volatile int g_log_flushing;    /* 重入保护（信号处理里也可能 flush） */

/* ★ R587：多线程日志原子性修复（62号 trace 大量半行拼接如
 *   "TM usleep 1000006b8 sz=27 n=1 ret=1" 的根因：旧 cgm_log_put 无任何锁，
 *   多线程并发读写同一个 g_logbuf_len ⇒ 两条格式化好的完整行交叉拼接，污染判读）。
 *   要求：① 一条要么完整入缓冲、要么整条丢弃，绝不半行交叉；
 *         ② 信号处理器（on_crash/on_timer_sig）里绝不能死等自旋锁（信号可能打断持锁线程）
 *            ⇒ 用有界 try-lock（最多 2048 次自旋，失败整条放弃）；崩溃路径直接 best-effort
 *            把残余缓冲写 fd，绝不因锁挂死。 */
static volatile unsigned char g_log_lock;

static int log_try_lock(void)
{
    for (int i = 0; i < 2048; i++) {
        if (!__atomic_test_and_set(&g_log_lock, __ATOMIC_ACQUIRE)) return 1;
    }
    return 0;
}
static void log_unlock(void) { __atomic_clear(&g_log_lock, __ATOMIC_RELEASE); }

static void cgm_log_flush_locked(void)
{
    if (g_logfd < 0 || g_logbuf_len == 0) return;
    unsigned off = 0;
    while (off < g_logbuf_len) {
        long r = sc3(SYS_write, g_logfd, (long)(g_logbuf + off), (long)(g_logbuf_len - off));
        if (r <= 0) { g_werr++; g_werr_no = errno; break; }
        off += (unsigned)r;
    }
    g_logbytes += g_logbuf_len;
    g_logbuf_len = 0;
}

/* 把日志缓冲一次写盘（普通路径：有界 try-lock） */
static void cgm_log_flush(void)
{
    if (g_logfd < 0) return;
    if (!log_try_lock()) return;
    cgm_log_flush_locked();
    log_unlock();
}

/* 追加一条日志（原子完整追加；锁争用超时则整条丢弃，绝不拼行） */
static void cgm_log_put(const char *p, unsigned n)
{
    if (g_logfd < 0) { return; }
    if (n > CGM_LOGBUF_SZ) n = CGM_LOGBUF_SZ;
    if (!log_try_lock()) { g_werr++; return; }
    if (g_logbuf_len + n > CGM_LOGBUF_SZ) cgm_log_flush_locked();
    for (unsigned i = 0; i < n; i++) g_logbuf[g_logbuf_len++] = p[i];
    if (g_logbuf_len >= CGM_LOGBUF_FLUSH) cgm_log_flush_locked();
    log_unlock();
}

static cgm_frame_t g_ring[CGM_RING_FRAMES];
static volatile unsigned g_rpos;      /* 单调递增；下标 = g_rpos & (N-1) */
static volatile unsigned g_depth;
static volatile unsigned g_ms;
static unsigned g_ms_tick;
static unsigned g_last_snap;
static unsigned g_last_sum;
static unsigned g_nframe;
static unsigned g_nopen;
static unsigned g_ndlopen;
static unsigned g_nioc;
/* ★ R263：卡死判定用（声明必须在所有使用点之前） */
static volatile unsigned g_progress_ms;   /* 最近一次"有进展"的时刻（g_ms 口径） */
static volatile int      g_stall_dumped;

/* 计数统计（summarize 用） */
#define CGM_CTR_N 48
static char     g_ctr_name[CGM_CTR_N][20];
static unsigned g_ctr_val[CGM_CTR_N];
static int      g_ctr_used;

static void ctr(const char *nm) {
    for (int i = 0; i < g_ctr_used; i++)
        if (g_ctr_name[i][0] == nm[0] && g_ctr_name[i][1] == nm[1] && g_ctr_name[i][2] == nm[2]) {
            unsigned j = 3; int same = 1;
            for (; nm[j] || g_ctr_name[i][j]; j++)
                if (nm[j] != g_ctr_name[i][j]) { same = 0; break; }
            if (same) { g_ctr_val[i]++; return; }
        }
    if (g_ctr_used < CGM_CTR_N) {
        int i = g_ctr_used++;
        unsigned j = 0;
        for (; nm[j] && j < 19; j++) g_ctr_name[i][j] = nm[j];
        g_ctr_name[i][j] = 0; g_ctr_val[i] = 1;
    }
}

/* ---------------- 极简格式化（不用 libc） ---------------- */
static char *p_uint(char *o, unsigned long v, int base, int zero, int width) {
    char t[24]; int n = 0;
    if (!v) t[n++] = '0';
    while (v) { unsigned d = (unsigned)(v % base); t[n++] = (char)(d < 10 ? '0' + d : 'a' + d - 10); v /= base; }
    while (n < width) t[n++] = '0';
    if (!zero && width > n) { /* 空格填充在下面统一处理 */ }
    for (int i = n - 1; i >= 0; i--) *o++ = t[i];
    return o;
}
static char *p_int(char *o, long v, int base, int zero, int width) {
    if (v < 0) { *o++ = '-'; return p_uint(o, (unsigned long)(-v), base, zero, width); }
    return p_uint(o, (unsigned long)v, base, zero, width);
}

/* 变参格式化（两段式）：
 *   · vfmt_ap(dst, cap, fmt, va_list) —— 真正干活；**转发必须走这个**
 *   · vfmt(dst, cap, fmt, ...)        —— 薄包装，供直接传实参的调用点用
 * ★★★ AArch32 上 `va_list` 是 struct，**不能当普通实参传**（见文件头 GAP 16.75）。 */
static int vfmt_ap(char *dst, int cap, const char *f, va_list ap) {
    const char *fmt = f;
    char *o = dst; char *end = dst + cap - 1;
#define PUT(ch) do { if (o < end) *o++ = (char)(ch); } while (0)
    while (*fmt) {
        /* ★★★★★ 2026-10-23（R261）：**不再丢弃 \n**。
         *   原先这里 `if (*fmt=='\n'||*fmt=='\r') { fmt++; continue; }`（理由：让每条
         *   日志恒单行，cgm_putline 自己补 \n）。代价是 **crash.txt 被挤成一整行** ——
         *   两轮真机取回的 crash.txt 都是 114 B 的单行文本，寄存器段/地图段即使写了也
         *   无法被人眼与脚本区分 ⇒ 判据被仪器吃掉。
         *   现在改成**如实输出换行**：cgm_putline 的格式串若自带 \n 最多多一个空行
         *   （纯观感），而 crash.txt / 横幅的可读性是**判据级**的收益。 */
        if (*fmt != '%') { PUT(*fmt++); continue; }
        fmt++;
        int zero = 0, width = 0;
        if (*fmt == '0') { zero = 1; fmt++; }
        while (*fmt >= '0' && *fmt <= '9') { width = width * 10 + (*fmt - '0'); fmt++; }
        int lng = 0;
        if (*fmt == 'l') { lng = 1; fmt++; }
        switch (*fmt) {
        case 's': { const char *s = va_arg(ap, const char *);
                    if (!s) s = "(null)";
                    for (int i = 0; s[i] && i < 220; i++) PUT(s[i]); break; }
        case 'c': PUT((char)va_arg(ap, int)); break;
        case 'x': o = lng ? p_uint(o, va_arg(ap, unsigned long), 16, zero, width)
                          : p_uint(o, va_arg(ap, unsigned),      16, zero, width); break;
        case 'u': o = lng ? p_uint(o, va_arg(ap, unsigned long), 10, zero, width)
                          : p_uint(o, va_arg(ap, unsigned),      10, zero, width); break;
        case 'd': o = lng ? p_int(o, va_arg(ap, long), 10, zero, width)
                          : p_int(o, va_arg(ap, int),  10, zero, width); break;
        case 'p': PUT('0'); PUT('x'); o = p_uint(o, (unsigned long)va_arg(ap, void *), 16, 1, 8); break;
        case '%': PUT('%'); break;
        default:  PUT('%'); PUT(*fmt); break;
        }
        fmt++;
    }
#undef PUT
    *o = 0;
    return (int)(o - dst);
}

/* 薄包装：直接传实参的调用点用这个（内部转成 va_list 再交给 vfmt_ap） */
static int vfmt(char *dst, int cap, const char *f, ...) {
    va_list ap; va_start(ap, f);
    int n = vfmt_ap(dst, cap, f, ap);
    va_end(ap);
    return n;
}

/* ---------------- 单调毫秒（粗采样，避免每次 syscall） ---------------- */
static unsigned now_ms(void) {
    /* ★ R587：每条日志取真实单调时钟（VDSO clock_gettime 无系统调用陷入开销）。
     * 旧实现每 128 次才刷新 g_ms ⇒ 真机大量 ts 并列、跨线程乱序，无法计算真实阻塞时长。 */
    struct { long s; long ns; } ts;
    if (sc3(SYS_clock_gettime, 1 /*CLOCK_MONOTONIC*/, (long)&ts, 0) == 0)
        __atomic_store_n(&g_ms, (unsigned)(ts.s * 1000u + (unsigned)(ts.ns / 1000000)), __ATOMIC_RELAXED);
    return __atomic_load_n(&g_ms, __ATOMIC_RELAXED);
}

static void cgm_lvl_load(void);
static void cgm_dump_env(void);
static void cgm_dump_maps(const char *dst);
static void cgm_install_signals(void);
#ifndef CGM_BUILD_SHA
#define CGM_BUILD_SHA unknown
#endif
/* ★ R557（审计 P0-1）：把构建开关 CGM_UPGRADE 的取值写进横幅 ——
 *   曾出现"投放目录叫 latest_sram、里面却是 CGM_UPGRADE=evdev 的产物"且无从判定。
 *   由 tools/build_diag.sh 注入；交付横幅里 upg= 与 sha= 并列，杜绝再次名实不符。 */
#ifndef CGM_BUILD_UPG
#define CGM_BUILD_UPG unknown
#endif
#define CGM_STR2(x) #x
#define CGM_STR(x) CGM_STR2(x)

static void cgm_write_banner(const char *how);
static void cgm_varchk(void);
static void cgm_watch_start(void);
static void cgm_tick(void);
static void dump_stall(void);      /* ★ R263：卡死取证（定义见后） */

/* ---------------- 初始化（幂等；可从 --wrap(__libc_start_main) / 构造器两处调用） ---------------- */
void cgm_diag_boot(const char *how)
{
    if (g_booted) return;
    g_booted = 1;
    cgm_lvl_load();

    sys_mkdir1("/sdcard");
    sys_mkdir1("/sdcard/cubegm");
    sys_mkdir1(CGM_DIAG_ROOT);

    /* ★ R265 更正：ARM(asm-generic) 的打开标志是 O_CREAT=0x40 / O_TRUNC=0x200 / O_APPEND=0x400。
     *   这里一直是 0x400，也就是 **O_APPEND**（注释此前误写成 O_TRUNC）。
     *   实测收益：真机"进程被反复拉起"时，**每一轮的轨迹都留在同一个 trace.log 里**
     *   （第 6 轮正是靠这一点看到 4 次启动 pid 320→327→334→341，才定案那是进程重启而非系统重启）。
     *   保留 O_APPEND；文件增长由 CGM_LOG_MAX_BYTES 轮转兜住。 */
    g_logfd   = sys_open(CGM_DIAG_ROOT "/trace.log",       0x0001 | 0x0040 | 0x0400 /*O_APPEND*/, 0644);
    g_snapfd  = sys_open(CGM_DIAG_ROOT "/frames.snap.bin", 0x0001 | 0x0040 | 0x0200, 0644);
    g_framefd = sys_open(CGM_DIAG_ROOT "/frames.bin",      0x0001 | 0x0040 | 0x0200, 0644);

    cgm_write_banner(how);
    cgm_varchk();                        /* ★ 仪器自证：变参可信度（判据写在函数注释里） */
    if (g_lvl >= CGM_LVL_CORE) {
        cgm_dump_env();
        cgm_dump_maps(CGM_DIAG_ROOT "/maps.start.txt");
    }
    cgm_install_signals();
    cgm_watch_start();
}

/* 供 --wrap 用：把可变参数拼成一行日志 */
/* ★ 加 format 属性：否则 -Wformat 对自定义格式化函数**一律不检查**
 *   （这就是我此前"编译无警告"却带着参数错位的原因）。 */
__attribute__((format(printf, 2, 3)))
void cgm_putline(const char *tag, const char *fmt, ...);   /* 见下 */
void cgm_putline(const char *tag, const char *fmt, ...)
{
    if (g_lvl <= CGM_LVL_OFF || g_logfd < 0) return;
    char buf[400];
    int n = 0;
    buf[n++] = ' '; buf[n++] = ' ';
    unsigned m = now_ms();
    char t[16]; int k = 0;
    if (!m) t[k++] = '0';
    while (m) { t[k++] = (char)('0' + m % 10); m /= 10; }
    while (k) buf[n++] = t[--k];
    buf[n++] = ' ';
    for (int i = 0; tag[i] && n < 20; i++) buf[n++] = tag[i];
    buf[n++] = ' ';
    va_list ap; va_start(ap, fmt);
    n += vfmt_ap(buf + n, (int)sizeof(buf) - n - 4, fmt, ap);   /* ★ 用 vfmt_ap 转发 va_list */
    va_end(ap);
    buf[n++] = '\n';
    /* ★ R584（58/59 号启动段被删的根因修复）：原实现名曰"轮转"实为"删旧日志"：
     *     sys_open(trace.1.log, 0x0200=O_TRUNC) → 生成 0 字节空孤儿文件（句柄泄漏）；
     *     sys_open(trace.log, ...0x0200=O_TRUNC) → 把 trace.log 清空重写。
     *   结果：启动段（evdev open/NOT_PAD/0x14 观测）每次都被真正删除，三轮定位受阻。
     *   修复：上限提到 128MB（cgm_diag.h），并取消截断式轮转——达到上限只写一次
     *   "## cap-reached (kept)" 标记后继续追加，永不删除已写内容。SD FAT32 单文件
     *   上限 4GB，128MB 远低于阈值；一次上机测试（分钟级）约 10-30MB，全程完整保留。 */
    if (g_logbytes > CGM_LOG_MAX_BYTES && g_rot == 0) {
        g_rot = 1;
        wstr(g_logfd, "  ## cap-reached (kept, appending)\n");
        g_logbuf_len = 0;
    }
    cgm_log_put(buf, (unsigned)n);
    /* 同上：IO 事件也不再算"UI 有进展"（声音线程/驱动线程也会产生 IO） */
}

/* ---------------- 级别 / 配置 ----------------
 * ★★★ 2026-09-23（设备实测 trace.log）：**cfg.ini 解析必须跳过注释行**。
 *   实测 trace.log 里 `level=2`，而 cfg.ini 里明确写着 `level = 3` ——
 *   因为上一版解析器在**全文**里找第一个 "level"，而**注释行里就有一个**
 *   （`# 本文件读不到就用默认 level=2`）⇒ 永远读到 2，`level = 3` 形同不存在。
 *   这是"键扫描不认行结构"的经典坑：**注释里出现同一个键名 ⇒ 值被注释劫持**。
 *   连带：缓冲区 256 → 1024（cfg.ini 会被注释撑长，256 B 可能读不全真值行）。
 *   判据（本轮设备自证）：trace.log 横幅必须出现 `level=3`。 */
static void cgm_lvl_load(void)
{
    int fd = sys_open(CGM_DIAG_ROOT "/cfg.ini", 0x0000 /*O_RDONLY*/, 0);
    if (fd < 0) return;
    char b[1024];
    long n = sc3(SYS_read, fd, (long)b, (long)sizeof(b) - 1);
    sys_close(fd);
    if (n <= 0) return;
    b[n] = 0;
    {
        long i = 0;
        while (i < n) {
            long ls = i, le, k;
            while (i < n && b[i] != '\n') i++;
            le = i;
            if (i < n) i++;
            while (ls < le && (b[ls] == ' ' || b[ls] == '\t')) ls++;
            if (ls >= le || b[ls] == '#') continue;       /* ★ 跳过空行 / 注释行 */
            for (k = ls; k + 5 <= le; k++) {
                if ((b[k] == 'l' || b[k] == 'L') && b[k + 1] == 'e' && b[k + 2] == 'v'
                    && b[k + 3] == 'e' && b[k + 4] == 'l') {
                    long j = k + 5;
                    int v = 0, got = 0;
                    while (j < le && (b[j] == ' ' || b[j] == '=' || b[j] == 9 || b[j] == ':')) j++;
                    while (j < le && b[j] >= '0' && b[j] <= '9') {
                        v = v * 10 + (b[j] - '0'); j++; got = 1;
                    }
                    if (got && v >= 0 && v <= 3) g_lvl = v;
                    return;
                }
            }
        }
    }
}
int cgm_lvl(void) { return g_lvl; }
int cgm_want(int need) { return g_lvl >= need; }

/* ---------------- 启动横幅 ----------------
 * ★★★ 2026-09-23（设备实测 trace.log）：上一版三条横幅**被挤成同一行**，
 *   根因是 `vfmt_ap` 的既定行为 —— 它**丢弃格式串里的 \n**（为的是"每条日志恒单行"，
 *   cgm_putline 自己会补一个 \n）。但横幅是**直接调 vfmt**的，于是三行变一行。
 *   修法：横幅自己负责行分隔（每段之后显式 wstr("\n")），不改 vfmt_ap 的既定语义。
 *   同时中文字面量改 ASCII —— 实测编译后中文字节落盘会变成乱码
 *   （UTF-8 被按本地代码页解释后再编码），横幅是判据的一部分，**不能有歧义**。 */
static void cgm_write_banner(const char *how)
{
    char buf[420]; int n = 0;
    n += vfmt(buf + n, (int)sizeof(buf) - n,
              "### CGM-DIAG BEGIN  pid=%ld  jiffies=%u  level=%d  how=%s",
              (long)sc3(SYS_getpid, 0, 0, 0), g_ms, g_lvl, how);
    buf[n++] = '\n';
    /* ★ R550d：build 横幅加 git SHA —— __DATE__/__TIME__ 只反映本编译单元的编译时刻，
     *   曾出现 43/45 两轮横幅完全相同、无法判定真机跑的究竟是哪一版（仪器缺陷）。 */
    n += vfmt(buf + n, (int)sizeof(buf) - n,
              "### build=%s %s  sha=%s  upg=%s  ring=%u frames  snap=%ums",
              __DATE__, __TIME__, CGM_STR(CGM_BUILD_SHA), CGM_STR(CGM_BUILD_UPG),
              (unsigned)CGM_RING_FRAMES, (unsigned)CGM_SNAP_MS);
    buf[n++] = '\n';
    n += vfmt(buf + n, (int)sizeof(buf) - n,
              "### positive-control (must appear in trace.log): BOOT / MAIN / EXIT or CRASH");
    buf[n++] = '\n';
    cgm_log_put(buf, (unsigned)n);
    cgm_log_flush();   /* R332：横幅立即落盘，保证首屏判据不被后续缓冲合并掩盖 */
}

/* ---------------- 仪器自证（变参可信度） ----------------
 * ★★★ 2026-09-23：设备实测 `BOOT enter argc=-1098883456 argv0="(null)"`，
 *   且同一份 trace.log 里**所有** %d/%s/%p 都像栈地址 ⇒ 两种可能：
 *     ① 参数本身错位（ABI 不符） ② cgm_putline 的变参读取错位。
 *   而**横幅**（走 vfmt 直传实参）打印的 pid/level/how **完全正确**
 *   ⇒ 至少 vfmt 没问题，嫌疑集中在"经 ... 转发"这条路上。
 *   判据（本轮设备自证）：下面这行**期望值与实测值并列**在一条日志里：
 *     expect int=12345 hex=abcdef str=HELLO ptr=12345678
 *     · 两者一致 ⇒ 变参可信，trace.log 里其它字段的异常就是**真值异常**（我们的代码真的传了垃圾）
 *     · 不一致   ⇒ 变参不可信，本文件所有的 %d/%s/%p **一律作废**，先修仪器再谈结论
 *   ★ 纪律：**先证明仪器可信，再读仪器给的数**。 */
static void cgm_varchk(void)
{
    cgm_putline("VARCHK",
                "expect int=12345 hex=abcdef str=HELLO ptr=12345678 -> got int=%d hex=%x str=%s ptr=%p",
                12345, 0xabcdef, "HELLO", (void *)0x12345678);
}

/* ---------------- 环境快照 ---------------- */
static void dump_proc(const char *src, int fd, const char *hdr)
{
    wraw(fd, hdr, 0); wstr(fd, hdr);
    int s = sys_open(src, 0x0000, 0);
    if (s < 0) { wstr(fd, "  (open fail)\n"); return; }
    char b[4096];
    long n;
    while ((n = sc3(SYS_read, s, (long)b, (long)sizeof(b))) > 0) wraw(fd, b, (unsigned)n);
    sys_close(s);
    wstr(fd, "\n");
}
static void cgm_dump_env(void)
{
    int fd = sys_open(CGM_DIAG_ROOT "/env.txt", 0x0001 | 0x0040 | 0x0200, 0644);
    if (fd < 0) return;
    char b[256]; int n = 0;
    n += vfmt(b + n, (int)sizeof(b) - n, "pid=%ld ppid=%ld uid=%ld gid=%ld\n",
              (long)sc3(SYS_getpid, 0, 0, 0), (long)sc3(SYS_getppid, 0, 0, 0),
              (long)sc3(SYS_getuid, 0, 0, 0), (long)sc3(SYS_getgid, 0, 0, 0));
    wraw(fd, b, (unsigned)n);
    dump_proc("/proc/self/cmdline", fd, "--- cmdline ---\n");
    dump_proc("/proc/self/maps",    fd, "--- maps ---\n");
    dump_proc("/proc/self/auxv",    fd, "--- auxv ---\n");
    dump_proc("/proc/self/status",  fd, "--- status ---\n");
    dump_proc("/proc/version",      fd, "--- version ---\n");
    dump_proc("/proc/meminfo",      fd, "--- meminfo ---\n");
    dump_proc("/proc/cpuinfo",      fd, "--- cpuinfo ---\n");
    dump_proc("/proc/mounts",       fd, "--- mounts ---\n");
    /* environ：直接从 libc 全局读，不经函数调用 */
    {
        extern char **environ;
        wstr(fd, "--- environ ---\n");
        if (environ) for (int i = 0; environ[i] && i < 400; i++) { wstr(fd, environ[i]); wstr(fd, "\n"); }
        wstr(fd, "\n");
    }
    /* ★ R358（2026-12-03）：env.txt 写后必须 fdatasync。
     *   铁证：第 31 轮 env.txt(6.9K) 是启动早期一次性 dump，写后仅 page cache；
     *   进程被 icube 看门狗 killall 重拉 + 用户断电 ⇒ FAT 数据簇/目录项未落盘 ⇒ chkdsk 判损坏
     *   （L:/ 出现 FOUND.000/.001/.002 三批 CHK）。trace.log 幸存恰因 R340 已补 fdatasync。 */
    sc3(SYS_fdatasync, fd, 0, 0);
    sys_close(fd);
}
static void cgm_dump_maps(const char *dst)
{
    int fd = sys_open(dst, 0x0001 | 0x0040 | 0x0200, 0644);
    if (fd < 0) return;
    dump_proc("/proc/self/maps", fd, "");
    sc3(SYS_fdatasync, fd, 0, 0);   /* R358：maps.start.txt 一次性 dump 后落盘（同 env.txt） */
    sys_close(fd);
}

/* ---------------- 心跳 / 看门狗 ---------------- */
static volatile unsigned g_alarms;
static void on_alarm(int sig)
{
    (void)sig;
    g_alarms++;
    int fd = sys_open(CGM_DIAG_ROOT "/heartbeat.txt", 0x0001 | 0x0040 | 0x0200, 0644);
    if (fd < 0) return;
    char b[256]; int n = 0;
    n += vfmt(b + n, (int)sizeof(b) - n, "alarm=%u ms=%u frames=%u depth=%u open=%u ret=%u ioc=%u rot=%u\n",
              g_alarms, now_ms(), g_nframe, g_depth, g_nopen, g_ndlopen, g_nioc, g_rot);
    wraw(fd, b, (unsigned)n);
    sys_close(fd);
    /* ★ R263：卡死判定 —— 无进展超过阈值就 dump 卡点（含每线程 wchan），只 dump 一次 */
    {
        unsigned m = now_ms();
        if (!g_stall_dumped && g_progress_ms && (m - g_progress_ms) > CGM_STALL_MS)
            dump_stall();
    }
}
static void cgm_watch_start(void)
{
    /* ★★★★★ 2026-10-23（R265，**仪器自杀 bug，真机第 6 轮定案**）
     *
     * 症状：真机第 6 轮"每几秒黑屏重启一次"，日志里有 4 次 BOOT（pid 320→327→334→341，
     *   同一内核 uptime：CLOCK_MONOTONIC 只增不减 ⇒ **没有重启系统**），
     *   每次都是**运行中被干净终止**：没有 crash.txt、没有 EXIT、没有 stall.txt，
     *   而 `heartbeat.txt` 从来没被创建过。
     *
     * 根因：Linux 的 itimer id 是 **ITIMER_REAL=0 / ITIMER_VIRTUAL=1 / ITIMER_PROF=2**，
     *   这里却写成 `setitimer(1 /*注释成 ITIMER_REAL*\/)` ⇒ 实际武装的是 **ITIMER_VIRTUAL**
     *   ⇒ 到期内核发 **SIGVTALRM(26)**，而我们只给 SIGALRM(14) 装了处理器
     *   ⇒ SIGVTALRM 走**默认动作 = 终止进程** ⇒ 进程被无声杀死 ⇒ 启动器拉起下一轮
     *   ⇒ 表现为"每几秒黑屏重启"。虚拟机时按 CPU 时间累积，所以间隔 8~26 s 不稳定。
     *   同理：`heartbeat.txt` / `stall.txt` 缺失也由此解释（on_alarm 从未被调用）。
     *
     * 修法：传 **0**（ITIMER_REAL）；并顺手把 SIGVTALRM/SIGPROF 也挂到 on_alarm，
     *   即使将来别处误武装虚拟定时器，也**只会多写几行日志，绝不会杀死被测进程**
     *   （仪器纪律：诊断代码永远不能改变被测对象的行为）。 */
#if CGM_ALARM_MS == 0u
    /* ★ R270：默认不武装定时器 —— 见 cgm_diag.h 里的证据链（它既是重启根因，也把主循环拖慢）。 */
    return;
#endif
    struct { long sec; long usec; long isec; long iusec; } it;
    it.sec = CGM_ALARM_MS / 1000; it.usec = 0; it.isec = CGM_ALARM_MS / 1000; it.iusec = 0;
    sc4(SYS_setitimer, 0 /* ITIMER_REAL（不是 1） */, (long)&it, 0, 0);
}

/* ---------------- 函数级轨迹 ---------------- */
void cgm_frame_enter(uint32_t addr, uint32_t caller)
{
    if (g_booted < 2) { if (!g_booted) return; g_booted = 2; }
    unsigned r = g_rpos++;
    cgm_frame_t *f = &g_ring[r & (CGM_RING_FRAMES - 1)];
    f->addr = addr;
    f->meta = ((uint32_t)g_depth & 0xFFFFu) << 8;
    f->ms = now_ms();
    /* ★ R266 修正（第 7 轮教训）：**这里不再更新"卡死基准"**。
     *   原做法是"任何被插桩的函数进入都算有进展"，但真机上**声音线程一直在动**
     *   （AudioProcess 每 16~20 ms 一次）⇒ 即便主循环早已停摆，卡死看门狗也永远不触发
     *   （第 7 轮：heartbeat 有 3 条、stall.txt 却没有，而主线程 1.5 s 内只轮询 2 次）。
     *   现在"卡死基准"只由 cgm_probe_tick() 更新，而它只挂在 UI 主循环的
     *   ReadJoystick() 上 ⇒ 判据 = "界面循环还在不在转"，这才是用户能感知的健康度。 */
    g_depth++;
    g_nframe++;
    (void)caller;
    cgm_tick();
}
void cgm_frame_exit(uint32_t addr)
{
    if (g_booted < 2) return;
    if (g_depth) g_depth--;
    unsigned r = g_rpos++;
    cgm_frame_t *f = &g_ring[r & (CGM_RING_FRAMES - 1)];
    f->addr = addr;
    f->meta = 1u | (((uint32_t)g_depth & 0xFFFFu) << 8);
    f->ms = now_ms();
    g_nframe++;
}

/* 把环形缓冲按"最旧→最新"线性化写出去 */
static void dump_ring(int fd)
{
    unsigned total = g_rpos;
    unsigned cnt = total < CGM_RING_FRAMES ? total : CGM_RING_FRAMES;
    cgm_frame_t hdr;
    hdr.addr = 0x43474D44u;      /* 'CGMD' magic */
    hdr.meta = cnt;
    hdr.ms = total;
    wraw(fd, &hdr, sizeof(hdr));
    unsigned start = total - cnt;
    for (unsigned i = 0; i < cnt; i++) {
        cgm_frame_t *f = &g_ring[(start + i) & (CGM_RING_FRAMES - 1)];
        wraw(fd, f, sizeof(*f));
        if ((i & 0x3FF) == 0 && total) { /* 让出一点，避免长阻塞 */ }
    }
}
static unsigned g_nsnap;
/* ★ R323：跳过空格读十进制数（status 行 "VmSize:     9868 kB"）——诊断仪无 libc strtoul。
 *   必须定义在 cgm_do_snap **之前**（R323b：后置定义触发
 *   "static declaration follows non-static declaration"，diag job 编译错）。 */
static unsigned atou_kB(const char *p)
{
    unsigned v = 0;
    while (*p == ' ' || *p == '\t') p++;
    while (*p >= '0' && *p <= '9') { v = v * 10u + (unsigned)(*p - '0'); p++; }
    return v;   /* kB 原样（行内已是 kB） */
}
static void cgm_do_snap(void)
{
    /* ★★★★★ R303（2026-11-02）：**周期快照不再落盘**。
     *   旧实现每次快照 dump_ring() = 65536 × 12 B = **786 KB** 写 SD 卡；
     *   配合 cadence 的无符号下溢 bug（见 cgm_tick），真机第 4/7/8/11 轮末尾
     *   出现 25~35 次**同一 jiffies** 的连发 ⇒ 单次突发 ~27 MB 写盘
     *   ⇒ SD 卡写爆 / 写阻塞 ⇒ 进程定格、日志终止
     *   （frames.snap.bin = 0 字节 即「写失败」的直接证据）。
     *   ⇒ R303：周期只留一行计数；环形帧历史改由**崩溃/退出**路径一次性落盘
     *     （cgm_lifecycle → frames.bin；crash handler → crash.txt）。 */
    g_nsnap++;
    char b[512]; int n = 0;
    n += vfmt(b + n, (int)sizeof(b) - n,
              "  ## snapshot n=%u werr=%u errno=%d frames=%u sha=%s upg=%s",
              g_nsnap, g_werr, g_werr_no, g_rpos,
              CGM_STR(CGM_BUILD_SHA), CGM_STR(CGM_BUILD_UPG));
    /* ★ R579：snapshot 行携带构建指纹（R550d 横幅已带 sha/upg，但 trace rotate
     *   会丢弃横幅——57 号日志无法确认卡上产物版本）。每 5s 一条 snapshot
     *   常驻指纹 ⇒ 任意窗口的 trace 都能机械核对卡上产物。 */
    /* ★ R323（2026-11-05）：内存预算观测——真机第 16/17/18 轮出现
     *   "UI 图块只加载几块（满屏一整块 UI、其余黑屏）+ 宕机"，
     *   而文件层 trace 全绿、QEMU 不复现 ⇒ 怀疑地址空间/分配约束，
     *   但 glibc malloc 内部的 mmap/brk 不经 PLT、wrap 不可见。
     *   ⇒ 每 5s 打 RLIMIT_AS + VmPeak/VmSize/VmRSS 曲线，
     *     直接看"分配停在哪个值、离 limit 还有多远"。 */
    {
        long rl[2];
        if (sc3(76 /*SYS_getrlimit*/, 9 /*RLIMIT_AS*/, (long)rl, 0) == 0)
            n += vfmt(b + n, (int)sizeof(b) - n, " rlimit_as=%u/%u kB",
                      (unsigned)rl[0] >> 10, (unsigned)rl[1] >> 10);
        /* ★ R323c：**原文搬移**（R323b 的 atou_kB 数值解析产生过 45/68MB 假数——
         *   事实上 20s 时 VmSize 确到 68MB、拔卡时 9.7MB，但为排除解析干扰，
         *   本版直接把 status 的 Vm 三行**原文**与 smaps_rollup 汇总**原文**附进
         *   snapshot 行，零解析零换算。 */
        {
            int fd = sys_open("/proc/self/status", 0x0000, 0);
            if (fd >= 0) {
                static char st[3072];
                long got, r = 0;
                while (r < (long)sizeof(st) - 1 &&
                       (got = sc3(3 /*SYS_read*/, fd, (long)(st + r),
                                  (long)(sizeof(st) - 1 - r))) > 0)
                    r += got;
                sys_close(fd);
                st[r] = 0;
                {
                    char *p = st;
                    while (p && *p) {
                        char *e = p; while (*e && *e != '\n') e++;
                        if (p[0]=='V' && p[1]=='m' &&
                            (p[2]=='P' || p[2]=='S' || p[2]=='R')) {
                            n += vfmt(b + n, (int)sizeof(b) - n, " | %.*s",
                                      (int)(e - p), p);
                        }
                        p = (*e) ? e + 1 : NULL;
                    }
                }
            }
        }
        {
            int fd = sys_open("/proc/self/smaps_rollup", 0x0000, 0);
            if (fd >= 0) {
                static char st[1024];
                long got, r = 0;
                while (r < (long)sizeof(st) - 1 &&
                       (got = sc3(3, fd, (long)(st + r), (long)(sizeof(st) - 1 - r))) > 0)
                    r += got;
                sys_close(fd);
                st[r] = 0;
                {
                    char *p = st;
                    while (p && *p) {
                        char *e = p; while (*e && *e != '\n') e++;
                        if (p[0]=='R' && p[1]=='s' && p[2]=='s') {
                            n += vfmt(b + n, (int)sizeof(b) - n, " | %.*s",
                                      (int)(e - p), p);
                        }
                        if (p[0]=='P' && p[1]=='r' && p[2]=='i' && p[3]=='v') {
                            n += vfmt(b + n, (int)sizeof(b) - n, " | %.*s",
                                      (int)(e - p), p);
                        }
                        p = (*e) ? e + 1 : NULL;
                    }
                }
            }
        }
    }
    b[n++] = '\n';
    cgm_log_put(b, (unsigned)n);
}

/* ★ R323：跳过空格读十进制数（status 行 "VmSize:     9868 kB"）——诊断仪无 libc strtoul */
/* 周期任务：由 instrument 每次调用顺带驱动，**不需要线程** */
/* ★ R303（2026-11-02）：内核侧取证钩子（在 cgm_wrap.c 用 libc 实现：
 *   statfs 剩余空间 / shm 心跳活性 / watchdog sysfs）。
 *   弱符号 ⇒ 没有 wrap.o 时也能链上（不会变成未定义引用）。 */
extern void cgm_kernel_periodic(void) __attribute__((weak));

static void cgm_tick(void)
{
    unsigned m = now_ms();
    /* ★ R587 时序抖动根治（保留 R335/R340 防丢证据，但移走每 1 秒业务线程里的同步 SD 闪存刷写）：
     * 旧实现每 1000ms 在调用者线程（主菜单/手柄/缩略图线程）上下文里执行
     * `cgm_log_flush() + SYS_fdatasync(g_logfd)`。VFAT SD 的 fdatasync 是同步块设备落盘，
     * 62号用户把 diag 直接当 rkgame 跑 ⇒ 每秒至少一次、且高频写时更密的同步 SD IO 抖动，
     * 直接卡住进而在忙等循环里放大卡顿。
     * 机制修正：
     *   · 每 1s 只做 `SYS_write`（用户态 64KB 缓冲 → 内核 page cache）：
     *     rkgame 崩溃/被看门狗 kill 重拉时**内核 page cache 不丢**，新进程照常能读到（这正是
     *     28 轮丢日志的真实死因——用户态缓冲没落 page cache，不是 page cache 没落闪存）；
     *   · `SYS_fdatasync` 降频到每 15s 一次兜底断电窗口；崩溃/信号退出路径（on_crash /
     *     on_timer_sig）仍照常立即 flush + SYS_sync，不损失崩溃现场持久化。 */
    {
        static unsigned g_last_flush;
        static unsigned g_last_fsync;
        if ((int)(m - g_last_flush) >= 1000) {
            g_last_flush = m;
            cgm_log_flush();
            if ((int)(m - g_last_fsync) >= 15000 || g_last_fsync == 0) {
                g_last_fsync = m;
                if (g_logfd >= 0) sc3(SYS_fdatasync, g_logfd, 0, 0);
            }
        }
    }
    /* ★★★★★ R303：cadence 改为**有符号差**（32 位回绕安全），且不再用
     *   `g_last_snap = m + 1`。旧写法让下一次 `m - g_last_snap` = -1 ⇒
     *   无符号下溢成 4.29e9 ⇒ **每个 instrument 调用都触发一次快照**
     *   ⇒ 真机末尾 25~35 次同 jiffies 连发 ⇒ ~27 MB 突发写盘 ⇒ 卡写爆。 */
    if ((int)(m - g_last_snap) >= (int)CGM_SNAP_MS) {
        g_last_snap = m;
        cgm_do_snap();
        if (cgm_kernel_periodic) cgm_kernel_periodic();
    }
    if ((int)(m - g_last_sum) >= (int)CGM_SUMMARY_MS) {
        g_last_sum = m;
        if (g_logfd >= 0 && g_lvl >= CGM_LVL_CORE) {
            char b[640]; int n = 0;
            n += vfmt(b + n, (int)sizeof(b) - n,
                      "  ## SUMMARY ms=%u frames=%u depth=%u open=%u dlopen=%u ioctl=%u alarms=%u rot=%u |",
                      m, g_nframe, g_depth, g_nopen, g_ndlopen, g_nioc, g_alarms, g_rot);
            for (int i = 0; i < g_ctr_used && n < 560; i++)
                n += vfmt(b + n, (int)sizeof(b) - n, " %s=%u", g_ctr_name[i], g_ctr_val[i]);
            b[n++] = '\n';
            cgm_log_put(b, (unsigned)n);
        }
    }
}

/* ---------------- 崩溃捕获 ---------------- */
static const char *signame(int s)
{
    switch (s) {
    case 4:  return "SIGILL";   case 6:  return "SIGABRT"; case 7:  return "SIGBUS";
    case 8:  return "SIGFPE";   case 11: return "SIGSEGV"; case 5:  return "SIGTRAP";
    case 31: return "SIGSYS";   case 15: return "SIGTERM"; case 2:  return "SIGINT";
    default: return "SIG?";
    }
}
/* ★★★★★ 2026-10-23（R261 新增）：**从环形缓冲重建崩溃时的调用链**。
 *
 * 为什么必须把它放在寄存器段之前：两轮真机取回的 crash.txt 都只有 114 B 的 header，
 * frames.bin / frames.snap.bin 都是 0 字节 ⇒ 处理函数在写完 header 之后、dump 环形缓冲
 * 之前就二次崩溃了。也就是说**唯一能自证崩溃点的数据（函数轨迹）恰好排在最脆弱的
 * ucontext 解引用之后**。顺序决定存活率：先吐不依赖 ucontext 的证据。
 *
 * 重建方法：环形缓冲里每条记录是 (addr, meta, ms)，meta.bit0 = 退出。
 * 从最旧到最新重放，维护一个虚拟栈：enter 压栈 / exit 弹栈，最后栈内容即调用链。
 * 环可能从"半个栈"开始（被覆盖），所以只保证**栈顶若干帧**可信 —— 那正是我们要的。
 */
#define CGM_BT_MAX 48
static void dump_callchain(int fd)
{
    unsigned total = g_rpos;
    unsigned cnt = total < CGM_RING_FRAMES ? total : CGM_RING_FRAMES;
    unsigned start = total - cnt;
    uint32_t st[CGM_BT_MAX];
    int sp = 0;
    char b[256]; int n;
    unsigned lastms = 0;

    for (unsigned i = 0; i < cnt; i++) {
        cgm_frame_t *f = &g_ring[(start + i) & (CGM_RING_FRAMES - 1)];
        lastms = f->ms;
        if (f->meta & 1u) { if (sp) sp--; }
        else if (sp < CGM_BT_MAX) st[sp++] = f->addr;
    }
    n = vfmt(b, (int)sizeof(b), "--- call chain (ring %u/%u, depth=%d, last_ms=%u) ---\n",
             cnt, total, sp, lastms);
    wraw(fd, b, (unsigned)n);
    for (int i = 0; i < sp; i++) {
        n = vfmt(b, (int)sizeof(b), "  [%2d] %08x\n", i, (unsigned)st[i]);
        wraw(fd, b, (unsigned)n);
    }
    /* 最近 16 条原始事件（enter/exit 交错，用于核对上面的栈重建） */
    unsigned nc = cnt < 16 ? cnt : 16;
    wstr(fd, "--- last events (ms kind addr) ---\n");
    for (unsigned i = cnt - nc; i < cnt; i++) {
        cgm_frame_t *f = &g_ring[(start + i) & (CGM_RING_FRAMES - 1)];
        n = vfmt(b, (int)sizeof(b), "  %u %s %08x\n", f->ms,
                 (f->meta & 1u) ? "EXIT" : "ENTER", (unsigned)f->addr);
        wraw(fd, b, (unsigned)n);
    }
}


/* ============================================================
 * 卡死判定与"卡点"取证（R263 新增）
 *
 * 为什么需要：第 5 轮真机"按一下方向键 → 选项动一格 → 立刻冻住"，无崩溃、无后续系统调用。
 * 这种"卡在**不被 wrap 的阻塞点**"（futex、driver.so 内的 DRM ioctl 等）用 IO 轨迹**看不到**，
 * 只能靠两件事定位：
 *   ① 环形缓冲里最后一串被进入的函数（= 卡之前我们走到了哪）；
 *   ② `/proc/self/task/<tid>/wchan`（= 每个线程此刻睡在**哪个内核函数**里）。
 * 驱动方式必须用 **SIGALRM**：它能把阻塞在 futex 上的线程打断并执行处理器；
 * 而"靠函数插桩驱动"的 cgm_tick 一旦卡住就再也不被调用。
 * ============================================================ */
static void w_u64(int fd, unsigned long long v) { char b[24]; int n = 0; if (!v) b[n++] = '0';
    while (v) { b[n++] = (char)('0' + (v % 10)); v /= 10; } while (n) wraw(fd, &b[--n], 1); }

/* 把 /proc/self/task 下每个线程的 stat(名字/状态) 与 wchan(睡眠点) 抄出来 */
static void dump_tasks(int fd)
{
    int dfd = sys_open("/proc/self/task", 0x0000 | 0x10000 /*O_DIRECTORY*/, 0);
    if (dfd < 0) { wstr(fd, "--- /proc/self/task (open fail) ---\n"); return; }
    char buf[2048];
    long n;
    wstr(fd, "--- /proc/self/task (tid name state wchan) ---\n");
    while ((n = sc3(SYS_getdents64, dfd, (long)buf, (long)sizeof(buf))) > 0) {
        long off = 0;
        while (off < n) {
            /* struct linux_dirent64: ino(8) off(8) reclen(2) type(1) name[] */
            unsigned short reclen = *(unsigned short *)(buf + off + 16);
            char *nm = buf + off + 19;
            int is_num = (nm[0] >= '0' && nm[0] <= '9');
            if (is_num) {
                char path[96]; int k = 0;
                const char *a = "/proc/self/task/";
                while (*a) path[k++] = *a++;
                for (int i = 0; nm[i] && i < 12; i++) path[k++] = nm[i];
                const char *b2 = "/stat"; for (int i = 0; b2[i]; i++) path[k++] = b2[i];
                path[k] = 0;
                int t = sys_open(path, 0x0000, 0);
                if (t >= 0) {
                    char tb[256]; long tn = sc3(SYS_read, t, (long)tb, (long)sizeof(tb) - 1);
                    sys_close(t);
                    if (tn > 0) { tb[tn] = 0;
                        /* stat: pid (comm) state ... —— 取 comm 与 state */
                        long i = 0; while (i < tn && tb[i] != '(') i++;
                        long j = i + 1; while (j < tn && tb[j] != ')') j++;
                        char st = 0;
                        if (j + 2 < tn) st = tb[j + 2];
                        wraw(fd, nm, 0);
                        wstr(fd, "  "); wstr(fd, nm);
                        wstr(fd, " [");
                        if (i + 1 < j) wraw(fd, tb + i + 1, (unsigned)(j - i - 1));
                        wstr(fd, "] state=");
                        if (st) { char c = st; wraw(fd, &c, 1); } else wstr(fd, "?");
                    }
                }
                /* wchan */
                k = 0; a = "/proc/self/task/";
                while (*a) path[k++] = *a++;
                for (int i = 0; nm[i] && i < 12; i++) path[k++] = nm[i];
                b2 = "/wchan"; for (int i = 0; b2[i]; i++) path[k++] = b2[i];
                path[k] = 0;
                int w = sys_open(path, 0x0000, 0);
                if (w >= 0) {
                    char wb[128]; long wn = sc3(SYS_read, w, (long)wb, (long)sizeof(wb) - 1);
                    sys_close(w);
                    wstr(fd, " wchan=");
                    if (wn > 0) wraw(fd, wb, (unsigned)wn); else wstr(fd, "?");
                } else wstr(fd, " wchan=(open fail)");
                wstr(fd, "\n");
            }
            off += reclen;
        }
    }
    sys_close(dfd);
}

static void dump_stall(void)
{
    int fd = sys_open(CGM_DIAG_ROOT "/stall.txt", 0x0001 | 0x0040 | 0x0200 | 0x0100, 0644);
    if (fd < 0) return;
    unsigned m = now_ms();
    char b[256]; int n;
    n = vfmt(b, (int)sizeof(b),
             "=== CGM-DIAG STALL ===\nnow_ms=%u last_progress_ms=%u gap=%u frames=%u depth=%u\n",
             m, (unsigned)g_progress_ms, m - (unsigned)g_progress_ms, g_nframe, g_depth);
    wraw(fd, b, (unsigned)n);
    dump_callchain(fd);
    dump_tasks(fd);
    wstr(fd, "--- last 24 raw events (ms kind addr) ---\n");
    {
        unsigned total = g_rpos, cnt = total < CGM_RING_FRAMES ? total : CGM_RING_FRAMES;
        unsigned start = total - cnt, nc = cnt < 24 ? cnt : 24;
        for (unsigned i = cnt - nc; i < cnt; i++) {
            cgm_frame_t *f = &g_ring[(start + i) & (CGM_RING_FRAMES - 1)];
            n = vfmt(b, (int)sizeof(b), "  %u %s %08x\n", f->ms,
                     (f->meta & 1u) ? "EXIT" : "ENTER", (unsigned)f->addr);
            wraw(fd, b, (unsigned)n);
        }
    }
    wstr(fd, "--- /proc/self/maps ---\n");
    { int s2 = sys_open("/proc/self/maps", 0x0000, 0);
      if (s2 >= 0) { char t[4096]; long k2; while ((k2 = sc3(SYS_read, s2, (long)t, (long)sizeof(t))) > 0) wraw(fd, t, (unsigned)k2); sys_close(s2); } }
    wstr(fd, "=== END STALL ===\n");
    sys_close(fd);
    /* 同时在 trace.log 留一行，便于按时间轴对齐（信号上下文安全路径） */
    if (g_logfd >= 0) { cgm_log_put("  ## STALL detected -> stall.txt\n", 33); }
    g_stall_dumped = 1;
}

static void on_crash(int sig, siginfo_t *si, void *uc_)
{
    /* ★ R587：信号上下文无锁落盘（若锁空闲则借锁写出清零；锁忙直接 best-effort 写当前缓冲） */
    if (g_logfd >= 0 && g_logbuf_len > 0) {
        if (log_try_lock()) { cgm_log_flush_locked(); log_unlock(); }
        else { unsigned bl = g_logbuf_len; if (bl > CGM_LOGBUF_SZ) bl = CGM_LOGBUF_SZ; wraw(g_logfd, g_logbuf, bl); g_logbuf_len = 0; }
    }
    int fd = sys_open(CGM_DIAG_ROOT "/crash.txt", 0x0001 | 0x0040 | 0x0200 | 0x0100, 0644);
    char b[512]; int n;
    unsigned m = now_ms();
    if (fd >= 0) {
        n = vfmt(b, (int)sizeof(b),
                 "=== CGM-DIAG CRASH ===\nsignal=%d (%s)  si_code=%d  si_addr=%p  ms=%u\n"
                 "frames=%u depth=%u total=%u  si=%p uc=%p\n",
                 sig, signame(sig), si ? si->si_code : -1,
                 si ? si->si_addr : 0, m, g_nframe, g_depth, g_rpos,
                 (void *)si, uc_);
        wraw(fd, b, (unsigned)n);
        /* ★★★★★ R261：**先落"不依赖 ucontext"的证据**（调用链 / 函数轨迹 / maps / fd）。
         *   历史（两轮真机）：header 之后立刻二次崩溃 ⇒ 只有 114 B 的 crash.txt、
         *   frames.bin 0 字节。把脆弱段（解引用 ucontext）挪到最后，是最小代价换取
         *   "下次一定有调用链"。 */
        dump_callchain(fd);
        /* ★ R363（2026-12-03）：取消 frames.bin 崩溃时 dump（用户"取消无用日志"）。
         *   根因：dump_ring 一次写 786KB 环形 enter/exit，crash handler 里长时间阻塞，
         *   icube 看门狗 ≤2s killall → 半写 → FAT 目录项/数据簇不一致 → 用户反复报"写坏"。
         *   内容冗余：调用链 + last events 已由 crash.txt 完整覆盖，frames.bin 无用。 */
        wstr(fd, "--- /proc/self/maps ---\n");
        { int s = sys_open("/proc/self/maps", 0x0000, 0);
          if (s >= 0) { char t[4096]; long k; while ((k = sc3(SYS_read, s, (long)t, (long)sizeof(t))) > 0) wraw(fd, t, (unsigned)k); sys_close(s); } }
        wstr(fd, "--- /proc/self/fd ---\n");
        { int s = sys_open("/proc/self/fd", 0x0000 | 0x10000 /*O_DIRECTORY*/, 0);
          if (s >= 0) { char t[1024]; long k; while ((k = sc3(SYS_read, s, (long)t, (long)sizeof(t))) > 0) wraw(fd, t, (unsigned)k); sys_close(s); } }
        wstr(fd, "=== END SAFE BUNDLE (ucontext 段在其后) ===\n");
        /* 寄存器 */
        unsigned long pc = 0, lr = 0, sp = 0, fp = 0, cpsr = 0;
        unsigned long r[13];
        for (int i = 0; i < 13; i++) r[i] = 0;
        /* ★ R261：**用 si 作为 ucontext 可信的前提**。
         *   内核只有在 SA_SIGINFO 真正生效时才会同时填 siginfo 与 ucontext；
         *   若 si==NULL（= 本文件旧版 struct ksa 布局错、SA_SIGINFO 没生效的症状），
         *   uc_ 就是寄存器残值，解引用必二次崩溃 ⇒ 这种情况下宁可**不碰**。 */
        if (si && uc_) {
            ucontext_t *uc = (ucontext_t *)uc_;
            mcontext_t *mc = &uc->uc_mcontext;
            pc = (unsigned long)mc->arm_pc; lr = (unsigned long)mc->arm_lr;
            sp = (unsigned long)mc->arm_sp; fp = (unsigned long)mc->arm_fp;
            cpsr = (unsigned long)mc->arm_cpsr;
            for (int i = 0; i < 13; i++) r[i] = (unsigned long)mc->arm_r0 + 0; /* 占位，见下 */
            r[0] = (unsigned long)mc->arm_r0;  r[1] = (unsigned long)mc->arm_r1;
            r[2] = (unsigned long)mc->arm_r2;  r[3] = (unsigned long)mc->arm_r3;
            r[4] = (unsigned long)mc->arm_r4;  r[5] = (unsigned long)mc->arm_r5;
            r[6] = (unsigned long)mc->arm_r6;  r[7] = (unsigned long)mc->arm_r7;
            r[8] = (unsigned long)mc->arm_r8;  r[9] = (unsigned long)mc->arm_r9;
            r[10] = (unsigned long)mc->arm_r10; r[11] = fp; r[12] = (unsigned long)mc->arm_ip;
            n = vfmt(b, (int)sizeof(b),
                     "pc=%08lx lr=%08lx sp=%08lx fp=%08lx ip=%08lx cpsr=%08lx\n"
                     "r0=%08lx r1=%08lx r2=%08lx r3=%08lx\n"
                     "r4=%08lx r5=%08lx r6=%08lx r7=%08lx\n"
                     "r8=%08lx r9=%08lx r10=%08lx\n",
                     pc, lr, sp, fp, (unsigned long)mc->arm_ip, cpsr,
                     r[0], r[1], r[2], r[3], r[4], r[5], r[6], r[7], r[8], r[9], r[10]);
            wraw(fd, b, (unsigned)n);
            /* fp 链（ARM EABI：fp → [prev_fp, lr]） */
            wstr(fd, "--- fp chain ---\n");
            unsigned long f = fp;
            for (int i = 0; i < 64 && f >= 0x1000; i++) {
                unsigned long prev = *(volatile unsigned long *)f;
                unsigned long ret  = *(volatile unsigned long *)(f + 4);
                n = vfmt(b, (int)sizeof(b), "  [%2d] fp=%08lx ret=%08lx\n", i, f, ret);
                wraw(fd, b, (unsigned)n);
                if (prev <= f) break;
                f = prev;
            }
            /* 栈扫描兜底（无 fp 时也能给出候选返回地址） */
            wstr(fd, "--- stack scan (sp..sp+8K, 4B 对齐, 去重) ---\n");
            unsigned long seen[96]; int nseen = 0;
            for (unsigned long a = sp; a < sp + 8192 && nseen < 96; a += 4) {
                unsigned long v = *(volatile unsigned long *)a;
                if (v < 0x00008000ul || v > 0x0ffffffful) continue;
                int dup = 0;
                for (int k = 0; k < nseen; k++) if (seen[k] == v) { dup = 1; break; }
                if (dup) continue;
                seen[nseen++] = v;
                n = vfmt(b, (int)sizeof(b), "  %08lx\n", v);
                wraw(fd, b, (unsigned)n);
            }
        }
        wstr(fd, "=== END CRASH ===\n");
        sc3(SYS_fdatasync, fd, 0, 0);   /* R358：crash.txt 自身落盘（原仅有全局 SYS_sync） */
        sys_close(fd);
    }
    /* R340：先 sync 再死 —— 否则 trace.log/crash.txt 只在 vfat page cache 里，
     * 进程死后 icube ≤2s 重拉 rkgame、用户断电取卡 ⇒ 26 轮 crash.txt 0 字节的直接原因。
     * raw syscall，异步安全。 */
    sc3(SYS_sync, 0, 0, 0);
    /* 走默认动作：保留原始退出码语义（SIGSEGV ⇒ 139） */
    sc4(SYS_rt_sigaction, sig, 0, 0, 8);
    sc3(SYS_tgkill, (long)sc3(SYS_getpid, 0, 0, 0), (long)sc3(SYS_gettid, 0, 0, 0), sig);
    sc3(SYS_exit_group, 139, 0, 0);
}

/* ★ R303（2026-11-02）：定时器类信号的「记录 + 转发」处理器。
 *   **绝不吞掉**：记录一行 → 恢复默认动作 → 重发给自己（进程按原厂语义死）。
 *   目的：既留证据，又不改变被测对象的结局（诊断仪纪律：不能改变被测行为）。 */
static void on_timer_sig(int sig, siginfo_t *si, void *uc)
{
    char b[160]; int n = 0;
    n += vfmt(b + n, (int)sizeof(b) - n,
              "  ## SIGNAL sig=%d (%s) -> forward default action\n", sig, signame(sig));
    /* ★ R587：信号上下文无锁落盘（绝不自旋死等锁） */
    if (g_logfd >= 0 && g_logbuf_len > 0) {
        if (log_try_lock()) { cgm_log_flush_locked(); log_unlock(); }
        else { unsigned bl = g_logbuf_len; if (bl > CGM_LOGBUF_SZ) bl = CGM_LOGBUF_SZ; wraw(g_logfd, g_logbuf, bl); g_logbuf_len = 0; }
    }
    wraw(g_logfd, b, (unsigned)n);
    if (g_logfd >= 0) sc3(SYS_fdatasync, g_logfd, 0, 0);
    sc3(SYS_sync, 0, 0, 0);                             /* R340：转发前 page cache 落盘 */
    sc4(SYS_rt_sigaction, sig, 0, 0, 8);                 /* 恢复默认动作 */
    sc3(SYS_tgkill, (long)sc3(SYS_getpid, 0, 0, 0),
        (long)sc3(SYS_gettid, 0, 0, 0), sig);            /* 重发给自己 */
    sc3(SYS_exit_group, 139, 0, 0);                      /* 兜底 */
}

static void cgm_install_signals(void)
{
    /* ★★★★★ 2026-10-23（R261，**本轮最重要的修复**）：按**内核** ABI 排结构体。
     *
     * 症状（两轮真机同一指纹）：crash.txt 只有 114 B 的 header，
     *   内容 `si_code=-1  si_addr=0`，没有 pc/lr、没有 maps、没有 `=== END CRASH ===`；
     *   frames.bin / frames.snap.bin 都是 0 字节。
     * 按本文件 header 的打印逻辑 `si ? si->si_code : -1`，`si_code==-1`
     *   ⇒ **si 指针为 NULL** ⇒ 内核**没有**按 SA_SIGINFO 交付 siginfo。
     *
     * 根因：这里原来按 **glibc 用户态** 的 `struct sigaction` 布局填：
     *       handler(0)   sa_mask(4..11)   sa_flags(12)   sa_restorer(16)
     *   但本函数是**直接调 rt_sigaction 系统调用**（绕过 glibc 的转换层），
     *   内核 `struct rt_sigaction`（arch/arm/include/uapi/asm/signal.h）是：
     *       sa_handler(0)  sa_flags(4)  sa_restorer(8)  sa_mask(12..19)
     *   ⇒ 内核在偏移 4 读到的是 `sa_mask` 低 4 字节 = 0 ⇒ **SA_SIGINFO(4) 从未生效**
     *   ⇒ 内核按"普通 handler"调用：只保证 r0=信号号，r1/r2 是残值
     *   ⇒ 本函数收到 si=NULL、uc_=垃圾 ⇒ 旧代码在 `if (uc_)` 里解引用垃圾
     *      ⇒ 二次 SIGSEGV（SIGSEGV 处理期间被屏蔽 ⇒ 内核直接终止，不再写任何东西）
     *      ⇒ header 之后的寄存器/fp 链/栈扫描/环形缓冲/**maps** 全部丢失。
     *   与"vfmt 丢 \n"叠加，crash.txt 就退化成一行 114 B —— 判据被仪器吃掉。
     *
     * 修法：按**内核**布局排（handler / flags / restorer / mask），sigsetsize 仍传 8。
     * 判定标准（下一轮真机，硬门禁）：crash.txt 里必须出现非 0 的 `si=0x...`、
     *   `pc=`/`lr=`、`--- call chain ---` 与 `=== END CRASH ===`。 */
    struct ksa {
        void (*handler)(int, siginfo_t *, void *);   /* +0  */
        unsigned long sa_flags;                      /* +4  */
        void (*sa_restorer)(void);                   /* +8  */
        unsigned long sa_mask[2];                    /* +12 , **8 字节** */
    } sa;
    /* ★ 为什么 sa_mask 必须是 8 字节：内核 ARM 上 `sigset_t` = { unsigned long sig[2]; }
     *   （_NSIG_WORDS=2，64 个信号），而 `rt_sigaction` 的 sigsetsize 参数**必须**等于
     *   sizeof(sigset_t)（否则 EINVAL），因此内核会按 **8 字节** 从 +12 读 mask。
     *   若这里只放 4 字节，内核会读走栈上相邻的 4 字节垃圾当"处理期间要屏蔽的信号"
     *   ⇒ 可能恰好屏蔽 SIGSEGV/其它信号 ⇒ 处理函数行为不可预测（甚至无法重抛）。
     *   佐证（本轮 zig -S 汇编）：改前 mask 只 store 到 [sp,#28]；改后必须 store
     *   [sp,#28] 与 [sp,#32] 两处。 */
    sa.handler = on_crash;
    sa.sa_flags = 4 /*SA_SIGINFO*/;
    sa.sa_restorer = 0;
    sa.sa_mask[0] = 0; sa.sa_mask[1] = 0;
    int sigs[] = { 4, 6, 7, 8, 11, 5, 31, 15, 2 };
    for (unsigned i = 0; i < sizeof(sigs) / sizeof(sigs[0]); i++)
        sc4(SYS_rt_sigaction, sigs[i], (long)&sa, 0, 8);
    /* ★★★★★ R303（2026-11-02）：定时器类信号**记录但不吞**。
     *   R265 的做法是把 SIGALRM/SIGVTALRM/SIGPROF 全挂到 on_alarm（= 吞掉），
     *   以防「仪器自己误武装 ITIMER_VIRTUAL」导致自杀（第 6 轮那个坑）。
     *   但 R270 起 diag **默认不再武装任何定时器**（CGM_ALARM_MS=0），
     *   继续吞这三个信号只剩副作用：**若真正的杀手用它们杀进程，我们会把它
     *   伪装成「正常退出」，从而掩盖根因**。
     *   ⇒ R303：记录一行 → 恢复默认动作 → 重发该信号（进程按原厂语义死，
     *     证据留在 trace.log）。 */
    sa.handler = (void (*)(int, siginfo_t *, void *))on_timer_sig;
    sa.sa_flags = 4; sa.sa_restorer = 0; sa.sa_mask[0] = 0; sa.sa_mask[1] = 0;
    sc4(SYS_rt_sigaction, 14 /*SIGALRM*/,  (long)&sa, 0, 8);
    sc4(SYS_rt_sigaction, 26 /*SIGVTALRM*/, (long)&sa, 0, 8);
    sc4(SYS_rt_sigaction, 27 /*SIGPROF*/,   (long)&sa, 0, 8);
}

/* ---------------- 生命周期钩子 ---------------- */
void cgm_lifecycle(const char *ev, int code)
{
    if (g_booted < 2) { if (!g_booted) return; g_booted = 2; }
    char buf[300]; int n = 0;
    n += vfmt(buf + n, (int)sizeof(buf) - n, "  ## %s code=%d ms=%u frames=%u total=%u\n",
              ev, code, now_ms(), g_nframe, g_rpos);
    if (g_logfd >= 0) { cgm_log_put(buf, (unsigned)n); }
    /* ★ R332：退出/异常时把缓冲日志强制落盘，避免 64KB 缓冲里的尾部证据丢失 */
    cgm_log_flush();
    sc3(SYS_sync, 0, 0, 0);   /* R340：page cache 也落盘 */
    /* ★ R363：frames.bin 生命周期 dump 也取消（与崩溃 handler 同理，786KB 写风暴元凶） */
}

/* cgm_tick 需要被外面调用（--wrap 的 io 事件里） */
void cgm_tick_public(void);
void cgm_tick_public(void) { cgm_tick(); }

/* 计数器入口（给 wrap 用） */
void cgm_bump(const char *nm);
void cgm_bump(const char *nm) { ctr(nm); }

/* ============================================================
 * 语义探针（R261）—— 把"判定输入本身"写进 trace.log
 *
 * 背景（为什么要加）：前两轮真机只拿到 IO 序列，于是只能靠"读了多少字节、seek 到哪"
 * 去反推语义，结果连续出现**错误推断**（把"CD 全表扫描 6 条"读成"没有匹配"、
 * 再去猜 key2 与文件名 XOR）。这类推断每错一次就要多烧一轮真机。
 * 探针把三件事直接落盘，一次真机即可定案：
 *   ① 谁在打开哪个 zip、OpenZipU 返回什么、调用者是谁；
 *   ② unzLocateFile 每个候选名的**真实字节**（hex + ASCII）与比较结果；
 *   ③ key2 的当前 28 字节 —— 这个全局是 zip 子系统的总开关（EoCD 搜索/三处 magic/
 *      文件名 XOR 都读它），而它在 .bss、我方源码里**没有任何写入者**，
 *      真机值来源一直未定（GAP G1）。直接读出来，比再猜十轮便宜。
 * 纪律：仅在 -DCGM_DIAG_TRACE_ZIP 的诊断版编译进来 ⇒ 交付版与工厂同构。
 * ============================================================ */
extern unsigned char key2[28];    /* 工厂 .bss @0x3E190C（factory_image.S 的 .set 别名） */

static void hexn(char *o, const unsigned char *p, int n, int maxn)
{
    static const char *H = "0123456789abcdef";
    if (n > maxn) n = maxn;
    for (int i = 0; i < n; i++) { *o++ = H[p[i] >> 4]; *o++ = H[p[i] & 15]; }
    *o = 0;
}
static void ascn(char *o, const unsigned char *p, int n, int maxn)
{
    if (n > maxn) n = maxn;
    for (int i = 0; i < n; i++) {
        unsigned char c = p[i];
        *o++ = (c >= 0x20 && c < 0x7f) ? (char)c : '.';
    }
    *o = 0;
}

/* ★ R266：UI 主循环心跳（只由 ReadJoystick 调用）。卡死判定以它为准。 */
void cgm_probe_tick(void)
{
    /* ★ R269：UI 循环"每轮耗时"。第 8 轮实测约 400 ms/轮（10 轮 / 4 s），
     *   而工厂级 UI 应 ~50 Hz ⇒ 必须知道时间花在哪一段，否则只能猜。
     *   delta > 30 ms 才记（正常轮 <20 ms），避免刷屏。 */
    g_progress_ms = g_ms;
    g_stall_dumped = 0;     /* 恢复正常后允许下一次卡死再 dump */
}

void cgm_probe_io(int tag, unsigned a, unsigned b)
{
    if (g_lvl <= CGM_LVL_OFF || g_logfd < 0) return;
    cgm_putline("IOEV", "tag=%c a=0x%08x b=0x%08x", tag, a, b);
}

void cgm_probe_zip(const char *path, void *handle, const void *retaddr)
{
    if (g_lvl <= CGM_LVL_OFF || g_logfd < 0) return;
    char k[64];
    /* ★ R356（2026-12-03）：key2 打印从 16B 扩到 28B 全量。
     *   铁证：真机第 31 轮 trace.log 有 23 条 ZIPOPEN 行（本探针是真机可达），
     *   但只打 [0..15]；而 key2[16..27]（LFH 签名槽 + 文件名 XOR 密钥）正是
     *   root.dat（WQW 容器）能否解析的真值来源——这个真机真值从未被抓过。
     *   shim 的 key2log 通道在真机不可达（启动链 icube.sh 无 LD_PRELOAD），
     *   故扩此探针是唯一真机可达的抓取通道。 */
    hexn(k, key2, 28, 28);
    cgm_putline("ZIPOPEN", "path=%s hz=%p caller=%p key2[0..27]=%s",
                path ? path : "(null)", handle, retaddr, k);
}

void cgm_probe_scd(unsigned long uSizeFile, unsigned long uBackRead,
                   unsigned int uReadSize, unsigned long central_pos,
                   unsigned long tag)
{
    if (g_lvl <= CGM_LVL_OFF || g_logfd < 0) return;
    cgm_putline("SCD", "tag=%lx uSizeFile=%lu uBackRead=%lu uReadSize=%u central_pos=%lu",
                tag, uSizeFile, uBackRead, uReadSize, central_pos);
}

void cgm_probe_cmp(int idx, const char *got, int gotlen,
                   const char *want, int cmp, const void *retaddr)
{
    if (g_lvl <= CGM_LVL_OFF || g_logfd < 0) return;
    char gh[80], ga[48];
    hexn(gh, (const unsigned char *)got, gotlen, 24);
    ascn(ga, (const unsigned char *)got, gotlen, 24);
    cgm_putline("ZIPNAME", "idx=%d want=\"%s\" got=\"%s\" hex=%s cmp=%d caller=%p",
                idx, want ? want : "(null)", ga, gh, cmp, retaddr);
}

/* ============================================================
 * -finstrument-functions 的两个回调
 *
 * ★ 本文件**必须**用 `-finstrument-functions-exclude-file-list` 排除掉
 *   （tools/build_diag.sh 已这么做），否则这两个函数自己会被插桩 ⇒ 无限递归。
 *   这里再显式加 no_instrument_function，双保险。
 * ============================================================ */
__attribute__((no_instrument_function))
void __cyg_profile_func_enter(void *this_fn, void *call_site)
{
    cgm_frame_enter((uint32_t)(uintptr_t)this_fn, (uint32_t)(uintptr_t)call_site);
}

__attribute__((no_instrument_function))
void __cyg_profile_func_exit(void *this_fn, void *call_site)
{
    (void)call_site;
    cgm_frame_exit((uint32_t)(uintptr_t)this_fn);
}
