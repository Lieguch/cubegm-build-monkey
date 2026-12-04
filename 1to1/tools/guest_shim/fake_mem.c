/* fake_mem.c — 假硬件 shim（LD_PRELOAD，armhf；**两侧 guest 用同一份**）
 *
 * 目的
 * ---------------------------------------------------------------
 * 让被测程序在 qemu 里能走得更深。实测的浅窗口成因（工厂源码 0xba1c sunxi_gpio_init）：
 *
 *     __fd = open("/dev/mem", O_RDWR);
 *     if (__fd < 0) return (void*)1;        // ← qemu/runner 上没有 /dev/mem ⇒ 就此返回（实测）
 *     CRU   = mmap(NULL, 0x400 , RW, SHARED, __fd, 0x20000000);
 *     GRF   = mmap(NULL, 0x2000, RW, SHARED, __fd, 0x20008000);
 *     GPIO0 = mmap(NULL, 0x4000, RW, SHARED, __fd, 0x2007c000);
 *     GPIO1 = mmap(NULL, 0x4000, RW, SHARED, __fd, 0x20080000);
 *     GPIO2 = mmap(NULL, 0x4000, RW, SHARED, __fd, 0x20084000);
 *     … 读/写 CRU+0xf0、GRF+0xa8、GRF+200（A20 风格寄存器）
 *
 * `InitJoystick()` 拿到非 0 后打印 `Failed to initialize GPIO`，随后**无条件**调
 * `InitRFJoystick()`，其中 `*(u32*)(GPIO2 + 4) |= 8` 而 `GPIO2 == NULL` ⇒ SIGSEGV。
 * 于是两侧的可观测窗口都只有 13 行 stdout，"等价"很浅。
 *
 * 做法（三个措施，判据都刻意收窄）
 * ---------------------------------------------------------------
 * ⓪ `constructor`：**栈投毒**（把 SP 下方约 96 KiB 填成固定模式），让"未初始化读"在
 *    两侧得到**同一个确定值**。否则两份二进制因栈帧布局不同（实测帧 0x10C vs 0x20），
 *    未初始化读必然不同 ⇒ 假差异把门禁打红（详见第 ③ 节长注释）。
 *    ★ 实现用**递归帧**填（每层 4 KiB × 24 层），**不做**「SP 减去一个大偏移再写」——
 *      后者在 qemu-user 下会写到未映射区，实测把 guest 打成启动即 SIGSEGV（两侧 stdout 0 行）。
 * ① `open/open64/openat`：只把**设备节点**重定向到 `/dev/zero`
 *    （白名单前缀：/dev/mem、/dev/fb、/dev/dri、/dev/input、/dev/sunxi、/dev/disp、
 *      /dev/cedar、/dev/spi、/dev/i2c）。其余路径（setting.xml / menu.log / *.so …）原样转发。
 *    为什么是 /dev/zero：O_RDONLY/O_RDWR 都能打开、读回 0、且可 mmap ⇒
 *    「文件存在但设备是空的」——正是我们想要的"假硬件"语义。
 * ② `mmap`：物理寄存器映射（MAP_SHARED + 可写 + 偏移 ≥ 4 MiB）改送**匿名零页**。
 *    寄存器读回 0、写入落在自己的页里 ⇒ 两侧完全一致，差分有效性不受影响。
 *
 * 判据（避免误伤正常文件映射）：
 *     fd >= 0  &&  (flags & MAP_SHARED)  &&  (prot & PROT_WRITE)  &&  off >= 0x00400000
 *
 * ★ 关键：只拦 mmap 是不够的 —— `open("/dev/mem")` 先失败，mmap 根本走不到（实测踩到）。
 * ★ 全部用**系统调用**实现（不经 dlsym/RTLD_NEXT）：少一层依赖，且与 glibc 版本无关。
 *   ARM EABI 的 `mmap2` 以**页**为单位传偏移（__NR_mmap2 = 192）。
 * ★ 不拦截 `ioctl`：让 ioctl 照常失败（ENOTTY），由被测程序自己的错误分支处理 ——
 *   两侧一致；而"伪造 ioctl 成功"会把未初始化的结构体交给程序，反而引入不确定性。
 *
 * 注意
 * ---------------------------------------------------------------
 * 本 shim **不进交付产物**：只在 qemu 行为采集时经 `LD_PRELOAD` 注入（由包装脚本用
 * qemu 的 `-E` 传给 **guest**；绝不能 export 到宿主 —— qemu 自己是 x86_64 宿主程序，
 * 宿主 ld.so 见到 armhf 的 .so 会直接崩，实测两侧 exit=129、零输出）。
 * 且**工厂侧与重建侧加载同一份**，保证差分是"同一环境下比实现"。
 */
#define _GNU_SOURCE
/* ---- LFS 重命名免疫（2026-10-08，R164）--------------------------------------
 * 根因（云端 arm-linux-gnueabihf-gcc 14.2 / glibc 2.29 实测定位）：
 *   `_GNU_SOURCE` 令 glibc `features.h` 定义 `__USE_FILE_OFFSET64`，进而
 *   `fcntl.h` 把 `open` 以 `__REDIRECT(open, ..., open64)` 声明、`stdio.h` 把
 *   `fopen` 以 `__REDIRECT(fopen, ..., fopen64)` 声明 ⇒ 我们在源里**同时**定义
 *   `open`+`open64` / `fopen`+`fopen64` 时，`open`/`fopen` 被改名为 `open64`/`fopen64`，
 *   与紧随其后的真实 `open64`/`fopen64` 定义撞名，汇编期
 *   `Error: symbol `open64' is already defined`（单变量实验：两两组合里
 *   `open+open64` 与 `fopen+fopen64` 必复现，`open+fopen64`、`open64+fopen` 不复现）。
 *   注：glibc 通过 `__REDIRECT` 导出的符号名仍是 `open64`（guest 侧 PLT/dlsym 可见），
 *   故拦截语义不因本 undef 而削弱。
 * 修法（最小侵入）：在**任何** include 之前 undef 掉驱动重命名的两个宏，
 * 保留 `_GNU_SOURCE` 的其余扩展（`__USE_GNU`/`__USE_MISC`/`__USE_LARGEFILE64` 仍在）。
 * 编译验证：`sh tools/probe_lfs.sh`（云端）→ BUILD_OK，导出符号 open/open64/fopen/fopen64 四具全。
 */
#undef _FILE_OFFSET_BITS
#undef _TIME_BITS
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <ucontext.h>
#include <unistd.h>

/* ★ 弱引用 `dladdr`：只用于「真崩溃现场点名 pc 属于哪个库的哪个函数」。
 *   故意**不** `#include <dlfcn.h>`、也不 `-ldl` —— 用弱符号 + 自定义同布局结构体，
 *   保证链接期零依赖风险（zig 的 arm-linux-gnueabihf 目标不一定自带 libdl 导入库）。
 *   运行时若未解析则为 NULL，调用点已判空。 */
extern int dladdr(const void *addr, void *info) __attribute__((weak));

#ifndef __NR_mmap2
#define __NR_mmap2 192
#endif
#ifndef SYS_openat
#define SYS_openat __NR_openat
#endif
#ifndef AT_FDCWD
#define AT_FDCWD (-100)
#endif

#define PHYS_OFF_MIN 0x00400000UL     /* 低于此偏移视为普通文件映射，原样转发 */

/* SFC（SPI Flash 控制器）寄存器页的物理偏移 —— 见 ② 段长注释 */
#define SFC_REG_OFF  0x10208000UL
#define SFC_REG_MIN  0x400u          /* SFC 寄存器区长度（sfc_init 映射 0x400）*/

/* ---- ① 设备节点重定向 ------------------------------------------------ */
static const char *const DEV_PREFIX[] = {
    "/dev/mem", "/dev/fb", "/dev/dri", "/dev/input",
    "/dev/sunxi", "/dev/disp", "/dev/cedar", "/dev/spi", "/dev/i2c",
    NULL
};

static const char *redirect_dev(const char *path)
{
    int i;
    if (path == NULL) {
        return NULL;
    }
    if (strncmp(path, "/dev/", 5) != 0) {
        return NULL;
    }
    for (i = 0; DEV_PREFIX[i] != NULL; i++) {
        if (strncmp(path, DEV_PREFIX[i], strlen(DEV_PREFIX[i])) == 0) {
            return "/dev/zero";
        }
    }
    return NULL;
}

static int raw_openat(const char *path, int flags, mode_t mode)
{
    return (int)syscall(SYS_openat, AT_FDCWD, path, flags, mode);
}
/* ---- ①b 场景 F：`/dev/input/jsN` 输入事件注入（`CGM_INPUT_HEX`）------------------
 * 动机（2026-09-19 第 48 轮）：
 *   shim 把 `/dev/input/*` 统一重定向到 `/dev/zero` ⇒ `ReadUSBJoy()` 的
 *   `read(fd,buf,8)` 读回 8 个**零**字节 ⇒ `type=0`（既非 JS_EVENT_BUTTON(1)
 *   也非 JS_EVENT_INIT(2)）⇒ 函数直接 `return` 旧值 ⇒ **菜单永远收不到输入**。
 *   实测后果：场景 E 我们虽已"活着"（M7 首次达成），但 stdout 停在
 *   `... js0 Opened!` 之后再无动作；`mui` 模块（42 函数 / 70396 B = 重构量 57%）
 *   **一次都没被驱动过** ⇒ 观测窗口卡在这里。
 *
 * 做法（最小侵入，刻意不碰 read/write）：
 *   只改 `open` 这一条路径 —— 命中 `/dev/input/js<N>` 且启用注入时，
 *   不再重定向到 `/dev/zero`，而是造一个**内存 fd**（`memfd_create`），
 *   预置事件字节流后 `lseek` 回 0 再返回。
 *   ⇒ guest 侧读语义 100% 原生（读到 EOF 返回 0），**不需要拦 read**，
 *     也不会像拦 read 那样牵扯 stdio 内部（本项目已踩过 stdio 再入的坑）。
 *
 * 事件格式（`struct js_event`，8 字节，小端）：
 *   [0..3] time(u32)   [4..5] value(s16)   [6] type(u8)   [7] number(u8)
 *   type: 1 = JS_EVENT_BUTTON, 2 = JS_EVENT_INIT
 *   例 —— 点按 button 0 一次（按下 + 松开）：
 *     `0000000001000100` = value=1,type=1,number=0  ⇒ 按下
 *     `0000000000000100` = value=0,type=1,number=0  ⇒ 松开
 *
 * 纪律：
 *   · 只在 `CGM_INPUT_HEX` 非空时生效（**默认关**）—— 与其它探针同规矩；
 *     探针只出现在一侧就会污染行为门禁（本项目实测过一次）。
 *   · 两侧共用同一份 shim ⇒ 差分公平。
 *   · `access()` 一并接管（guest 确实导入了它）—— 否则"真实文件系统里
 *     `/dev/input/jsN` 是否存在"会成为流程走不走到 open 的隐藏变量。 */
static int g_inject_on;
/* ★ 2026-10-21（R229）：512 → 8192。原 512 B 只够 64 个 js_event，实测在 `mui_menu`
 *   初始化（LoadSetting/LoadConfig/InitFont/LoadMenuLog + 第 100 行预热 ReadJoystick）
 *   阶段就被消费殆尽 ⇒ 主循环读到 EOF ⇒ `joy_key_tmp` 恒 0、按键"注入成功但无效果"。
 *   8192 B = 1024 个事件，足以覆盖初始化 + 主循环窗口。 */
static unsigned char g_ev[8192];
static int g_ev_len;
/* `CGM_INPUT_FILL=<字节数>`：把事件流**循环填充**到该长度后再交给 guest。
 *   0（默认）= 原样给出（读尽即 EOF ⇒ `ReadUSBJoy` 返回旧值 ⇒ 等价"保持最后状态"）。
 *   例：事件流 = 一个"按下+松开"周期（16 B），FILL=65536 ⇒ 4096 个周期
 *   ⇒ 按键活动覆盖整个运行窗口，而不是只在启动瞬间闪一下。 */
static int g_ev_fill;

/* ★ 2026-09-19 改进：`access` 的接管**必须限定编号**。
 *   第一版让所有 `/dev/input/jsN` 都返回可读 ⇒ guest 认为 4 个手柄全在线
 *   （实测 `open(js-inject)` 出现 js0/js1/js2/js3），而**真机只插 1 个手柄**
 *   ⇒ 这本身就是一处与真机不符的偏差，会让"四设备都在线"这个假象进入差分。
 *   现由 `CGM_INPUT_JS`（默认 "0"）指定哪些编号在线；其余编号 `access` 照常失败，
 *   等价于"该手柄没插" ⇒ guest 走它自己的"设备不存在"分支。 */
static unsigned g_js_enable = 1u;      /* bit N = jsN 在线；默认仅 js0 */

static int js_index(const char *p)
{
    if (p == NULL) {
        return -1;
    }
    if (strncmp(p, "/dev/input/js", 13) != 0) {
        return -1;
    }
    if (p[13] < '0' || p[13] > '9') {
        return -1;
    }
    if (p[14] != '\0') {
        return -1;
    }
    return (int)(p[13] - '0');
}

static int is_js_path(const char *p)
{
    return js_index(p) >= 0;
}

static int make_input_fd(void)
{
    int fd = -1;
#ifdef SYS_memfd_create
    fd = (int)syscall(SYS_memfd_create, "cgi_js", 0u);
#endif
    if (fd < 0) {
        fd = raw_openat("/tmp/.cgi_js_events", O_RDWR | O_CREAT | O_TRUNC, 0600);
    }
    if (fd < 0) {
        return -1;
    }
    if (g_ev_len > 0) {
        int target = (g_ev_fill > g_ev_len) ? g_ev_fill : g_ev_len;
        int written = 0;
        while (written < target) {
            /* + 按 g_ev 原样写一轮（不足 target 时继续，形成循环） */
            const unsigned char *p = g_ev;
            int left = g_ev_len;
            if (target - written < left) {
                left = target - written;      /* 最后一段只写需要的部分 */
            }
            while (left > 0) {
                ssize_t w = write(fd, p, (size_t)left);
                if (w <= 0) {
                    (void)lseek(fd, 0, SEEK_SET);
                    return fd;
                }
                p += (int)w;
                left -= (int)w;
                written += (int)w;
            }
        }
        (void)lseek(fd, 0, SEEK_SET);
    }
    return fd;
}

static int parse_int(const char *s)
{
    int v = 0;
    if (s == NULL) {
        return 0;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (int)(*s - '0');
        s++;
    }
    return v;
}

static void parse_input_hex(const char *h)
{
    unsigned v = 0;
    int have = 0;
    if (h == NULL) {
        return;
    }
    for (; *h != '\0' && g_ev_len < (int)sizeof(g_ev); h++) {
        int c = (int)(unsigned char)*h;
        int d;
        if (c >= '0' && c <= '9') {
            d = c - '0';
        } else if (c >= 'a' && c <= 'f') {
            d = c - 'a' + 10;
        } else if (c >= 'A' && c <= 'F') {
            d = c - 'A' + 10;
        } else {
            continue;
        }
        v = (v << 4) | (unsigned)d;
        if (++have == 2) {
            g_ev[g_ev_len++] = (unsigned char)v;
            v = 0;
            have = 0;
        }
    }
    if (g_ev_len >= 8) {
        g_inject_on = 1;
    } else {
        g_ev_len = 0;
    }
}


/* ---- ②c 场景 E：`.zip` 打开瞬间**重新断言** key2 ---------------------------------
 * 动机（单变量定位"写入者"）：
 *   · 已知 `unzlocal_SearchCentralDir` 比对的是 `key2[0..7]`，而 `key2` 在 BSS（初值 0）；
 *   · 场景 B（constructor 里注入正确字节）会区分两种世界：
 *       行为仍不变 ⇒ 有代码在 constructor 之后把它覆写 = **存在写入者**；
 *       行为改变   ⇒ 无写入者，窗口直接打开。
 *   · 若存在写入者，本开关把写入时刻**推到 last moment**（打开 .zip 之前一瞬）：
 *       行为改变 ⇒ 写入发生在 constructor 与 zip-open 之间（写入者被夹到极窄窗口内）；
 *       行为仍不变 ⇒ 写入发生在 open 之后（下一次实验只需再往后推）。
 *   ★ 只在 `CGM_KEY2_HOOK=1` 时生效；两侧共用同一 shim ⇒ 差分依旧公平。 */
static int g_key2_hook, g_key2_hook_logged, g_key2_hits;

/* ★ 本段位于 `note` 的正式定义（更靠后）之前 ⇒ 必须先给前置声明，
 *   否则 zig/cc 报 "call to undeclared function 'note'"（实测就是这个错）。 */
static void key2log_write(const char *buf, unsigned int n);
static void note(const char *fmt, ...);

/* ★★ R348（2026-12-03）：key2 真值表 = **单一事实源**（seed 与 re-assert 共用，
 *   消除旧版"两处各写一份、互相覆写"的分叉——真机真值来自第 30 轮 trace.log:87 的
 *   ZIPOPEN 探针：key2[0..15]=504b050657515701504b010257515702）。
 *   [16..27]：真机日志无探针记录。按 R170 期已证约束填标准签名
 *   （[16..19]=PK\3\4 LFH / [20..23]=PK\1\2 CD）——【未实测假设，单变量实验登记】。 */
static const unsigned char cgm_key2_truth[28] = {
    0x50, 0x4b, 0x05, 0x06,   /* [0..3]   PK\5\6  EOCD      —— 真机真值 */
    0x57, 0x51, 0x57, 0x01,   /* [4..7]   WQW\1             —— 真机真值 */
    0x50, 0x4b, 0x01, 0x02,   /* [8..11]  PK\1\2  中央目录  —— 真机真值 */
    0x57, 0x51, 0x57, 0x02,   /* [12..15] WQW\2             —— 真机真值 */
    0x50, 0x4b, 0x03, 0x04,   /* [16..19] PK\3\4  LFH 标准签名 —— 真机真值（第32轮 ZIPOPEN 铁证） */
    0x57, 0x51, 0x57, 0x03,   /* [20..23] WQW\3 —— ★ 真机真值（第32轮 key2[0..27]=504b0506 57515701
     *   504b0102 57515702 504b0304 57515703 e5 000000）。
     *   ★ R354 的"四槽对称"假设被真机证伪：真机是【非对称】——[16..19]=PK\3\4（标准 zip LFH 比对）
     *   与 [20..23]=WQW\3（WQW 容器 LFH 比对）各管一路，CheckCoherencyGet 里两个槽分别比对。
     *   此前 [20..23] 一直填 PK\1\2 ⇒ root.dat（LFH=WQW\3）比对失败 ⇒ ZR_NOTFOUND。 */
    0xE5, 0x00, 0x00, 0x00    /* [24]     WQW 文件名 XOR 密钥 —— 真机真值（第32轮=0xE5，本地铁证同）
     *   [25..27]=00 0000（真机真值） */
};

static void key2_assert(void)
{
    volatile unsigned char *p = (volatile unsigned char *)(unsigned long)0x003E190Cu;
    int i;
    for (i = 0; i < 28; i++) {
        p[i] = cgm_key2_truth[i];
    }
}

static int is_zip_path(const char *path)
{
    size_t n;
    if (path == NULL) {
        return 0;
    }
    n = strlen(path);
    return (n >= 4 && path[n - 4] == '.' && path[n - 3] == 'z'
            && path[n - 2] == 'i' && path[n - 1] == 'p');
}

/* ---- ②d I/O 轨迹（`CGM_IO_TRACE=1`）：**自证探针可达** -------------------------------
 * 为什么必须有（本轮实测教训）：
 *   场景 E 里 `key2 re-assert on open(...)` 一行都没打印，而我们**无法判断**
 *   "是钩子没生效" 还是 "zip 根本不经过这个拦截点"。按技能铁律 100/101：
 *   **任何"探针没输出"都必须能自证探针本身可达**，否则结论无效、白烧一轮 CI。
 * 做法：把 shim 看到的**每一个**文件打开（open/open64/openat/fopen64/fopen）连同结果
 *   打到 stderr（上限 48 条）。有这条轨迹，就能一眼看出 zip 走的是哪条路径。 */
static int g_io_trace, g_io_trace_n;

static void io_trace(const char *fn, const char *path, int rc)
{
    if (!g_io_trace || g_io_trace_n >= 48) {
        return;
    }
    g_io_trace_n++;
    note("[shim] io #%02d %-8s rc=%-4d %s%s\n", g_io_trace_n, fn, rc,
         (path != NULL) ? path : "(null)",
         (path != NULL && is_zip_path(path)) ? "   ◀ ZIP" : "");
}

static void key2_hook_try(const char *path)
{
    if (!g_key2_hook || !is_zip_path(path)) {
        return;
    }
    /* ★ R362（2026-12-03）：删除 R355f 的动态改写——那是基于"四槽对称"错误假设的补救，
     *   **被第 32 轮真机真值证伪**。真机 key2[0..27] =
     *   504b0506 57515701 504b0102 57515702 | 504b0304 57515703 | e5 000000
     *   即 **[16..19]=PK\3\4 恒定、[20..23]=WQW\3 恒定**，不随容器类型动态切换。
     *   正确做法 = seed 恒写真值表（cgm_key2_truth，R362 已改对 [20..23]=WQW\3），
     *   这里不再按 path 覆盖任何槽位。 */
    key2_assert();
    g_key2_hits++;
    if (g_key2_hook_logged < 6) {
        volatile unsigned char *p = (volatile unsigned char *)(unsigned long)0x003E190Cu;
        /* ★ R355：扩到 28B 全量——每次 open zip 即打印，不依赖崩溃；真机抓 [25..27] 唯一通道
         *   ★ R355c：同时写 _diag/shim_key2.log（真机 stderr 不可达，见 key2log_write 注释） */
        {
            char kb[160]; unsigned int kn = 0;
            const char *h = "0123456789abcdef";
            static const char hdr[] = "K2B28 ";
            int qi;
            for (qi = 0; qi < (int)sizeof(hdr)-1; qi++) kb[kn++] = hdr[qi];
            for (qi = 0; qi < 28; qi++) {
                kb[kn++] = h[(p[qi] >> 4) & 15];
                kb[kn++] = h[p[qi] & 15];
            }
            kb[kn++] = '\n';
            key2log_write(kb, kn);
            note("[shim] key2 re-assert on open(%s) -> 28B[0..27]="
                 "%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x"
                 " %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x\n",
                 path, (unsigned)p[0], (unsigned)p[1], (unsigned)p[2], (unsigned)p[3],
                 (unsigned)p[4], (unsigned)p[5], (unsigned)p[6], (unsigned)p[7],
                 (unsigned)p[8], (unsigned)p[9], (unsigned)p[10], (unsigned)p[11],
                 (unsigned)p[12], (unsigned)p[13], (unsigned)p[14], (unsigned)p[15],
                 (unsigned)p[16], (unsigned)p[17], (unsigned)p[18], (unsigned)p[19],
                 (unsigned)p[20], (unsigned)p[21], (unsigned)p[22], (unsigned)p[23],
                 (unsigned)p[24], (unsigned)p[25], (unsigned)p[26], (unsigned)p[27]);
        }
        g_key2_hook_logged++;
    }
}

/* ---- strcmp 轨迹（CGM_STRCMP_TRACE=1）：工厂 zip 遍历判决探针 -------------------
 * 为什么需要（2026-10-09 R169）：C5 里工厂 find ui.cfg/menu.raw fail 而 rebuild 全找到，
 * 而 strace 只能看到 syscall 层——stdio 缓冲把 fseek 全部掩盖（实测两侧 llseek 序列
 * 3 次 vs 6 次+读，但无法细分到 entry 级）。工厂遍历 CD 的最后一步是
 * `unzStringFileNameCompare(...,1)` = `strcmp(current, target)` ⇒ 拦它就能看到
 * 工厂读出的每个 filename 字节。gdb batch 断点在 qemu gdbstub 下两次不稳（R168），
 * 拦截层是更便宜且不会被时序坑的路。
 * ★ 公平性：两侧同一 shim、同一开关 ⇒ 差分公平；只打「两个参数都是 ≤40 字节可见串」
 *   的调用，避免把无关 strcmp（长串/二进制）打成噪声。
 * ★ 架构同 fopen 拦截：constructor 预解析真 strcmp（strcmp 是热路径，
 *   绝不在拦截体内首次 dlsym）。
 * ★ dlsym 的弱声明定义在本文件更靠后的 fopen 段；为让本段（位置更靠前）可用，
 *   把「弱声明 + RTLD_NEXT 宏」上移到这里（后面的 fopen 段重复声明同一弱符号
 *   是合法的——weak 声明可重复，不会产生新符号或类型冲突）。 */
__attribute__((weak)) extern void *dlsym(void *handle, const char *symbol);
#ifndef SHIM_RTLD_NEXT
#define SHIM_RTLD_NEXT ((void *)-1l)
#endif

static int g_strcmp_trace, g_strcmp_n;
static int (*g_real_strcmp)(const char *, const char *);

static void shim_resolve_strcmp(void)
{
    if (dlsym != NULL && g_real_strcmp == NULL) {
        g_real_strcmp = (int (*)(const char *, const char *))dlsym(SHIM_RTLD_NEXT, "strcmp");
    }
}

static int str_is_printable_short(const char *s)
{
    int n = 0;
    if (s == NULL) return 0;
    while (s[n] != '\0') {
        unsigned char c = (unsigned char)s[n];
        if (c < 0x20 || c > 0x7e) return 0;
        n++;
        if (n > 40) return 0;
    }
    return n > 0;
}

int strcmp(const char *a, const char *b)
{
    int r;
    if (g_real_strcmp == NULL) {
        /* 未解析（理论上不会——constructor 已预解析）：退化为朴素实现，
         * 与 glibc strcmp 对可见 ASCII 的结果一致。 */
        const unsigned char *ua = (const unsigned char *)a;
        const unsigned char *ub = (const unsigned char *)b;
        r = 0;
        while (ua[r] != '\0' && ua[r] == ub[r]) r++;
        r = (int)ua[r] - (int)ub[r];
    } else {
        r = g_real_strcmp(a, b);
    }
    if (g_strcmp_trace == 0) {
        const char *e = getenv("CGM_STRCMP_TRACE");
        g_strcmp_trace = (e && e[0]) ? 1 : 0;
    }
    if (g_strcmp_trace && g_strcmp_n < 512) {
        /* ★ R169 判决扩展：不过滤「可见性」——filename 可能被 key2[0x18] XOR 成
         *   不可见字节（写入者假说），%s 打印会出乱码/NUL 截断。
         *   改为「短串（≤40B 且前 8 字节无 NUL）即记，用 %02x hex 首字节」。
         *   可见串照常用 %s（保持可读）；含不可见字节的串打 hex 前缀。 */
        int sa = str_is_printable_short(a);
        int sb = str_is_printable_short(b);
        int len_ok = 0;
        int i;
        for (i = 0; i < 8; i++) {
            if (a == NULL || a[i] == '\0') { len_ok = (a != NULL); break; }
        }
        if (a != NULL && a[0] == '\0') len_ok = 0;
        if (len_ok) {
            for (i = 0; i < 8; i++) {
                if (b == NULL || b[i] == '\0') break;
            }
        }
        if (sa && sb) {
            g_strcmp_n++;
            if (g_strcmp_n <= 64
                || a[0]=='u' || a[0]=='m' || a[0]=='f' || a[0]=='s' || a[0]=='t' || a[0]=='g'
                || b[0]=='u' || b[0]=='m' || b[0]=='f' || b[0]=='s' || b[0]=='t' || b[0]=='g') {
                note("[shim] strcmp #%02d \"%s\" vs \"%s\" -> %d\n", g_strcmp_n, a, b, r);
            }
        } else if (sa != sb && (sa || sb)) {
            /* 一侧可见一侧乱码 —— 判决性：用 hex 打乱码侧前 8 字节 */
            const char *bad = sa ? b : a;
            const char *good = sa ? a : b;
            g_strcmp_n++;
            note("[shim] strcmp #%02d MIXED good=\"%s\" bad=hex[%02x %02x %02x %02x %02x %02x] -> %d\n",
                 g_strcmp_n, good,
                 (unsigned char)bad[0], (unsigned char)bad[1], (unsigned char)bad[2],
                 (unsigned char)bad[3], (unsigned char)bad[4], (unsigned char)bad[5], r);
        }
    }
    return r;
}

static int open_impl(const char *path, int flags, va_list ap)
{
    mode_t mode = 0;
    const char *tgt;

    if (flags & (O_CREAT | O_TMPFILE)) {
        mode = (mode_t)va_arg(ap, int);
    }
    key2_hook_try(path);
    /* ★ 场景 F：**在线**的 js 设备改为"事件源 fd"，绕开 /dev/zero 重定向 */
    if (g_inject_on) {
        int ji = js_index(path);
        if (ji >= 0 && (g_js_enable & (1u << ji)) != 0u) {
            int jrc = make_input_fd();
            io_trace("open(js-inject)", path, jrc);
            return jrc;
        }
    }
    tgt = redirect_dev(path);
    {
        int rc = raw_openat(tgt != NULL ? tgt : path, flags, mode);
        io_trace("open", path, rc);
        return rc;
    }
}

int open(const char *path, int flags, ...)
{
    va_list ap;
    int rc;
    va_start(ap, flags);
    rc = open_impl(path, flags, ap);
    va_end(ap);
    return rc;
}

int open64(const char *path, int flags, ...)
{
    va_list ap;
    int rc;
    va_start(ap, flags);
    rc = open_impl(path, flags, ap);
    va_end(ap);
    return rc;
}

/* ---- ③b `access` 接管（仅 js 设备）----------------------------------------------
 * guest 的 `.dynsym` 里**确实导入了 `access`**（GLIBC_2.4）⇒ 可拦。
 * 目的：把"`/dev/input/jsN` 是否存在"从**宿主文件系统状态**变成**显式可控**——
 *   否则 access 失败会直接 return（连 open 都走不到），而它在 CI runner 上是否
 *   存在属于环境细节，不该参与判定（本项目铁律：沙箱输入必须显式可控）。 */
int access(const char *path, int mode)
{
    /* 只有**在线的** js 编号才"可读"；其余照常失败 ⇒ 等价于"该手柄没插" */
    {
        int ji = js_index(path);
        if (g_inject_on && ji >= 0 && (g_js_enable & (1u << ji)) != 0u) {
            return 0;
        }
    }
#ifdef SYS_access
    return (int)syscall(SYS_access, path, mode);
#else
    return (int)syscall(SYS_faccessat, AT_FDCWD, path, mode, 0);
#endif
}


/* ---- ②e `fopen`/`fopen64` 拦截（本轮补的关键缺口）--------------------------------
 * 实测事实：`rkgame` 的动态导入**同时含 `open` 与 `fopen`**，而 zip 读法（反编译里的
 * `lufseek`/`luftell`/`lufread`）走的是 **stdio 层（`FILE*`）**。
 * glibc 的 `fopen` **内部用隐藏符号调 `open64`，不走 PLT** ⇒ 我们原来的
 * `open`/`openat` 拦截点**根本不经过** ⇒ 场景 E 的 `.zip` 重断言钩子静默失效
 * （stderr 里 0 条 `re-assert`，而 stderr 本身是好的）。
 * ⇒ 必须直接拦截 `fopen`/`fopen64` 才能拿到"打开 .zip 的前一瞬间"。
 *
 * 链接策略（避免给 shim 增加硬依赖）：
 *   ① 弱声明 `dlsym`，可用则取 `RTLD_NEXT` 下的真 `fopen`（语义 100% 一致）；
 *   ② 取不到就退化为 `open(path, mode→flags) + fdopen(fd, mode)`（只覆盖常见的
 *      r/w/a 与 `+`、`b`、`x` 组合；本场景只读为主，风险可控）。
 */
/* 弱声明已在 strcmp 段前置（weak 可重复声明） */
__attribute__((weak)) extern void *dlsym(void *handle, const char *symbol);
#ifndef SHIM_RTLD_NEXT
#define SHIM_RTLD_NEXT ((void *)-1l)
#endif

static int mode_to_flags(const char *mode)
{
    int fl;
    char c0 = (mode != NULL) ? mode[0] : 'r';
    int plus = (mode != NULL && strchr(mode, '+') != NULL);
    if (c0 == 'w') {
        fl = plus ? (O_RDWR | O_CREAT | O_TRUNC) : (O_WRONLY | O_CREAT | O_TRUNC);
    } else if (c0 == 'a') {
        fl = plus ? (O_RDWR | O_CREAT | O_APPEND) : (O_WRONLY | O_CREAT | O_APPEND);
    } else {
        fl = plus ? O_RDWR : O_RDONLY;
    }
    if (mode != NULL && strchr(mode, 'x') != NULL) {
        fl |= O_EXCL;
    }
    return fl;
}

static FILE *(*g_real_fopen)(const char *, const char *);
static FILE *(*g_real_fopen64)(const char *, const char *);
static int g_fopen_chain = 1;      /* 1=dlsym(RTLD_NEXT) 真 fopen；2=强制 open+fdopen */
static int g_in_fopen;             /* 重入保护：绝不在链式调用里递归进自己 */

/* ---- ②f `/proc/bus/input/devices` 合成（CGM_USB_VID/PID/VER）----------------------
 * 动机（R247）：`GetInputInfo` 用 fopen 读 /proc/bus/input/devices，取 `I:` 行的
 *   Vendor/Product/Version 与 `H:` 行里的 jsN，再拿这三个值去 joystick.zip 里找
 *   `<vid>_<pid>_<ver>` / `<vid>_<pid>` 表。
 *   qemu 的 js0 是 virtio 设备（0002:0013），原厂 joystick.zip 里没有该条目，
 *   而我们**不愿重写原厂 zip**（实测重写后解析会卡死/失效）。
 *   ⇒ 由 shim 直接让 guest 看到"原厂手柄"（默认 20bc:5500:0111，正是
 *     `cubegm/20bc_5500_0111` 那份真表），zip 一个字节都不改。
 * 解析格式（get_from_line @0xbf9c 逐行核对）：
 *   `I: Bus=<dec> Vendor=%x Product=%x Version=%x`
 *   `H: Handlers=...` 且该行含 "js0"
 * ★ 只在 CGM_USB_VID 设定时生效（默认关，行为一字不变）。 */
static char g_devs_file[64];
static int  g_devs_on;

static int path_eq(const char *a, const char *b)
{
    while (*a && *a == *b) { a++; b++; }
    return *a == 0 && *b == 0;
}

static void build_input_devs(void)
{
    const char *vid = getenv("CGM_USB_VID");
    const char *pid = getenv("CGM_USB_PID");
    const char *ver = getenv("CGM_USB_VER");
    char buf[256];
    int n, fd, i, len;
    if (vid == NULL || pid == NULL) return;
    if (ver == NULL || *ver == 0) ver = "0111";
    n = snprintf(buf, sizeof buf,
        "I: Bus=0003 Vendor=%s Product=%s Version=%s\n"
        "N: Name=\"Gamepad\"\n"
        "P: Phys=\nS: Sysfs=/devices/virtual/input/input0\n"
        "U: Uniq=\n"
        "H: Handlers=js0 event0\n"
        "B: PROP=0\nB: EV=1b\nB: KEY=7cdb000000000000 0 0 0 0\n",
        vid, pid, ver);
    if (n <= 0 || n >= (int)sizeof buf) return;
    strcpy(g_devs_file, "/tmp/_cgm_input_devices");
    fd = (int)syscall(SYS_openat, AT_FDCWD, g_devs_file,
                      O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (fd < 0) { g_devs_file[0] = 0; return; }
    len = n;
    i = 0;
    while (i < len) {
        long w = syscall(SYS_write, fd, buf + i, (size_t)(len - i));
        if (w <= 0) break;
        i += (int)w;
    }
    syscall(SYS_close, fd);
    if (i == len) {
        g_devs_on = 1;
        note("[shim] 合成 /proc/bus/input/devices：%s:%s:%s（joystick.zip 不改）\n", vid, pid, ver);
    }
}


/* constructor 阶段**预解析**真 fopen：决不在 fopen 内部第一次调 dlsym
 * （dlsym 自身可能 malloc/触发符号解析，从 fopen 内部首次进入风险不可控）。 */
static void shim_resolve_fopen(void)
{
    if (dlsym != NULL) {
        if (g_real_fopen == NULL) {
            g_real_fopen = (FILE *(*)(const char *, const char *))dlsym(SHIM_RTLD_NEXT, "fopen");
        }
        if (g_real_fopen64 == NULL) {
            g_real_fopen64 = (FILE *(*)(const char *, const char *))dlsym(SHIM_RTLD_NEXT, "fopen64");
        }
    }
}

/* ★ R369b：000.dat 的 FILE*（fopen 记录 → fread 循环熔断识别），及"正在打开 000.dat"标志 */
static FILE *g_bigfp = NULL;
static int g_open_big = 0;

static FILE *shim_fopen_impl(const char *path, const char *mode, int is64)
{
    FILE *(*real_fn)(const char *, const char *);
    FILE *fp;
    int fd;

    /* ★ R369b：记下 000.dat 的 FILE*，供 fread 循环熔断识别目标文件 */
    if (path && strstr(path, "000.dat")) g_open_big = 1;
    if (g_in_fopen) {                       /* 递归 ⇒ 直接走最底层的 open+fdopen */
        fd = raw_openat(path, mode_to_flags(mode), 0644);
        return (fd < 0) ? NULL : fdopen(fd, mode);
    }
    g_in_fopen = 1;
    if (g_devs_on && path_eq(path, "/proc/bus/input/devices")) path = g_devs_file;
    key2_hook_try(path);
    real_fn = is64 ? g_real_fopen64 : g_real_fopen;
    if (g_fopen_chain == 1 && real_fn != NULL) {
        fp = real_fn(path, mode);
        io_trace(is64 ? "fopen64" : "fopen", path, fp ? 0 : -1);
        (void)mode;
        g_in_fopen = 0;
        if (g_open_big && fp) { g_bigfp = fp; g_open_big = 0; }
        return fp;
    }
    fd = raw_openat(path, mode_to_flags(mode), 0644);
    if (fd < 0) {
        io_trace(is64 ? "fopen64*" : "fopen*", path, -1);
        g_in_fopen = 0;
        return NULL;
    }
    fp = fdopen(fd, mode);
    if (fp == NULL) {
        (void)syscall(SYS_close, fd);
    }
    io_trace(is64 ? "fopen64*" : "fopen*", path, fp ? 0 : -1);
    g_in_fopen = 0;
    if (g_open_big && fp) { g_bigfp = fp; g_open_big = 0; }
    return fp;
}

FILE *fopen(const char *path, const char *mode)
{
    return shim_fopen_impl(path, mode, 0);
}

FILE *fopen64(const char *path, const char *mode)
{
    return shim_fopen_impl(path, mode, 1);
}

/* ---- fseek 轨迹（CGM_FSEEK_TRACE=1）：工厂 GoToFirst 的 pos 现形 -----------------
 * 为什么需要（2026-10-09 R169）：strcmp 探针证明工厂 unzLocateFile 从未进入比对循环
 * （377 条 strcmp 零 zip filename）；strace 证明 open 后无 CD 读 syscall（4K stdio
 * 缓冲把 [0x4B8A30,EOF) 全覆盖 ⇒ CD 读缓冲命中不可见）。工厂 GoToFirst 失败的
 * pos_in_central_dir 到底是多少，只剩 `fseek`（lufseek 的底座）能回答。
 * ★ 只记 offset<10MB 且 whence 有效的调用；上限 64 条。 */
static int g_fseek_trace, g_fseek_n;
static int (*g_real_fseek)(FILE *, long, int);

static void shim_resolve_fseek(void)
{
    if (dlsym != NULL && g_real_fseek == NULL) {
        g_real_fseek = (int (*)(FILE *, long, int))dlsym(SHIM_RTLD_NEXT, "fseek");
    }
}

int fseek(FILE *f, long off, int whence)
{
    int r;
    if (g_real_fseek == NULL) {
        /* 底层回退：用 lseek 系统调用实现（glibc fseek 语义近似；
         * 本探针路径只在 constructor 前 dlsym 失败才会走到，正常不触发）。 */
        r = (int)syscall(
#ifdef SYS_lseek
            SYS_lseek
#else
            __NR_lseek
#endif
            , 0, off, whence);
    } else {
        r = g_real_fseek(f, off, whence);
    }
    if (g_fseek_trace == 0) {
        const char *e = getenv("CGM_FSEEK_TRACE");
        g_fseek_trace = (e && e[0]) ? 1 : 0;
    }
    if (g_fseek_trace && g_fseek_n < 64 && off >= 0 && off < 10000000
        && (whence == 0 || whence == 1 || whence == 2)) {
        g_fseek_n++;
        note("[shim] fseek #%02d off=%ld whence=%d -> %d\n", g_fseek_n, off, whence, r);
    }
    return r;
}

/* ---- fread 轨迹（CGM_FREAD_TRACE=1）：工厂 CD 首entry 读取失败点现形 ---------------
 * 为什么需要（2026-10-09 R169 终局定位）：fseek 探针证明工厂成功 seek 到 CD 起点
 * (0x4B8ABC) 与 EoCD (0x4B8CDB)，但首 entry 读取后立即放弃（current_file_ok=0，
 * strcmp 探针 377 条零 zip filename 互锁）。GCFI 内所有字段读取都走 lufread→fread
 * ⇒ 拦 fread 就能看到「读了几个字节、返回了几个」。 */
static int g_fread_trace, g_fread_n;
static size_t (*g_real_fread)(void *, size_t, size_t, FILE *);

static void shim_resolve_fread(void)
{
    if (dlsym != NULL && g_real_fread == NULL) {
        g_real_fread = (size_t (*)(void *, size_t, size_t, FILE *))dlsym(SHIM_RTLD_NEXT, "fread");
    }
}

size_t fread(void *buf, size_t size, size_t n, FILE *f)
{
    size_t r;
    /* ★ R369b（2026-12-04）：循环熔断 v2.1 —— 只断 **000.dat** 的读（修正 v2 无差别断全部文件的错误）。
     *   铁证：v2 用 `CGM_FREAD_EOF_AT=50` 全局计数 ⇒ setting.xml/ui_cn 也读不到 ⇒
     *   程序崩在 diag 起 trace 之前（ZIPNAME=0，EXIT=139）。
     *   设计：__wrap_fopen 命中 000.dat 时记下 FILE*（g_bigfp）；fread 只对 g_bigfp 计数，
     *   第 N 次读起返回 0（EOF）⇒ lufread herr=1 ⇒ getLong/Short 非 OK ⇒ 循环退出。
     *   其它文件（ui_cn/setting.xml/root.dat）不受影响。 */
    static int eof_at = -1;
    static unsigned long n_bigread = 0;
    if (eof_at < 0) {
        const char *e = getenv("CGM_BIGREAD_EOF_AT");
        eof_at = (e && *e) ? atoi(e) : 0;
    }
    if (eof_at > 0 && g_bigfp != NULL && f == g_bigfp && ++n_bigread >= (unsigned long)eof_at) {
        note("[shim] R369b bigread-EOF n=%lu (循环熔断)\n", n_bigread);
        return 0;   /* EOF：0 元素 */
    }
    if (g_real_fread == NULL) {
        /* 回退：直接 syscall 读（语义近似，正常不触发） */
        r = (size_t)syscall(
#ifdef SYS_read
            SYS_read
#else
            __NR_read
#endif
            , 0, buf, size * n);
    } else {
        r = g_real_fread(buf, size, n, f);
    }
    if (g_fread_trace == 0) {
        const char *e = getenv("CGM_FREAD_TRACE");
        g_fread_trace = (e && e[0]) ? 1 : 0;
    }
    if (g_fread_trace && g_fread_n < 256 && n <= 8 && size <= 8192) {
        g_fread_n++;
        note("[shim] fread #%02d size=%u n=%u -> %u\n",
             g_fread_n, (unsigned)size, (unsigned)n, (unsigned)r);
    }
    return r;
}

int openat(int dirfd, const char *path, int flags, ...)
{
    mode_t mode = 0;
    const char *tgt;

    if (flags & (O_CREAT | O_TMPFILE)) {
        va_list ap;
        va_start(ap, flags);
        mode = (mode_t)va_arg(ap, int);
        va_end(ap);
    }
    key2_hook_try(path);
    /* 只有 AT_FDCWD + 绝对路径才做重定向；相对目录一律原样转发 */
    tgt = (dirfd == AT_FDCWD) ? redirect_dev(path) : NULL;
    {
        int rc = (tgt != NULL) ? raw_openat(tgt, flags, mode)
                              : (int)syscall(SYS_openat, dirfd, path, flags, mode);
        io_trace("openat", path, rc);
        return rc;
    }
}

/* ---- ③ SFC（SPI Flash 控制器）设备仿真 -------------------------------
 *
 * 目标：让 `spi_driver_init()` 的 flash 校验和通过（它返回非 0 时，main() 才会继续走
 *       `UpdateROM → ShareMemCreat → XintiaoThread → main_Menu()` —— 菜单，重建量最大的一块）。
 *
 * 为什么必须做「**有状态设备**」而不是「一块静态内存页」：
 *   · 读循环是 `*param_3 = g_sfc_reg[0x42]`（**同一个地址**反复读）
 *     ⇒ 静态页每次返回同一个字 ⇒ 缓冲区内容必然 4 字节周期；
 *   · 校验和是 `buf[k] == (KY[k] ^ v_k) + buf[k+0xc0]`，其中 KY（工厂 .rodata @0x002dee30
 *     的 24 字节 = "aXDT8kluSPu6PvHIV2JhA1V4"）实测**不是** 4 字节周期
 *     （KY[8]=0x53 vs KY[12]=0x50）⇒ 静态页下**数学上不可能通过**。
 *     （已用「766 KiB 栈投毒」反证那两个值不是随机栈垃圾，而是被写过的确定性内存。）
 *   ⇒ 唯一出路是逐字返回不同数据 ⇒ 需要**每次寄存器访问都能插手**。
 *
 * 做法：把 SFC 寄存器页设成 PROT_NONE，用 SIGSEGV 处理器按设备语义应答：
 *   · 写 0x100（reg[0x40]，低16位=opcode、位16..29=字节数）⇒ 记录"这条命令"并复位 FIFO
 *   · 写 0x104（reg[0x41]）= 地址                        ⇒ 记录"读/写哪个地址"
 *   · 读 0x108（reg[0x42]）= 数据寄存器 ⇒ 每次返回 FIFO 的**下一个字**（逐字变化）
 *   · 读 0x020（reg[8]）= 状态：位16..20 = 当前可读字数（真实 FIFO 语义）
 *   · 读 0x010（reg[4]）= 忙标志：**恒 0**（"立刻空闲"，否则上层会空转 10000 次 usleep）
 *   · 其余寄存器读写走影子数组（等价于"写下去没反应"的假外设）
 *
 * "这片 flash 里存的内容"由 sfc_dev_prepare() 按 (opcode, addr) 决定：
 *   0x9f   @ —      → 芯片 ID {0x0b, 0x00, 0x18}（0x0b 让原厂走上它的 W25Q 分支）
 *   0x485a @0x194   → 16 字节：前 8 = KY[0..7]、后 8 = 0
 *                     ⇒ 代码算出 UniqueID[k] = buf[k] ^ buf[k+8] = KY[k]
 *   0x4848 @0x100   → 全 0 ⇒ 打印 `ROM Size:01000000 CRC32:0000 Update time:1980-0-0 0:0:0`
 *   0x4848 @0x000   → 256 字节，**按校验和方程反解**（见下）
 *   其它            → 全 0
 *
 * ★ 反解（不硬编码结果，全部由 KY 现算，避免抄错）：
 *     校验和：buf[k] == (KY[k] ^ v_k) + buf[k+0xc0]
 *             v_k = UniqueID[k] = KY[k]      (k < 8)
 *             v_k = buf[k-8]                 (k >= 8)
 *     令 buf[0xc0..0xd7] = 0（+0 项消失），于是
 *             k = 0..7  : buf[k] = KY[k] ^ KY[k]     = 0
 *             k = 8..15 : buf[k] = KY[k] ^ buf[k-8]  = KY[k]
 *             k = 16..23: buf[k] = KY[k] ^ KY[k-8]
 *
 * ★ 两侧加载**同一份** shim ⇒ 拿到同一片"假 flash" ⇒ 差分依然公平（设备是环境，不是实现）。
 * ★ 回退开关：`CGM_SFC_MODE=seed` 退回旧的"静态种子页"行为（便于不改代码排查）。
 */
#define SFC_OFF_BUSY   0x010u    /* reg[4]  忙标志（读恒 0）*/
#define SFC_OFF_STATUS 0x020u    /* reg[8]  状态：位 16..20 = 可读字数 */
#define SFC_OFF_STAT2  0x024u    /* reg[9]  状态2 */
#define SFC_OFF_CMD    0x100u    /* reg[0x40] 低16=opcode、位16..29=字节数 */
#define SFC_OFF_ADDR   0x104u    /* reg[0x41] 地址 */
#define SFC_OFF_DATA   0x108u    /* reg[0x42] 数据寄存器（FIFO）*/

/* 工厂 .rodata @0x002dee30 的 24 字节校验密钥表（逐字节取自工厂镜像）*/
static const unsigned char KY[24] = {
    0x61, 0x58, 0x44, 0x54, 0x38, 0x6b, 0x6c, 0x75,
    0x53, 0x50, 0x75, 0x36, 0x50, 0x76, 0x48, 0x49,
    0x56, 0x32, 0x4a, 0x68, 0x41, 0x31, 0x56, 0x34
};

static volatile unsigned char *g_sfc_base;      /* 设备页基址（0 = 未装配）*/
static unsigned int g_sfc_pagelen;              /* 受保护长度（按页取整）*/
static int g_sfc_mode_device = 1;               /* 1 = 设备仿真；0 = 旧静态种子 */

static unsigned char g_shadow[SFC_REG_MIN];     /* 其它寄存器影子 */
static unsigned char g_pay[256];                 /* 当前请求的"flash 内容" */
static unsigned int  g_pay_len;                  /* 有效字节数（0 = 无限 0）*/
static unsigned int  g_pay_pos;
static unsigned int  g_pay_zero = 1;
static unsigned int  g_prepared;
static unsigned int  g_opcode;
static unsigned int  g_addr;
static unsigned int  g_reqlen;
static unsigned long g_faults, g_cmds, g_unhandled;
static int           g_logged;
static int           g_mode_ready;
/* ★ 场景 B（key2 注入）是否启用 —— 崩溃现场探针要用它决定是否回读 key2。 */
static int           g_key2_seeded;

/* 前置声明（定义在后面的段落里）*/
static void note(const char *fmt, ...);
static void key2log_write(const char *buf, unsigned int n);
static void sfc_seed(void *p, size_t len);

static void sfc_dev_prepare(void)
{
    unsigned int i;

    if (g_prepared) {
        return;
    }
    g_prepared = 1;
    g_pay_pos  = 0;
    g_pay_zero = 1;                 /* 默认：无限 0（不耗尽，避免上层空转等待）*/
    g_pay_len  = 0;

    if (g_opcode == 0x009f) {                       /* JEDEC ID */
        g_pay_zero = 0;
        g_pay[0] = 0x0b;                            /* 让原厂走 "id == 0x0b" 分支 */
        g_pay[1] = 0x00;
        g_pay[2] = 0x18;                            /* => FlashSize = 0x1000000 */
        g_pay[3] = 0x00;
        g_pay_len = 4;
    } else if (g_opcode == 0x485a) {                /* 读 UniqueID（16 字节）*/
        g_pay_zero = 0;
        for (i = 0; i < 8; i++) {
            g_pay[i] = KY[i];                       /* => UniqueID[k] = KY[k] */
        }
        for (i = 8; i < 16; i++) {
            g_pay[i] = 0;
        }
        g_pay_len = 16;
    } else if (g_opcode == 0x4848 && g_addr == 0x0000) {
        g_pay_zero = 0;
        memset(g_pay, 0, sizeof(g_pay));
        for (i = 0; i < 8; i++) {
            g_pay[i] = (unsigned char)(KY[i] ^ KY[i]);          /* = 0 */
        }
        for (i = 8; i < 24; i++) {
            g_pay[i] = (unsigned char)(KY[i] ^ g_pay[i - 8]);   /* 反解出来的键 */
        }
        g_pay_len = 256;                            /* buf[0xc0..0xd7] 保持 0 */
    }
    /* 其它（含 0x4848 @0x100）：全 0 ⇒ 打印行与原窗口一致 */

    /* ★★ 实验开关 `CGM_SFC_PATTERN=<hex 字节>`：把**所有** SFC 读载荷统一填成该字节。
     *   要判定的问题：崩溃现场实测 key2 被写成 `00 00 00 00 00 7d 1e 47`（既不是我们注入的
     *   签名、也不是上面任何一种 KY 派生载荷）⇒ 必须先确定「key2 的内容来自哪里」。
     *   判据：若 key2 变成该字节的重复 ⇒ **链路 = SFC 读 → key2**（沙箱修法 = 仿真正确的
     *   security 载荷）；若 key2 不变 ⇒ 来源与 SFC 无关，改用「写陷阱」定位写入者。
     *   ★ 两侧共用同一份 shim、同一取值 ⇒ 差分公平。 */
    {
        const char *sp = getenv("CGM_SFC_PATTERN");
        /* ★ 只覆盖**数据读**：0x9f(芯片ID) 与 0x485a(UniqueID) 必须保持真实，
         *   否则 spi_driver_init 会走错分支（0xC7 不在 {0x85,0x0b,0xc8,0x20} 里）⇒ 根本走不到 zip。 */
        if (sp != NULL && sp[0] != '\0' && g_opcode != 0x009f && g_opcode != 0x485a) {
            unsigned int v = 0, k = 0;
            while (sp[k] != '\0' && k < 8) {
                char c = sp[k]; unsigned int d;
                if (c >= '0' && c <= '9') d = (unsigned int)(c - '0');
                else if (c >= 'a' && c <= 'f') d = (unsigned int)(c - 'a' + 10);
                else if (c >= 'A' && c <= 'F') d = (unsigned int)(c - 'A' + 10);
                else break;
                v = (v << 4) | d; k++;
            }
            if (k > 0) {
                for (i = 0; i < sizeof(g_pay); i++) g_pay[i] = (unsigned char)v;
                g_pay_zero = 0;
                g_pay_len = 256;
            }
        }
    }
    if (g_logged < 24) {
        note("[shim] sfc cmd op=0x%04x addr=0x%06x len=%u -> payload=%s(%u B)\n",
             g_opcode, g_addr, g_reqlen,
             g_pay_zero ? "zeros" : "flash", g_pay_len);
        g_logged++;
    }
}

static unsigned int sfc_fifo_avail(void)
{
    unsigned int rem;

    if (!g_prepared || g_pay_zero) {
        return 16;                  /* 无限 0：永远"有得读" */
    }
    rem = g_pay_len - g_pay_pos;
    return rem == 0 ? 0 : ((rem + 3) / 4 > 16 ? 16 : (rem + 3) / 4);
}

static unsigned long sfc_fifo_next(unsigned int size)
{
    unsigned long v = 0;
    unsigned int i;

    sfc_dev_prepare();
    for (i = 0; i < size; i++) {
        unsigned char b = 0;
        if (g_pay_pos < g_pay_len) {
            b = g_pay[g_pay_pos++];
        }
        v |= (unsigned long)b << (8 * i);
    }
    return v;
}

static unsigned long sfc_dev_read(unsigned int off, unsigned int size)
{
    unsigned int wi = off >> 2, shift = (off & 3u) * 8u;
    unsigned long w = 0, v = 0;
    unsigned int i;

    if (wi == (SFC_OFF_DATA >> 2)) {
        return sfc_fifo_next(size);     /* 数据寄存器：按本次访问宽度推进 FIFO */
    }
    /* ★ 必须按「寄存器字 + 字节偏移」应答：实测重建侧读状态用的是
     *   `ldrh r1,[r0,#34]`（reg[8] 的**上半字** = 可读字数）与 `ldrb r1,[r0,#34]`，
     *   而不是整字读 0x20。只认精确偏移会让这些访问拿到 0 ⇒ FIFO 永远"没数据" ⇒ 上层空转超时。*/
    switch (wi) {
        case SFC_OFF_BUSY >> 2:   w = 0; break;                                   /* 忙标志：恒 0 */
        case SFC_OFF_STATUS >> 2: w = (unsigned long)sfc_fifo_avail() << 16; break;
        case SFC_OFF_STAT2 >> 2:  w = 0; break;
        default:
            if (wi < sizeof(g_shadow) / 4u) {
                w = (unsigned long)g_shadow[wi * 4]
                  | ((unsigned long)g_shadow[wi * 4 + 1] << 8)
                  | ((unsigned long)g_shadow[wi * 4 + 2] << 16)
                  | ((unsigned long)g_shadow[wi * 4 + 3] << 24);
            }
            break;
    }
    w >>= shift;
    for (i = 0; i < size && i < 4u; i++) {
        v |= ((w >> (8 * i)) & 0xffu) << (8 * i);
    }
    return v;
}

static void sfc_dev_write(unsigned int off, unsigned long val, unsigned int size)
{
    unsigned int i;

    if (off == SFC_OFF_CMD) {                       /* 新命令：复位 FIFO */
        g_opcode   = (unsigned int)(val & 0xffffu);
        g_reqlen   = (unsigned int)((val >> 16) & 0x3fffu);
        g_prepared = 0;
        g_pay_pos  = 0;
        g_cmds++;
        return;
    }
    if (off == SFC_OFF_ADDR) {
        g_addr = (unsigned int)val;
        return;
    }
    if ((unsigned long)off + size <= (unsigned long)sizeof(g_shadow)) {
        for (i = 0; i < size; i++) {
            g_shadow[off + i] = (unsigned char)((val >> (8 * i)) & 0xffu);
        }
    }
}

/* --- 寄存器取/存：用**具名字段**（不按结构布局做指针算术，跨 ABI 更安全）--- */
static void regs_load(mcontext_t *m, unsigned long *R)
{
    R[0]  = m->arm_r0;   R[1]  = m->arm_r1;   R[2]  = m->arm_r2;   R[3]  = m->arm_r3;
    R[4]  = m->arm_r4;   R[5]  = m->arm_r5;   R[6]  = m->arm_r6;   R[7]  = m->arm_r7;
    R[8]  = m->arm_r8;   R[9]  = m->arm_r9;   R[10] = m->arm_r10;
    R[11] = m->arm_fp;   R[12] = m->arm_ip;   R[13] = m->arm_sp;
    R[14] = m->arm_lr;   R[15] = m->arm_pc;
}

static void regs_store(mcontext_t *m, const unsigned long *R)
{
    m->arm_r0 = R[0];   m->arm_r1 = R[1];   m->arm_r2 = R[2];   m->arm_r3 = R[3];
    m->arm_r4 = R[4];   m->arm_r5 = R[5];   m->arm_r6 = R[6];   m->arm_r7 = R[7];
    m->arm_r8 = R[8];   m->arm_r9 = R[9];   m->arm_r10 = R[10];
    m->arm_fp = R[11];  m->arm_ip = R[12];  m->arm_sp = R[13];
    m->arm_lr = R[14];  m->arm_pc = R[15];
}

/* ============================================================
 * ★ 运行期 MMIO 访存 trace（门禁用；PLAN-DECISIVE.md §2.1 支柱 A）
 *
 * 为什么能"看到宽度"：设备页被设成 PROT_NONE ⇒ 每次寄存器访问都陷入
 * sfc_fault ⇒ 处理器从 m->arm_pc 取故障指令并解码出 size / 方向 / 偏移。
 * 本函数只负责把**已经解出来的量**落成一行文本。
 *
 * 用途：与工厂在同环境各跑一次，逐项对拍 ⇒
 *   · 宽度窄化（我们的 w=2 vs 工厂 w=4）—— 本轮真机 SIGBUS 的根因类型
 *   · 顺序颠倒（先读后写 vs 先写后读）
 *   · 偏移越界（访问了工厂从不访问的偏移）
 * 全部**一次列全**，不必"崩一个看一个"。
 *
 * 门控：CGM_MMIO_TRACE=1（默认关，避免污染既有场景的事件流）
 * ============================================================ */
static int g_mmio_tr_on = -1;
static unsigned long g_mmio_seq;

static void mmio_trace(unsigned int off, unsigned int size, int is_read, unsigned long pc)
{
    if (g_mmio_tr_on < 0) {
        const char *e = getenv("CGM_MMIO_TRACE");
        g_mmio_tr_on = (e && e[0]) ? 1 : 0;
    }
    if (!g_mmio_tr_on) return;
    g_mmio_seq++;
    note("MMIO seq=%lu off=0x%x w=%u dir=%s pc=0x%08lx\n",
         g_mmio_seq, off, size, is_read ? "R" : "W", pc);
}

/* ============================================================
 * ★★ 严格设备模式（CGM_MMIO_STRICT=1）：把"真机的总线约束"搬进沙箱
 *
 * 为什么必须有它（这是"每轮一次上机"的**结构性成因 #2**，见 ROUTE-DECISION.md §一）：
 *   真机上 SFC 寄存器区只接受 **32 位**访问；做 16 位访问 ⇒ **SIGBUS(7)**
 *   （实测 PC = `sfc_init+0x6c` = `ldrh r1,[r0,#0x2c]`）。
 *   而本 shim 此前**刻意容忍**窄访问（`sfc_dev_read` 的注释写着"重建侧读状态用的是
 *   `ldrh r1,[r0,#34]`"⇒ 按字节偏移应答，好让 guest 走得更深）。
 *   ⇒ 后果：**真机判死的缺陷，沙箱里判活** ⇒ 每次判定只能真机往返一次。
 *
 * 做法（类级，不是抽样）：本函数挂在**所有已解码设备访问路径的唯一咽喉点**
 *   `mmio_access()` 上——即 LDM/STM、半字/字节、单寄存器 三组的共同出口。
 *   宽度 < 下限 ⇒ 复刻设备行为：**交付 SIGBUS**（`signal(SIGBUS,SIG_DFL); raise(SIGBUS);`）。
 *
 * 开关与下限（都可调，默认关以免污染既有场景）：
 *   CGM_MMIO_STRICT=1        启用
 *   CGM_MMIO_MIN_WIDTH=4     最小合法宽度（真机 SFC 为 4）
 *
 * ★ 判据的双向要求（防"放宽/收紧各自作弊"）：
 *   · 修复前产物（`build/_prewidth.rebuilt.elf`）**必须**在此模式下 SIGBUS
 *     ⇒ 证明装置真的能复现真机缺陷；
 *   · 当前交付产物**必须**不报 violation ⇒ 证明修复在沙箱里可验证。
 *   两条都成立，才允许把结论写成"根因已修"，不必再消耗真机往返。
 * ============================================================ */
static int g_mmio_strict   = -1;
static unsigned int g_mmio_min_w = 4;

static void mmio_strict_check(unsigned int off, unsigned int size,
                              int is_read, unsigned long pc)
{
    if (g_mmio_strict < 0) {
        const char *e = getenv("CGM_MMIO_STRICT");
        const char *m = getenv("CGM_MMIO_MIN_WIDTH");
        g_mmio_strict = (e && e[0] && e[0] != '0') ? 1 : 0;
        if (m && m[0]) {
            unsigned int w = (unsigned int)atoi(m);
            if (w >= 1u && w <= 4u) g_mmio_min_w = w;
        }
    }
    if (!g_mmio_strict) return;
    if (size >= g_mmio_min_w) return;
    note("★★ MMIO-STRICT VIOLATION: off=0x%x w=%u < min=%u dir=%s pc=0x%08lx\n",
         off, size, g_mmio_min_w, is_read ? "R" : "W", pc);
    fflush(stderr);
    (void)signal(SIGBUS, SIG_DFL);
    (void)raise(SIGBUS);
    /* 保底（raise 理论上不会返回）：对非法地址写一次，确保进程以 SIGBUS/SIGSEGV 终止 */
    *(volatile unsigned int *)0 = 0u;
}

/* 所有设备访问路径的**唯一咽喉点**：trace + 严格检查。 */
static void mmio_access(unsigned int off, unsigned int size,
                        int is_read, unsigned long pc)
{
    mmio_trace(off, size, is_read, pc);
    mmio_strict_check(off, size, is_read, pc);
}

static void sfc_fault(int sig, siginfo_t *si, void *vctx)
{
    ucontext_t *uc = (ucontext_t *)vctx;
    mcontext_t *m  = &uc->uc_mcontext;
    unsigned long addr = (unsigned long)si->si_addr;
    unsigned long R[16];
    unsigned int ins, off, L, I, P, U, W, Rn, Rd, size, wb, mask;
    unsigned long v;

    if (!(g_sfc_base && addr >= (unsigned long)g_sfc_base
          && addr < (unsigned long)g_sfc_base + g_sfc_pagelen)) {
        /* ★★ 这是**真正的崩溃**（不是设备缺页）—— 就在这里把现场打全，比叫 gdb 更可靠：
         *    gdb 停在"有人访问了坏地址"时只能给出 pc，而 pc 常落在 ld.so/PLT 解析器里
         *    （调用点信息已丢）；本处能同时给出 pc / lr（=调用者）/ sp / r0-r5，
         *    足以直接判定"哪条指令、用哪个基址寄存器、被谁调用"。
         *    实测价值：一次就把「崩在 main_Menu() 之前的 PLT 跳转」定位到具体寄存器。 */
        /* ★★ 场景 B 的**判决性探针**（CGM_KEY2_SEED）：场景 B 首跑实测 —— 注入成功
         *    （shim 自己的 evidence 行已打印）、`-E CGM_KEY2_SEED=1` 也确实传进 guest，
         *    但**行为与场景 A 逐字相同**（仍 `open .../ui_cn.zip fail`、覆盖率 48/49 不变）
         *    ⇒ 「中央目录搜索必须比对 key2」这个归因**可能是错的**。崩溃现场再读一次 key2：
         *      · 仍是注入值 ⇒ **key2 不是签名来源**（需重新定位 GOT 目标）；
         *      · 已变全 0   ⇒ 有代码在注入之后**覆写了它**（那就是真正的写入者）。 */
        /* CGM_KEY2_PROBE=1：不依赖注入，直接观察崩溃现场的 key2（判定"谁在写 key2"）。 */
        if (g_key2_seeded || getenv("CGM_KEY2_PROBE") != NULL) {
            volatile unsigned char *k2p = (volatile unsigned char *)(unsigned long)0x003E190Cu;
            /* ★ 2026-09-19 文案修正：原写"（注入值应为 50 4b 05 06 50 4b 06 06）"，
             *   那是第 42 轮**修正前**的错误注入值（PK\x06\x06）。
             *   正确注入值是 `PK\x05\x06 PK\x07\x08`
             *   （对应上游 Wischik 的两个签名常量）。
             *   危害：探针文案与实际注入值不符 ⇒ 现场读到 "50 4b 05 06 50 4b 07 08" 时，
             *   读者会以为"注入没生效/被覆写"，而实际是**完全一致 ⇒ 未被覆写**。
             *   这就是一条**误导性证据** —— 比没有证据更糟，故必须改。 */
            /* ★★ 2026-09-19 二次修正：**文案里绝不能放裸控制字符**。
             *   上一版写了 `PK\x05\x06 PK\x07\x08`（raw 字节 ENQ/ACK），
             *   采集进 stderr 事件后 JSON **非法** ⇒ `behav_diff.py` 在场景 B/E/F 全部崩掉
             *   （`JSONDecodeError: Invalid control character`），而 CI 仍报 success
             *   ⇒ **三个场景静默失去判定**。
             *   ⇒ 一律用**可打印的十六进制文本**表达字节值（下面已是纯 ASCII）。 */
            /* ★ R350：探针扩到 28B 全量——真机下次验收一次抓全 [25..27] 真值 */
            note("[shim] key2 @0x3E190C 现值[0..27] = "
                 "%02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x"
                 " %02x%02x%02x%02x %02x%02x%02x%02x %02x%02x%02x%02x"
                 "（seed 期望 = 504b0506 57515701 504b0102 57515702 | 504b0304 504b0102 E5 000000）\n",
                 (unsigned)k2p[0], (unsigned)k2p[1], (unsigned)k2p[2], (unsigned)k2p[3],
                 (unsigned)k2p[4], (unsigned)k2p[5], (unsigned)k2p[6], (unsigned)k2p[7],
                 (unsigned)k2p[8], (unsigned)k2p[9], (unsigned)k2p[10], (unsigned)k2p[11],
                 (unsigned)k2p[12], (unsigned)k2p[13], (unsigned)k2p[14], (unsigned)k2p[15],
                 (unsigned)k2p[16], (unsigned)k2p[17], (unsigned)k2p[18], (unsigned)k2p[19],
                 (unsigned)k2p[20], (unsigned)k2p[21], (unsigned)k2p[22], (unsigned)k2p[23],
                 (unsigned)k2p[24], (unsigned)k2p[25], (unsigned)k2p[26], (unsigned)k2p[27]);
        }
        note("[shim] ★ 真崩溃 @0x%08lx 不在设备页 (base=%p) pc=0x%08lx lr=0x%08lx sp=0x%08lx\n",
             addr, (void *)g_sfc_base,
             (unsigned long)m->arm_pc, (unsigned long)m->arm_lr,
             (unsigned long)m->arm_sp);
        note("        r0=0x%08lx r1=0x%08lx r2=0x%08lx r3=0x%08lx r4=0x%08lx r5=0x%08lx r6=0x%08lx r7=0x%08lx\n",
             (unsigned long)m->arm_r0, (unsigned long)m->arm_r1,
             (unsigned long)m->arm_r2, (unsigned long)m->arm_r3,
             (unsigned long)m->arm_r4, (unsigned long)m->arm_r5,
             (unsigned long)m->arm_r6, (unsigned long)m->arm_r7);
        /* ★★ pc 常落在共享库里（PLT 解析后调用点信息已丢），必须**点名是哪个库的哪个函数**：
         *    - pc 可能是 libc/ld.so，也可能是 shim 自己 ⇒ 不点名就只能靠猜（已浪费过时间）。
         *    - 用 `dladdr` 解析：它查 **guest 自己的 link_map**，对 guest 地址是正确的；
         *      容器里读 /proc/self/maps 会拿到**宿主**的映射，可能对不上，故不作首选。
         *    - `dladdr` 声明为 **weak**：zig 的 arm-linux-gnueabihf 目标不一定自带 libdl 的导入库，
         *      弱符号可保证**链接期零风险**（运行时若未解析则为 NULL，先判空再调用）。
         *    - `signal(sig, SIG_DFL)` 必须**先**设，否则下面读 pc 处指令若也缺页会递归进处理器。 */
        signal(sig, SIG_DFL);
        {
            void *weak_dladdr = (void *)dladdr;          /* 弱引用：可能为 NULL */
            unsigned long q[2];
            int k;
            q[0] = (unsigned long)m->arm_pc;             /* 出错点 */
            q[1] = (unsigned long)m->arm_lr;             /* 调用者返回点 */
            if (weak_dladdr) {
                /* ① pc / lr 归属：`lr` 常能直接点名**调用者函数**（pc 可能只到库内某函数） */
                for (k = 0; k < 2; k++) {
                    struct { const char *fname; void *fbase; const char *sname; void *saddr; } di;
                    di.fname = 0; di.fbase = 0; di.sname = 0; di.saddr = 0;
                    if (dladdr((void *)q[k], &di) && di.fname) {
                        note("[shim]   %-11s 0x%08lx -> %s + 0x%lx   符号=%s\n",
                             k ? "lr(调用者)" : "pc(出错点)", q[k], di.fname,
                             q[k] - (unsigned long)di.fbase,
                             di.sname ? di.sname : "(无)");
                    } else {
                        note("[shim]   %-11s 0x%08lx -> dladdr 未解析\n",
                             k ? "lr(调用者)" : "pc(出错点)", q[k]);
                    }
                }
                /* ② 栈回溯：sp 起 11 个字里凡能被 dladdr 解析的都列出来
                 *    —— 这就是一条"穷人版 backtrace"，不需要 gdb，且在真崩溃时依然拿得到。 */
                {
                    unsigned long *sp = (unsigned long *)(unsigned long)m->arm_sp;
                    note("[shim]   栈回溯（sp+0..sp+40；仅列可解析项）:\n");
                    for (k = 0; k < 11; k++) {
                        struct { const char *fname; void *fbase; const char *sname; void *saddr; } di;
                        unsigned long v = sp[k];
                        if (v < 0x10000) continue;
                        di.fname = 0; di.fbase = 0; di.sname = 0; di.saddr = 0;
                        if (dladdr((void *)v, &di) && di.fname) {
                            note("[shim]     [sp+%2d] = 0x%08lx -> %s + 0x%lx  %s\n",
                                 k * 4, v, di.fname, v - (unsigned long)di.fbase,
                                 di.sname ? di.sname : "");
                        }
                    }
                }
            } else {
                note("[shim]   dladdr 不可用（pc=0x%08lx lr=0x%08lx）\n", q[0], q[1]);
            }
        }
        note("[shim]   故障指令 @pc = 0x%08x   [pc-4]=0x%08x  [pc+4]=0x%08x\n",
             *(volatile unsigned int *)(unsigned long)m->arm_pc,
             *(volatile unsigned int *)(unsigned long)(m->arm_pc - 4),
             *(volatile unsigned int *)(unsigned long)(m->arm_pc + 4));
        return;                     /* 返回后同一指令再次缺址 ⇒ 真正崩掉（保持原语义）*/
    }

    g_faults++;
    ins = *(volatile unsigned int *)m->arm_pc;
    off = (unsigned int)(addr - (unsigned long)g_sfc_base);
    regs_load(m, R);

    /* --- 块传送 LDM/STM（bits 27..25 == 100）：设备侧用不到，读到就给 0 --- */
    if ((ins & 0x0E000000u) == 0x08000000u) {
        unsigned int rl = ins & 0xffffu, i;
        {   /* ★ trace：块传送（宽度 = 4 × 寄存器个数） */
            unsigned int nc = 0;
            for (i = 0; i < 16; i++) if ((rl >> i) & 1u) nc++;
            mmio_access(off, nc * 4u, (ins >> 20) & 1u, (unsigned long)m->arm_pc);
        }
        if (ins & (1u << 20)) {
            for (i = 0; i < 16; i++) {
                if ((rl >> i) & 1u) {
                    R[i] = 0;
                }
            }
        }
        g_unhandled++;
        regs_store(m, R);
        m->arm_pc += 4;
        return;
    }

    /* --- 半字 / 有符号字节传送（bit4=1 且 bits27..25==000）--- */
    if ((ins & 0x0E000000u) == 0 && (ins & 0x90u) == 0x90u) {
        L = (ins >> 20) & 1u; Rn = (ins >> 16) & 0xFu; Rd = (ins >> 12) & 0xFu;
        P = (ins >> 24) & 1u; U = (ins >> 23) & 1u; W = (ins >> 21) & 1u;
        size = ((ins >> 5) & 1u) ? 2u : 1u;          /* H=1 → 半字；H=0（S=1）→ 有符号字节 */
        wb = (P == 0) || W;
        mmio_access(off, size, L, (unsigned long)m->arm_pc);      /* ★ trace+严格：半字/字节组 */
        if (L) {
            v = sfc_dev_read(off, size);
            if ((ins >> 6) & 1u) {                   /* S=1：LDRSB / LDRSH → 符号扩展 */
                if (size == 2u) {
                    v = (unsigned long)(long)(short)(v & 0xffffu);
                } else {
                    v = (unsigned long)(long)(signed char)(v & 0xffu);
                }
            }
            R[Rd] = v;
        } else {
            v = R[Rd] & (size == 2 ? 0xffffu : 0xffu);
            sfc_dev_write(off, v, size);
        }
        if (wb && Rn != 15) {
            unsigned long doff = (ins & (1u << 22))
                               ? R[ins & 0xFu]                                  /* 寄存器偏移 */
                               : (unsigned long)(((ins >> 4) & 0xF0u) | (ins & 0xFu)); /* imm4H:imm4L */
            R[Rn] = U ? R[Rn] + doff : R[Rn] - doff;
        }
        regs_store(m, R);
        m->arm_pc += 4;
        return;
    }

    /* --- 单寄存器传送（bits 27..26 == 01）--- */
    if ((ins & 0x0C000000u) != 0x04000000u) {
        g_unhandled++;
        note("[shim] SFC: 未识别指令 @0x%08x = 0x%08x（off=0x%x）—— 跳过\n",
             (unsigned int)m->arm_pc, ins, off);
        m->arm_pc += 4;
        return;
    }

    I = (ins >> 25) & 1u; P = (ins >> 24) & 1u; U = (ins >> 23) & 1u;
    size = (ins & (1u << 22)) ? 1u : 4u;             /* B=1 → 字节 */
    W = (ins >> 21) & 1u; L = (ins >> 20) & 1u;
    Rn = (ins >> 16) & 0xFu; Rd = (ins >> 12) & 0xFu;
    wb = (P == 0) || W;
    mmio_access(off, size, L, (unsigned long)m->arm_pc);          /* ★ trace+严格：单寄存器组 */

    if (L) {
        v = sfc_dev_read(off, size);
        mask = (size == 4) ? 0xffffffffu : 0xffu;
        R[Rd] = v & mask;
    } else {
        v = R[Rd] & ((size == 4) ? 0xffffffffu : 0xffu);
        sfc_dev_write(off, v, size);
    }

    if (wb && Rn != 15) {                            /* 写回（P=0 或 W=1）*/
        unsigned long doff;
        if (I) {
            doff = (unsigned long)(ins & 0xFFFu);
        } else {
            unsigned int rm = ins & 0xFu, sh = (ins >> 7) & 0x1Fu, ty = (ins >> 5) & 3u;
            doff = R[rm];
            if (sh) {
                if (ty == 0)      doff = (doff << (32 - sh)) >> (32 - sh);
                else if (ty == 1) doff = (doff >> sh) | (doff << (32 - sh));
                else if (ty == 2) doff = (unsigned long)((long)doff >> sh);
                else              doff = (doff >> sh) | ((doff & 1u) ? (0xFFFFFFFFu << (32 - sh)) : 0);
            }
        }
        R[Rn] = U ? R[Rn] + doff : R[Rn] - doff;
    }

    if (L && Rd == 15) {                             /* 读入 pc = 分支：不再 +4 */
        regs_store(m, R);
        return;
    }
    regs_store(m, R);
    m->arm_pc += 4;
}

static void sfc_disarm(void)
{
    g_sfc_base = 0;
    g_sfc_pagelen = 0;
}

/* 装配设备：把刚映射到的页设成 PROT_NONE，并装 SIGSEGV/SIGBUS 处理器 */
/* ★★ 崩溃报告器**提前装配**（本轮补的仪器缺口）----------------------------------
 * 实测事故（2026-09-17 场景 E）：重建产物在解析 `setting.xml`（mini-XML）时 SIGSEGV，
 *   stderr 里**只有 qemu 的 `uncaught target signal 11` 一行，没有任何现场** ——
 *   因为处理器原本只在 `sfc_arm_device()`（= `spi_driver_init` 里 mmap SFC 页时）才装，
 *   而这次崩溃发生在**那之前** ⇒ pc/lr/栈全丢，只能靠猜（浪费了一轮 CI 与大量时间）。
 * 修法：在 constructor（早于 main）就把 SIGSEGV/SIGBUS 处理器装上；
 *   此时 `g_sfc_base == NULL`，任何缺页都会走"真崩溃"分支 ⇒ **任何位置的崩溃都能自报现场**。
 *   `sfc_arm_device()` 之后仍会再装一次（幂等），行为不变。 */
static void shim_arm_crash_reporter(void)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = sfc_fault;
    sa.sa_flags = SA_SIGINFO | SA_RESTART;
    sigemptyset(&sa.sa_mask);
    (void)sigaction(SIGSEGV, &sa, NULL);
    (void)sigaction(SIGBUS, &sa, NULL);
}

static void sfc_arm_device(void *p, size_t len)
{
    unsigned long page = 0x1000;

    shim_arm_crash_reporter();          /* 幂等：constructor 已装过，这里确保仍生效 */

    g_sfc_base = (volatile unsigned char *)p;
    g_sfc_pagelen = (unsigned int)(((len + page - 1) / page) * page);
    memset(g_shadow, 0, sizeof(g_shadow));
    g_prepared = 0;
    g_opcode = 0;
    g_addr = 0;
    if (syscall(__NR_mprotect, p, (size_t)g_sfc_pagelen, PROT_NONE) != 0) {
        note("[shim] SFC: mprotect(PROT_NONE) 失败 errno=%d — 退回静态种子页\n", errno);
        g_sfc_base = 0;
        g_sfc_pagelen = 0;
        sfc_seed(p, len);
        return;
    }
    note("[shim] SFC 设备仿真已装配 base=%p len=0x%x（每次寄存器访问由 SIGSEGV 处理器应答）\n",
         (void *)p, g_sfc_pagelen);
}

/* ---- ③ 栈「投毒」：让**未初始化读**变得可复现 -------------------------
 *
 * 为什么需要（P5 实测，控制组给出决定性证据）：
 *   `spi_driver_init()` 在假硬件下会打印 `ROM Size:%08X CRC32:%04X Update time:…`
 *   其中 CRC32 直接取自 `[sp+8]`、时间取自 `[sp+12]` —— 而这两个槽**没有任何初始化**：
 *   它们本应由 `sfc_request()` 填入安全数据，假硬件下这次填不进去 ⇒ 打印的是
 *   **上一层栈帧残留的垃圾**。
 *   实测：原厂二进制跑两遍**完全一致**（20/20 行，自确定性成立），但重建产物打印出
 *   不同的值，并因此在 2 行之前就崩 —— 因为两份二进制是**不同编译器**编的，栈帧布局
 *   不同（实测 `spi_driver_init` 帧：原厂 0x10C / 重建 0x20）⇒ 残留垃圾必然不同。
 *   这类差异**不是代码保真度信号**，却会把门禁打成红色，掩盖真正的信号。
 *
 * 做法：在 guest 里加一个**早于 `main`** 的构造函数（ELF constructor，`__libc_start_main`
 *   初始化链会调用它），把当前栈指针往下约 96 KiB 的区域统一填成固定模式 `0xA5`。
 *   随后所有被复用的栈帧（包括 `spi_driver_init` 的 `[sp+8]/[sp+12]`）读到的都是
 *   **同一个确定值**，于是"未初始化读"在两侧等价 —— 差异只剩真正的实现差异。
 *   ★ 两侧加载**同一份** shim ⇒ 注入模式完全相同，比较依然公平。
 *
 * ★★ 实现方式很关键（这是一个**踩过的坑**）：
 *   不能写「取当前 SP，减掉一个大偏移，再向下 memcpy 一片」—— qemu-user 对 guest 栈的
 *   映射不像原生内核那样按需增长，那个地址可能**未映射**，一写就把 guest 打成启动即
 *   SIGSEGV（实测：两侧 stdout 0 行、只剩 qemu 的 `uncaught target signal 11` 一行，
 *   而这恰好会让"确定性前缀"退化成 1 行 ⇒ 门禁**假 PASS**）。
 *   正确做法：**递归**。每层分配 4 KiB 的 volatile 数组并填满，递归 DEPTH 层再逐层返回。
 *   这样每一页都是**正常栈增长**得到的（qemu 支持），返回后这些页就成为"被污染的废栈"，
 *   供后续更深的调用复用。
 */
#define POISON_BYTE   0xA5u
#define POISON_FRAME  4088u     /* 每层帧大小（略小于一页，避免叠加出界） */
/* ★ 深度：192 层 × 4088 B ≈ 768 KiB。
 *   为什么要这么深（实测推理）：`spi_driver_init` 打印的 `Update time` 取自 `sp+12`，
 *   而该槽在假硬件下**从未被写**（`sfc_request` 的两条读路径都因状态寄存器恒 0 而超时返回、
 *   不写缓冲区；`sflash_read_security_data` 只写 3 字节 = sp+8..sp+10）。
 *   ⇒ 只要调用链深到 96 KiB 以外，第一版 96 KiB 的投毒就够不到这一帧，值不随之变化。
 *   加深覆盖即可判定"到底是不是栈残留"。 */
#define POISON_DEPTH  192u

static void shim_poison_walk(unsigned int depth)
{
    volatile unsigned char buf[POISON_FRAME];
    unsigned int i;

    for (i = 0; i < POISON_FRAME; i++) {
        buf[i] = (unsigned char)POISON_BYTE;
    }
    if (depth > 0u) {
        shim_poison_walk(depth - 1u);
    }
    /* 让编译器无法把这一帧优化掉（volatile 已足够，这里再加一道读回） */
    if (buf[0] != (unsigned char)POISON_BYTE && buf[0] == 0xFFu) {
        return;
    }
}

__attribute__((constructor)) static void shim_poison_stack(void)
{
    /* ---- ②b 场景 B：key2 注入（让「资源包可打开」这条真机路径进得来）---------------
     * 背景（P5 实测 + 静态取证）：
     *   · 工厂与重建**全文件都搜不到 `PK\x05\x06`/`PK\x03\x04`/`PK\x01\x02` 字节串**
     *     ⇒ ZIP 签名不在 .rodata，只能在运行期内存里；
     *   · `unzlocal_SearchCentralDir`（工厂 0x10eb0）逐字节比对的正是**全局 `key2`**
     *     （@0x3E190C，`.bss` 28 B，symtab 有符号；Ghidra 全 812 个函数里只有 3 个 zip 函数读它）；
     *   · 而 **整个 rkgame + driver.so 都没有任何 key2 的写入者**（driver.so 里连
     *     0x3E190C 常量与 PK 字节都没有 ⇒ 不是"外部模块填的"）。
     *   ⇒ 默认环境下 key2 全 0 ⇒ 搜索找的是「4 个 0x00」而**不是** EoCD 签名 ⇒
     *     工厂与重建都打不开 ui_cn.zip ⇒ 双双停在 `mui_setting` 的 NULL+4 崩溃。
     *     于是**整个菜单层（mui 42 函数 / 70396 B = 重构量的 57%）永远跑不到**。
     *
     * 本开关做的事：把厂商签名表按最自然的排布写进 key2，让"资源包可打开"这条路径
     * 在两**侧都以完全相同的方式**变得可观测（差分依旧公平：两侧加载同一份 shim、
     * 同一份注入值）。
     *   · CGM_KEY2_SEED=1  → key2[0..3]="PK\5\6" [4..7]="PK\6\6"
     *                        [8..11]="PK\3\4" [12..15]="PK\1\2"
     *   · 未设 / =0        → 不注入（= 场景 A，与工厂默认态一致）
     * ★ 地址 0x003E190C 是**常量**：guest 非 PIE（gdb 已断言"地址即链接地址"），
     *   且两侧布局账本（ledger/factory_globals.tsv）已核对该全局同址。
     * ★ 只在显式开启时写内存；若假设不成立会立刻在 constructor 里 SIGSEGV（可见、可退）。 */
    /* ★ 先把崩溃报告器装上（早于 main）：任何位置的崩溃都必须能自报 pc/lr/栈。
     *   这条是**仪器纪律**，不是可选项 —— 缺了它，本轮多花了一整轮 CI 才定位到崩点。 */
    shim_arm_crash_reporter();
    {
        const char *fc = getenv("CGM_FOPEN_CHAIN");
        if (fc != NULL && fc[0] == '2') {
            g_fopen_chain = 2;
        }
    }
    shim_resolve_fopen();
    shim_resolve_fseek();
    shim_resolve_fread();
    shim_resolve_strcmp();
    /* ★ 场景 F：解析输入事件注入脚本（默认关） */
    build_input_devs();
    parse_input_hex(getenv("CGM_INPUT_HEX"));
    g_ev_fill = parse_int(getenv("CGM_INPUT_FILL"));
    if (g_inject_on && g_ev_fill > g_ev_len) {
        note("[shim] js 事件流填充：%d B -> %d B（%d 个周期）\n",
             g_ev_len, g_ev_fill, g_ev_fill / (g_ev_len > 0 ? g_ev_len : 1));
    }
    {
        /* `CGM_INPUT_JS="0"` / `"01"` / `"0,1"` ⇒ 哪些 jsN 在线（默认仅 js0，与真机一致） */
        const char *jsel = getenv("CGM_INPUT_JS");
        unsigned mask = 0u;
        if (jsel != NULL) {
            for (; *jsel != '\0'; jsel++) {
                if (*jsel >= '0' && *jsel <= '9') {
                    mask |= (1u << (unsigned)(*jsel - '0'));
                }
            }
        }
        g_js_enable = (mask != 0u) ? mask : 1u;      /* 空/非法 ⇒ 回落 js0 */
        if (g_inject_on) {
            note("[shim] js 在线掩码 = 0x%x（CGM_INPUT_JS='%s'）\n",
                 (unsigned)g_js_enable, (jsel != NULL && jsel[0] != '\0') ? jsel : "0");
        }
    }
    if (g_inject_on) {
        note("[shim] js 输入注入已启用：%d 字节事件流（%d 个 js_event）\n",
             g_ev_len, g_ev_len / 8);
    }
    g_io_trace = (getenv("CGM_IO_TRACE") != NULL
                  && getenv("CGM_IO_TRACE")[0] != '\0'
                  && getenv("CGM_IO_TRACE")[0] != '0');
    g_key2_hook = (getenv("CGM_KEY2_HOOK") != NULL
                   && getenv("CGM_KEY2_HOOK")[0] != '\0'
                   && getenv("CGM_KEY2_HOOK")[0] != '0');
    {
        const char *k2 = getenv("CGM_KEY2_SEED");
        if (k2 != NULL && k2[0] != '\0' && k2[0] != '0') {
            /* ★★ 2026-09-17 修正（关键）：`unzlocal_SearchCentralDir` 只在 `key2[0..3]` 与
             *   `key2[4..7]` 两个 4 字节组上比对（反编译第 66..69 行），对应上游 Wischik 的
             *   两个字面量 `PK\x05\x06`（EoCD）与 **`PK\x07\x08`**（spanned）。
             *   本开关上一版写的是 `PK\x06\x06` ⇒ 注入的字节本身就不可能是签名 ⇒
             *   场景 B「注入后行为毫无变化」**是错的注入值造成的假阴性**，不能作为归因依据。 */
            /* ★★ R348（2026-12-03）：seed 值替换为**真机 ZIPOPEN 探针实录的真值**——
             *   真机第 30 轮 trace.log:87 等多处：
             *     `ZIPOPEN ... key2[0..15]=504b050657515701504b010257515702`
             *   即 [0..3]=PK\5\6(EOCD) [4..7]=WQW\1 [8..11]=PK\1\2(中央目录签名) [12..15]=WQW\2。
             *   旧 seed（PK\5\6 PK\7\8 PK\3\4 PK\1\2）与真机在 [4..15] 全部不同
             *   ⇒ 三方（工厂/我方/最新版）在 QEMU 对 ui_cn.zip 逐位同形失败（R347 定案）。
             *   [16..27]：真机日志无探针记录。按 R170 期已证约束填标准签名
             *   （[16..19]=PK\3\4 LFH / [20..23]=PK\1\2 CD，CheckCurrentFileCoherencyHeader
             *   的 uMagic 比对二者任一命中即过）——【未实测假设，单变量实验登记】；
             *   若 LFH 校验仍失败 ⇒ [16..27] 真值须真机补探针取证。 */
            /* 复用文件级单一事实源 cgm_key2_truth（R348）——不再本地重写一份 */
            volatile unsigned char *p = (volatile unsigned char *)(unsigned long)0x003E190Cu;
            int i;
            for (i = 0; i < 28; i++) {
                p[i] = cgm_key2_truth[i];
            }
            g_key2_seeded = 1;
            /* ★ 回读校验：证明"写到了我们以为的地址上"（而不是写到某块无关的可写内存）。
             *   若这里读回的不是 PK 值，说明 0x3E190C 在运行期并非 key2 所在 ⇒ 注入无效。 */
            note("[shim] key2 seeded @0x3E190C（真机真值 28B，R348）"
                 "  回读=%02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x %02x\n",
                 (unsigned)p[0], (unsigned)p[1], (unsigned)p[2], (unsigned)p[3],
                 (unsigned)p[4], (unsigned)p[5], (unsigned)p[6], (unsigned)p[7],
                 (unsigned)p[8], (unsigned)p[9], (unsigned)p[10], (unsigned)p[11],
                 (unsigned)p[12], (unsigned)p[13], (unsigned)p[14], (unsigned)p[15]);
        }
    }

    shim_poison_walk(POISON_DEPTH);

    /* 证据行（默认静默；把 CGM_SHIM_VERBOSE=1 经 qemu -E 传进 guest 才输出）：
     * 让我们能从采集到的 stderr 里确认"投毒真的跑了、覆盖多少字节"。
     * ★ 用 write(2,…) 而不是 printf：constructor 早于 stdio 完全就绪，避免缓冲陷阱。 */
    if (getenv("CGM_SHIM_VERBOSE") != NULL) {
        char buf[128];
        int n = snprintf(buf, sizeof(buf),
                         "[shim] active: poison=%u KiB(byte=0x%02X) sfc_seed@0x%08lX=%s\n",
                         (unsigned)(POISON_FRAME * POISON_DEPTH / 1024u),
                         (unsigned)POISON_BYTE, SFC_REG_OFF,
                         "on");
        if (n > 0) {
            (void)write(2, buf, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1));
        }
    }
}

/* ---- ② 物理寄存器映射 → 匿名零页 ------------------------------------- */

/* ★★ SFC（SPI Flash 控制器）寄存器页：把「传输永不完成」改成「传输完成、数据为 0」。
 *
 * 为什么必须做（P5 实测根因，有源码级证据）：
 *   `src/proprietary/flash/FUN_002c43f8_sfc_init.c` 对 SFC 寄存器做
 *       mmap(NULL, 0x400, RW, MAP_SHARED, fd, 0x10208000);
 *   而 `sfc_request()`（0x2c39f0）的两条读路径都以**状态寄存器**为闸门：
 *       · 字循环：`uVar1 = (reg[8] & 0x1fffff) >> 16; if (uVar1 == 0) { usleep(1); …超时 }`
 *       · 尾字节：`if ((reg[8] & 0x1f0000) == 0) { …超时 }`
 *   匿名零页里 `reg[8] == 0` ⇒ **永远超时** ⇒ 数据路径整段不执行、缓冲区**不被写入**
 *   ⇒ 上层 `spi_driver_init()` 打印的 `CRC32:[sp+8]` / `Update time:[sp+12]` 读的是链上更早
 *   代码留下的确定值；它对本二进制确定（控制组两遍一致），但两份二进制**必然不同**
 *   ⇒ 变成一条「看起来像实现差异」的假分歧（实测：`CRC32:0000` vs `0003`）。
 *   ★ 佐证：栈投毒加深到 766 KiB 后这两个值**完全不变** ⇒ 不是随机栈残留，是被写过的内存。
 *
 * 做法：只在**这一个**物理偏移上把匿名页预置成完成态：
 *       reg[4] (0x10)   = 0           不忙
 *       reg[8] (0x20)   = 0x00010000  已收到 1 个 word（bits16..20 ≠ 0 ⇒ 传输完成）
 *       reg[9] (0x24)   = 0           不忙（末尾等待循环立即通过）
 *       reg[0x42] (0x108) = 0         数据寄存器 = 0（假硬件没有真实闪存数据）
 *   ⇒ 传输立即「完成」、写进缓冲区的字节全是 0 ⇒ 两侧读到同样的 0。
 *   副作用（好）：不再有 10001 次 usleep 超时 ⇒ guest 明显更快。
 *
 * ★ 只认这一个偏移；其余物理映射仍是纯零页（保持「设备不存在」语义，避免误伤别的外设）。
 */

static void sfc_seed(void *p, size_t len)
{
    volatile unsigned int *r = (volatile unsigned int *)p;

    if (len < SFC_REG_MIN) {
        return;
    }
    r[4] = 0u;                    /* 忙标志：不忙 */
    r[8] = 0x00010000u;           /* 状态：传输完成（1 word） */
    r[9] = 0u;                    /* 状态：不忙 */
    r[0x42] = 0u;                 /* 数据寄存器：0 */
}

static void *sys_mmap2(void *addr, size_t len, int prot, int flags,
                       int fd, unsigned long off)
{
    /* ARM 的 mmap2：off 以页为单位 */
    return (void *)syscall(__NR_mmap2, addr, len, prot, flags, fd, off >> 12);
}

/* ---- 接管 DRM 桩的帧缓冲（第 137 轮：让"画面"成为可判据的真实像素）----
 *
 * 为什么用 dlsym 而非链接期依赖：
 *   本 shim 与三桩是**独立编译的独立 DSO**，桩是**可选**的（由 `CGM_DRM_STUB` 开关控制）。
 *   若 shim 在链接期引用桩的符号，未启用桩时 shim 会带一条未定义动态符号
 *   ⇒ loader 可能拒绝加载整个 shim（把"桩可选"变成"桩必需"）。
 *   ⇒ 用 `dlsym(RTLD_DEFAULT, ...)` 在**运行时**探测：取到就接管，取不到就退回原路径。
 *   `RTLD_DEFAULT` 在 glibc 里就是 ((void*)0)，用整数 0 不引入任何 libc 符号依赖。
 */
typedef void       *(*cgm_fb_addr_fn)(void);
typedef unsigned int (*cgm_fb_size_fn)(void);
typedef void       *(*cgm_fb_lookup_by_addr_fn)(unsigned long);
typedef unsigned int (*cgm_fb_size_by_addr_fn)(unsigned long);

static int shim_drm_probe_done;
static cgm_fb_addr_fn shim_fb_addr_fn;
static cgm_fb_size_fn shim_fb_size_fn;
static cgm_fb_lookup_by_addr_fn shim_fb_lookup_fn;
static cgm_fb_size_by_addr_fn shim_fb_size_by_addr_fn;

/* 一次性探测桩的导出符号（取不到就全部为 0 ⇒ 桩不在）。
 * 抽成独立函数是因为「接管 dumb 映射」与「画布登记」两处都要用到 size。 */
static void shim_drm_probe(void)
{
    void *(*dlsym_fn)(void *, const char *);
    if (shim_drm_probe_done) return;
    shim_drm_probe_done = 1;
    {
        extern void *dlsym(void *, const char *) __attribute__((weak));
        dlsym_fn = dlsym;
    }
    if (dlsym_fn == 0) return;
    shim_fb_addr_fn  = (cgm_fb_addr_fn)(unsigned long)dlsym_fn((void *)0, "drm_stub_fb_address");
    shim_fb_size_fn  = (cgm_fb_size_fn)(unsigned long)dlsym_fn((void *)0, "drm_stub_fb_size");
    shim_fb_lookup_fn = (cgm_fb_lookup_by_addr_fn)(unsigned long)dlsym_fn((void *)0, "drm_stub_fb_lookup_by_addr");
    shim_fb_size_by_addr_fn = (cgm_fb_size_by_addr_fn)(unsigned long)dlsym_fn((void *)0, "drm_stub_fb_size_by_addr");
}

/* 桩回填的帧缓冲字节数（= pitch × height）；桩不在或尚未 CREATE_DUMB ⇒ 0。 */
static unsigned int shim_drm_fb_size_of(void)
{
    shim_drm_probe();
    if (shim_fb_size_fn == 0) return 0;
    return shim_fb_size_fn();
}

/* 返回值：命中 ⇒ 桩帧缓冲实体地址；未命中 ⇒ 0（调用方退回原路径）。 */
static void *shim_drm_fb_lookup(unsigned long off, size_t len)
{
    cgm_fb_addr_fn fb_addr;
    cgm_fb_size_fn fb_size;
    void *base;
    unsigned int bytes;

    shim_drm_probe();
    fb_addr = shim_fb_addr_fn;
    fb_size = shim_fb_size_fn;
    (void)len;

    if (fb_addr == 0 || fb_size == 0) return 0;      /* 未启用桩：原样退回 */

    /* ★★★ R189 第三层根修：优先按 off 反查「handle→实体表」。
     *   旧实现只认 `fb_addr()` == g_fb_buf（最后一次 AR24 实体），前 3 块 RG16 实体的
     *   offset 在此被拒 ⇒ driver 的 MAP_SHARED mmap 退回匿名页 ⇒ 桩实体恒零。
     *   新实现：桩导出 `drm_stub_fb_lookup_by_addr`/`drm_stub_fb_size_by_addr`，
     *   线性扫 g_dumb[] 表，off 命中**任意一块**实体（不只最后一块）就直接返回，
     *   并按其各自 bytes 做长度检查（内核语义：mmap 映射回同一块 GEM）。 */
    if (off != 0ul && shim_fb_lookup_fn != 0) {
        void *ent = shim_fb_lookup_fn(off);
        if (ent != 0) {
            unsigned int ebytes = (shim_fb_size_by_addr_fn != 0)
                                  ? shim_fb_size_by_addr_fn(off) : 0u;
            if (ebytes == 0u || len <= (size_t)ebytes) {
                /* ★ R189 诊断埋点：证明 shim 按地址命中了**多实体中的一块**。
                 *   与 drm_stub 的 dumb#/MAP_DUMB 地址序列对照，确认哪个 handle 被接住。
                 *   注意：note() 只支持 %s/%p/%d/%u/%x/%c（**无 %zu**），len 必须转 unsigned int。 */
                {
                    static int hit2_logged;
                    if (hit2_logged < 8) {
                        hit2_logged++;
                        note("[shim] fb_lookup HIT2 off=%p len=%u ent=%p bytes=%u\n",
                             (void *)off, (unsigned int)len, ent, ebytes);
                    }
                }
                return ent;
            }
            /* 长度不一致 ⇒ fail-closed，落到下面的单实体旧逻辑（同样会因 con 而退回）*/
        }
    }

    base = fb_addr();
    if ((unsigned long)base == 0) return 0;          /* 桩在，但还没 CREATE_DUMB */
    if (base != (void *)(unsigned long)off) return 0;/* 不是那块帧缓冲：原样退回 */

    bytes = fb_size();
    /* 长度自洽检查：真实内核 mmap 用的就是 create_dumb 回填的 size。
     * 不一致说明我们与桩的约定错位 ⇒ **fail-closed**（不接管），
     * 而不是"照样接管一片大小不对的内存"。 */
    if (bytes == 0 || len > (size_t)bytes) return 0;

    /* ★ R187 诊断埋点：分支 1 命中日志（证明 shim 是否真的拦到 dumb 映射）。
     * 只打前 8 次，避免刷屏；每次含 offset（即桩回填的实体地址）与 len，
     * 与 drm_stub.c 的 dumb#/MAP_DUMB 地址序列对照即可确认「哪个 handle 被谁的 offset 接住」。 */
    {
        static int hit_logged;
        if (hit_logged < 8) {
            hit_logged++;
            note("[shim] fb_lookup HIT off=%p len=%zu -> %p\n",
                 (void *)off, len, base);
        }
    }
    return base;
}

/* ---- 画布登记（匿名私有映射中，尺寸 == CREATE_DUMB 的 size 者）----
 *
 * 背景与取证见 `mmap()` 里的 ★★★ 注释：`driver.so` 从不在 dumb buffer 上作画，
 * 它自己 mmap 匿名内存当画布，再 blit 到 DRM 呈现路径。
 * ⇒ 桩要拿到真实像素，就必须知道「当前画布是哪块」。
 *
 * ★★ 数据流方向（2026-10-04 第 137 轮回归后确立）：
 *   **shim → 桩的单向写入**。shim 用 libc 的 `dlsym`（它本就有 libc 依赖）
 *   找到桩导出的 `drm_stub_canvas_ptr`，登记画布时直接写进去。
 *   桩侧**零符号解析**（它 `-nostdlib`，且 ARM EABI 根本没有 `__NR_dlsym` ——
 *   我先前硬编 516 导致 `exit=139` 回归，见桩里那段注释）。
 *   桩不在 ⇒ dlsym 找不到 ⇒ 不写 ⇒ 桩退回自己的 dumb buffer 实体。
 *
 * 判据（**尺寸精确相等**，不猜）：
 *   只登记「`len` 等于桩在 CREATE_DUMB 里回填的 `size`」的匿名映射。
 *   尺寸由桩通过 `drm_stub_fb_size()` 提供 ⇒ 与内核语义一致，不靠任何假设。
 *   登记不到 / 尺寸对不上 ⇒ 桩如实报"无"，**不退回"假装有画面"**。
 */
#define CANVAS_MAX 8
/* 前置声明：定义在上面的 shim_drm_* 段（画布登记在 mmap 拦截里用它做尺寸判据） */
static unsigned int shim_drm_fb_size_of(void);

static struct {
    void *addr;
    unsigned int len;
    unsigned long seq;                 /* 序号：越大越"新" */
} g_canvas[CANVAS_MAX];
static unsigned long g_canvas_seq;

/* 桩导出的画布指针（桩不在 ⇒ 保持 0） */
static void **shim_stub_canvas_slot(void)
{
    static void **slot;
    static int probed;
    void *(*dlsym_fn)(void *, const char *);
    if (probed) return slot;
    probed = 1;
    {
        extern void *dlsym(void *, const char *) __attribute__((weak));
        dlsym_fn = dlsym;
    }
    if (dlsym_fn != 0)
        slot = (void **)(unsigned long)dlsym_fn((void *)0, "drm_stub_canvas_ptr");
    return slot;
}

void shim_canvas_note(void *p, size_t len)
{
    unsigned int want = shim_drm_fb_size_of();   /* 桩回填的帧缓冲字节数（0 = 桩不在） */
    int i, free_i = -1;

    if (p == 0 || p == MAP_FAILED) return;
    if (want == 0) return;                            /* 桩不在 ⇒ 无尺寸判据 ⇒ 不登记 */
    if (len != (size_t)want) return;                 /* ★ 尺寸必须精确相等 */

    for (i = 0; i < CANVAS_MAX; i++) {
        if (g_canvas[i].addr == p) { g_canvas[i].len = want; return; }
        if (g_canvas[i].addr == 0 && free_i < 0) free_i = i;
    }
    if (free_i < 0) free_i = 0;               /* 满了就复用 0 号（最旧） */
    g_canvas[free_i].addr = p;
    g_canvas[free_i].len  = want;
    g_canvas[free_i].seq  = ++g_canvas_seq;

    /* ★ 把"最新画布"写进桩 —— **实测无效，已停用**（2026-10-04 第 137 轮）。
     *
     *   停用原因（硬证据，两条）：
     *     ① `driver.so` 的 `mmap` 是**自封定义**（`.symtab` 有 `mmap@@GLIBC_2.4`，
     *        不是 UNDEF）⇒ 直接发 `SVC`，**绕过 glibc 包装**；
     *     ② 实测：本函数一次都没被触发（shim 的「画布登记」日志**零行**）
     *        —— 即使参数完全吻合（strace 里确有
     *        `mmap2(NULL,3276800,PROT_READ|PROT_WRITE,MAP_PRIVATE|MAP_ANONYMOUS,-1,0)`）。
     *   ⇒ 宿主侧 LD_PRELOAD 拦不到 guest 自封的 syscall。
     *   ⇒ 观测点已改到**桩自己的 `drmModeAddFB2`**（内核 GEM 路径），见 drm_stub.c。
     *
     *   保留这段登记逻辑的理由：① 它是**正确**的判据（尺寸精确相等）；
     *   ② 若将来 driver.so 改用 libc mmap（即走包装），它会立刻生效；
     *   ③ 它是"为何不能靠追私有画布"的**活证据**（删掉就没人知道为什么）。
     *   —— 但**桩已不再读它**（`canvas_current()` 已删）。 */
    if (0) {
        void **slot = shim_stub_canvas_slot();
        if (slot != 0) *slot = p;
    }
}

/* munmap 时注销，避免把已释放的页当画布算哈希（否则读到的是别的映射） */
void shim_canvas_forget(void *addr, size_t len)
{
    int i;
    for (i = 0; i < CANVAS_MAX; i++)
        if (g_canvas[i].addr == addr) g_canvas[i].addr = 0;
    /* ★ 若桩正指着这块被释放的画布，必须把槽清空 ——
     *   否则桩会在呈现点哈希一块**已 munmap** 的页（读到的是别的映射 ⇒ 假画面）。 */
    {
        void **slot = shim_stub_canvas_slot();
        if (slot != 0 && *slot == addr) {
            /* 退回"最新登记的仍有效画布"；没有就 0（桩会如实报无） */
            int k, best = -1;
            for (k = 0; k < CANVAS_MAX; k++) {
                if (g_canvas[k].addr == 0) continue;
                if (best < 0 || g_canvas[k].seq > g_canvas[best].seq) best = k;
            }
            *slot = best < 0 ? (void *)0 : g_canvas[best].addr;
        }
    }
}

/* ---- 诊断用只读查询（**桩不依赖这两个**）----
 * ★ 数据流已改为 shim → 桩的单向写入（见 shim_stub_canvas_slot 的注释）。
 *   这两个函数保留作**诊断**：报告里打「候选画布数 / 当前画布地址」，
 *   用来识别"画布登记是否命中、是否有歧义"，避免只有哈希看不出问题在哪。 */
__attribute__((visibility("default")))
void *shim_canvas_latest(void)
{
    int i, best = -1;
    for (i = 0; i < CANVAS_MAX; i++) {
        if (g_canvas[i].addr == 0) continue;
        if (best < 0 || g_canvas[i].seq > g_canvas[best].seq) best = i;
    }
    return best < 0 ? (void *)0 : g_canvas[best].addr;
}

__attribute__((visibility("default")))
unsigned int shim_canvas_count(void)
{
    int i, n = 0;
    for (i = 0; i < CANVAS_MAX; i++) if (g_canvas[i].addr != 0) n++;
    return (unsigned int)n;
}

void *mmap(void *addr, size_t len, int prot, int flags, int fd, off_t off)
{
    unsigned long uoff = (unsigned long)off;

    /* ★★★ 2026-10-04（第 137 轮）：接管 DRM 桩的帧缓冲映射。
     *   桩（libdrm.so.2 替身）在 `MAP_DUMB` 里回填的 offset 就是**它自己那块 buffer**
     *   的真实地址（真实内核语义：mmap 映射到 GEM buffer 的 vma，不是副本）。
     *   ⇒ 这里识别出"该 offset 是桩持有的帧缓冲"就把 guest 视图接到**同一块内存**上，
     *      画面即被写入桩能观测的那份实体，桩在 `drmModePageFlip` 处逐字节哈希。
     *   取不到桩符号（未启用 CGM_DRM_STUB）⇒ 走原有路径，行为一字不变。 */
    if (fd >= 0 && (flags & MAP_SHARED) && (prot & PROT_WRITE)) {
        void *fb = shim_drm_fb_lookup(uoff, len);
        if (fb != 0) return fb;
    }

    if (fd >= 0 && (flags & MAP_SHARED) && (prot & PROT_WRITE)
        && uoff >= PHYS_OFF_MIN) {
        void *p = sys_mmap2(NULL, len, PROT_READ | PROT_WRITE,
                            MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) {
            /* ★★★ 2026-10-04（第 137 轮）**画布登记**。
             *   取证结论（strace 实录，57 次 mmap 逐条归类）：
             *     · 桩的 `dumb buffer` 实体地址**从未**被当作 mmap offset 使用；
             *     · `driver.so` 全部画面走的是
             *       `mmap(NULL, size, PROT_READ|PROT_WRITE, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)`
             *       并伴随 `munmap(旧)+mmap(新)` 的成对序列（它自己管画布生命周期），
             *       再把画面 blit 到 DRM 呈现路径。
             *   ⇒ 像素**不在 dumb buffer 里**，在 `driver.so` 的私有画布里。
             *   ⇒ 所以 shim 在这里登记「尺寸与 CREATE_DUMB 回填的 size 一致的匿名映射」
             *      为**候选画布**，供桩在呈现点取真实像素。
             *   ★ 判据纪律：只登记**尺寸精确相等**的（不是"看起来像"），
             *      登记不到就桩那边如实报无，不猜。 */
            shim_canvas_note(p, len);
            if (uoff == SFC_REG_OFF) {
                if (!g_mode_ready) {           /* CGM_SFC_MODE=seed 可回退旧行为 */
                    const char *md = getenv("CGM_SFC_MODE");
                    g_sfc_mode_device = !(md && md[0] == 's' && md[1] == 'e');
                    g_mode_ready = 1;
                }
                if (g_sfc_mode_device) {
                    sfc_arm_device(p, len);    /* 变成"有状态设备"（见 ③ 段长注释）*/
                } else {
                    sfc_seed(p, len);          /* 旧行为：静态种子页 */
                }
            }
            return p;
        }
        /* 匿名映射也失败 ⇒ 退回原语义，让上层自己去报错 */
    }

    /* ★★★ 画布登记的**真实入口**（2026-10-04 第 137 轮）。
     *   上面那个分支要求 `fd >= 0 && MAP_SHARED`，而 `driver.so` 的画布是
     *   `mmap(NULL, size, PROT_RW, MAP_PRIVATE|MAP_ANONYMOUS, -1, 0)`
     *   —— **fd = -1** ⇒ 根本进不去 ⇒ 上一处登记永远不会触发（实测确实 0 候选）。
     *   ⇒ 这里覆盖「匿名可写映射」这一类，与 fd 无关。
     *   尺寸判据仍是**与桩 CREATE_DUMB 回填的 size 精确相等**（见 shim_canvas_note）。 */
    if (fd < 0 && (flags & MAP_ANONYMOUS) && (prot & PROT_WRITE)) {
        /* ★★★ R323（2026-11-05）：**mmap 配额模拟** —— 真机第 16/17/18 轮
         *   "UI 满屏一整块只加载几块（图块级黑屏）+ 宕机"，而文件层 trace 全绿、
         *   QEMU 常规跑不复现 ⇒ 嫌疑收敛到**进程地址空间/分配约束**。
         *   glibc malloc 的 mmap 型大块不经过 PLT，分配失败无法从外部观测。
         *   ⇒ CGM_MMAP_BUDGET=<字节>：**经 shim 的匿名可写映射累计超限即
         *     静默返回 ENOMEM**——glibc malloc 拿不到 mmap ⇒ 返回 NULL ⇒
         *     上层（mui_LoadUIResource 的 malloc(unc_size)）真实失败路径被走通。
         *   ★ 安全铁律：本路径**严禁调用 note/printf**（2026-11-05 实测：
         *     note 在 mmap wrap 路径内引发递归 ⇒ qemu SIGABRT，已回退）。
         *   只增不减（munmap 未 wrap）＝模拟"驻留峰值"；不设（默认 0）＝
         *   行为与既往逐字节一致。观测靠配额扫描的行为差异（zip 读取量
         *   /UI 块加载数），不靠日志。 */
        static long g_anon_used;
        static int  g_budget_ready;
        static long g_budget;
        if (!g_budget_ready) {
            const char *e = getenv("CGM_MMAP_BUDGET");
            g_budget = e ? atol(e) : 0;
            g_budget_ready = 1;
        }
        if (g_budget > 0 && g_anon_used + (long)len > g_budget) {
            g_anon_used += (long)len;   /* 计入失败请求（地址空间压力仍在） */
            return MAP_FAILED;
        }
        g_anon_used += (long)len;
        {
            void *p = sys_mmap2(addr, len, prot, flags, -1, uoff);
            if (p != MAP_FAILED) {
                shim_canvas_note(p, len);
                return p;
            }
            return MAP_FAILED;
        }
    }

    return sys_mmap2(addr, len, prot, flags, fd, uoff);
}

/* ---- ④ 崩溃定位探针：munmap 处的状态快照 ---------------------------- */
/* 来历（P5 最后一处未解分歧）：行为差分只剩「重建侧少打印两行
 *   `find *_driver_deinit process fail`」。已有事实：
 *     · 重建侧 stdout 有 ROM 行、exit=139，工厂侧多两行后才崩；
 *     · `-strace` 显示重建侧在 `close(sfc fd)` 之后、`sfc_uninit()` 的
 *       `munmap(…, 0x400)` **之前**就崩了；
 *     · `-d in_asm` 尾部停在 `spi_driver_init` 的 `pop {…, pc}`（说明它**已返回**）；
 *     · si_addr=0xf2280500 落在"已翻译代码"里 ⇒ 老块不会再被 in_asm 记录。
 *   于是只剩两个候选：
 *     ① 返回地址被破坏 ⇒ `pop {…,pc}` 跳到坏地址（那样就永远回不到 main，也就不会有 munmap）；
 *     ② 回到 main 后 `dlsym(handle, "sound_driver_deinit")` 的 `handle` 是垃圾
 *        （工厂里 `handle` 位于 `.bss`，值为 0）。
 *   本探针把这两条路都变成**可观测事件**：
 *     · 若重建侧**看不到** sfc_uninit 的 munmap 行 ⇒ ① 成立；
 *     · 若看得到、且 `handle` 不是 0 ⇒ ② 成立。
 *
 *   ★ 便利条件：guest 是**非 PIE**，`.bss` 就加载在链接地址上 ⇒ shim 可直接读
 *     `*(void **)0x003b21c8` 拿到那个 `handle`（两侧都有这个符号，地址相同）。
 *   两侧加载同一份 shim ⇒ 差分依然公平。 */

#define GUEST_ADDR_handle    0x003b21c8u   /* run_process/InitDisplay/InitSound/DeinitDisplay 引用的 handle */
#define GUEST_ADDR_g_sfc_reg 0x003cfab8u

/* ---- 无 stdio 的日志器（本轮根因修复，务必保持「零 stdio」）----------------------
 * ★★★ 实测事故（2026-09-17 场景 E，判决性）：
 *   我们给 shim 加了 `fopen` 拦截，并在拦截体里调 `note()` 打 I/O 轨迹；
 *   而 `note()` 内部走 **`vsnprintf`** ⇒ 在 **stdio 内部再入 stdio**。
 *   后果：重建产物在解析 `setting.xml`（mini-XML）时崩，`blx sl` 里 `sl=0x3a`（= ASCII ':'），
 *   `[sp+0]` 解析成 libc 的 `_IO_wfile_jumps` ⇒ **FILE 内部结构被半初始化状态污染**。
 *   工厂侧恰好没踩到同一窗口，于是表现为"同一 shim、两侧不同结果"的假分歧。
 * 修法（根治，不是补丁）：把 `note()` 实现换成**只依赖 `write(2)` 的自包含格式化器**。
 *   支持全部现有调用点用到的格式：`%s %d %u %x %p %%` + 长度 `l` + 旗标 `-`/`0` + 宽度。
 *   附带收益：`sfc_fault()`（信号处理器）里的日志也**从此 async-signal-safe**。
 *
 * 铁律：**任何被拦截的 stdio 函数（fopen/open/fread/…）内部，绝不允许调用 stdio。** */
static void raw_write(const char *p, unsigned int n)
{
    while (n > 0) {
        ssize_t w = write(2, p, (size_t)n);
        if (w <= 0) {
            return;
        }
        p += w;
        n -= (unsigned int)w;
    }
}

/* ★★ R355c：真机 stderr 不可达（第 30 轮日志无任何 [shim] 行）⇒ key2 真值行
 *   **同时追加写文件** /sdcard/cubegm/_diag/shim_key2.log（O_APPEND 直写 syscall，
 *   不经 stdio、崩溃安全）。每次 open+write+close：开销 15 次/会话，最抗重启。 */
static void key2log_write(const char *buf, unsigned int n)
{
    /* "/sdcard/cubegm/_diag/shim_key2.log" */
    static const char path[] = "/sdcard/cubegm/_diag/shim_key2.log";
    /* ARM EABI：无 open，用 openat(AT_FDCWD=-100)；O_WRONLY|O_CREAT|O_APPEND=0x441 */
    long fd = syscall(__NR_openat, (long)-100, path, (long)0x441, (long)0666);
    if (fd < 0) return;
    syscall(__NR_write, (long)fd, buf, (long)n);
    /* ★ R355e：fdatasync——设备崩溃/重启时也保证这行已在介质上
     *   （R332 只修了 diag 侧写风暴 werr=0；用户报的"复制失败"在 SD→PC 环节，
     *    设备侧落盘可靠性是另一个未修环节，此处对本文件兜底） */
    syscall(__NR_fdatasync, (long)fd);
    syscall(__NR_close, (long)fd);
}

static void raw_pad(int count, char c)
{
    char pad[24];
    int k;
    if (count <= 0) {
        return;
    }
    for (k = 0; k < (int)sizeof(pad); k++) {
        pad[k] = c;
    }
    while (count > 0) {
        int n = (count > (int)sizeof(pad)) ? (int)sizeof(pad) : count;
        raw_write(pad, (unsigned int)n);
        count -= n;
    }
}

static void raw_out_num(unsigned long v, int base, int width, int zero, int left, int neg)
{
    char tmp[36];
    int n = 0, body, padn;
    const char *dig = "0123456789abcdef";

    if (v == 0) {
        tmp[n++] = '0';
    }
    while (v > 0) {
        tmp[n++] = dig[v % (unsigned long)base];
        v /= (unsigned long)base;
    }
    body = n + (neg ? 1 : 0);
    padn = (width > body) ? (width - body) : 0;
    if (!left) {
        raw_pad(padn, zero ? '0' : ' ');
    }
    if (neg) {
        raw_write("-", 1);
    }
    while (n > 0) {
        raw_write(&tmp[--n], 1);
    }
    if (left) {
        raw_pad(padn, ' ');
    }
}

static void raw_out_str(const char *str, int width, int left)
{
    int n = 0, padn;
    if (str == NULL) {
        str = "(null)";
    }
    while (str[n] != '\0') {
        n++;
    }
    padn = (width > n) ? (width - n) : 0;
    if (!left) {
        raw_pad(padn, ' ');
    }
    raw_write(str, (unsigned int)n);
    if (left) {
        raw_pad(padn, ' ');
    }
}

static void note(const char *fmt, ...)
{
    va_list ap;
    const char *p = fmt;

    va_start(ap, fmt);
    while (*p != '\0') {
        const char *run = p;
        int left = 0, zero = 0, width = 0, is_long = 0, neg = 0;
        char conv;

        while (*p != '\0' && *p != '%') {
            p++;
        }
        if (p > run) {
            raw_write(run, (unsigned int)(p - run));
        }
        if (*p == '\0') {
            break;
        }
        p++;                                        /* 跨过 '%' */
        if (*p == '%') {
            raw_write("%", 1);
            p++;
            continue;
        }
        while (*p == '-' || *p == '0' || *p == '+' || *p == ' ' || *p == '#') {
            if (*p == '-') left = 1;
            if (*p == '0') zero = 1;
            p++;
        }
        while (*p >= '0' && *p <= '9') {
            width = width * 10 + (*p - '0');
            p++;
        }
        while (*p == 'l' || *p == 'h' || *p == 'z') {
            if (*p == 'l') is_long = 1;
            p++;
        }
        conv = *p;
        if (conv == '\0') {
            break;
        }
        p++;
        switch (conv) {
            case 's':
                raw_out_str(va_arg(ap, const char *), width, left);
                break;
            case 'p': {
                /* glibc 的 `%p` 带 `0x` 前缀（宿主 Windows 的 printf 不带）⇒ 手动补齐，
                 * 与 guest 侧习惯一致，便于人工比对日志。 */
                unsigned long pv = (unsigned long)(size_t)va_arg(ap, void *);
                raw_write("0x", 2);
                raw_out_num(pv, 16, 0, 0, 0, 0);
                break;
            }
            case 'd': {
                long v = is_long ? va_arg(ap, long) : (long)va_arg(ap, int);
                unsigned long uv;
                if (v < 0) {
                    neg = 1;
                    uv = (unsigned long)(-(v + 1)) + 1ul;
                } else {
                    uv = (unsigned long)v;
                }
                raw_out_num(uv, 10, width, zero, left, neg);
                break;
            }
            case 'u': {
                unsigned long v = is_long ? va_arg(ap, unsigned long)
                                          : (unsigned long)va_arg(ap, unsigned int);
                raw_out_num(v, 10, width, zero, left, 0);
                break;
            }
            case 'x': {
                unsigned long v = is_long ? va_arg(ap, unsigned long)
                                          : (unsigned long)va_arg(ap, unsigned int);
                raw_out_num(v, 16, width, zero, left, 0);
                break;
            }
            case 'c':
                raw_write((const char *)&conv, 1);
                (void)va_arg(ap, int);
                break;
            default:
                raw_write("%", 1);
                raw_write(&conv, 1);
                break;
        }
    }
    va_end(ap);
}

int munmap(void *addr, size_t len)
{
    long r;

    /* ★ 2026-10-04（第 137 轮）：注销画布登记 ——
     *   否则桩会把**已释放**的页当"当前画面"算哈希（读到的是别的映射 ⇒ 假画面）。
     *   取证背景见 shim_canvas_note 的注释：driver.so 伴随 munmap+mmap 成对换画布。 */
    shim_canvas_forget(addr, len);

    /* 设备页被解除映射后必须"撤防"，否则处理器会把普通缺址当成设备访问 */
    if (g_sfc_base && (unsigned long)addr >= (unsigned long)g_sfc_base
        && (unsigned long)addr < (unsigned long)g_sfc_base + g_sfc_pagelen) {
        note("[shim] SFC 设备撤防（munmap %p）：faults=%lu cmds=%lu unhandled=%lu mmio_trace_seq=%lu\n",
             addr, g_faults, g_cmds, g_unhandled, g_mmio_seq);
        sfc_disarm();
    }
    r = syscall(__NR_munmap, addr, len);

    /* 只报告 sfc_init 那一次映射（0x400），避免噪声 */
    if (len == 0x400) {
        note("[shim] munmap(addr,0x400)=%ld handle=%p g_sfc_reg=%p\n",
             r,
             *(void *volatile *)GUEST_ADDR_handle,
             *(void *volatile *)GUEST_ADDR_g_sfc_reg);
    }
    return (int)r;
}
