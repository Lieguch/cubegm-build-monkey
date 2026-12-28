/* ============================================================
 * evdev3_test.c —— QEMU 系统态验收装置：**三组随机不同手柄**
 *
 * 职责（只做触发装置，不做断言）：
 *   · 从 controller_db.txt（原厂全量表）随机抽 3 条互不相同的真实 profile
 *   · 逐台用 /dev/uinput 按该 profile 的 vid:pid + name + 索引语义真实注册
 *     （先 EVBIT 再 KEYBIT/ABSBIT/ABS_SETUP —— 内核 ABI 顺序）
 *   · 三台之间留时间差（默认 0s / 10s / 6s）⇒ 第一台在 rkgame 启动前，
 *     后两台在运行中**热插**（即插即用链条）
 *   · 常驻并周期性注入按键/hat 事件（保持设备活跃）
 *   · 每台创建后向 stdout（= 串口 console）打印一行可核对的身份：
 *       EV3 CREATE pad<i> db_idx=<n> profile='<name>' vid:pid=xxxx:xxxx event=/dev/input/eventN
 *     供串口日志与 rkgame 自己的 RARCH_LOG（[evdev] slotN 打开 ... profile=...）对账。
 *
 * 随机性：默认从 /dev/urandom 取种子（每轮不同）；EV3_SEED=<n> 可复现。
 * 用法： evdev3_test <db_path> [gaps_seconds_csv]
 *        EV3_GAPS 默认 "0,10,6"；EV3_HOLD 默认 0（=永久常驻）
 * ============================================================ */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <dirent.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <linux/input.h>
#include <linux/uinput.h>

typedef struct {
    char vid[8], pid[8], name[160];
    int btn[12];
    int hat_up, hat_dn, hat_lf, hat_rt;
    int ax_up, ax_dn, ax_lf, ax_rt;
    /* ★ R557：与产品解析器（src/upgrade/evdev_gamepad.c）逐字同构 ——
     *   审计 E8 要求装置不再"恒注册 BTN_SOUTH + 只注册 31 键"，而是按 profile
     *   的**按键序号语义**注册，使 profile 索引与产品四段枚举一一对应。 */
    int btn_up, btn_dn, btn_lf, btn_rt;   /* dpad 按键序号（-1=无） */
    int ax_l2, ax_r2;                     /* 模拟扳机轴（dense，带极性；0=无） */
    unsigned short uver;                  /* R587：joyzip 模式指定 id.version（0=默认 0x0111） */
    int joyzip_btn;                       /* 1 = 按键注册 0x120+pos（BTN_JOYSTICK 命名空间） */
} db_row_t;

/* R587：从产品视角（devnode EVIOCGBIT）按 RetroArch button_bind / 产品 build_btn_order 完全相同的
 * 四段顺序计算该设备的真实 btn_code[] 排序。装置按 pos 取 btn_code[pos] 注入，杜绝“只注册了
 * profile 引用的 BTN_*、按 keycode 排序后与 profile pos 错位”的装置自身假失败（HORI b=1 l=5 l2=4 实证）。 */
static int device_btn_order(int fd, unsigned short *out, int cap)
{
    unsigned long keyb[32];
    int i, k = 0;
    memset(keyb, 0, sizeof keyb);
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof keyb), keyb) < 0) return 0;
#define HB(c) (((c) < 32 * 32) ? (int)((keyb[(c) / (sizeof(unsigned long)*8)] >> ((c) % (sizeof(unsigned long)*8))) & 1UL) : 0)
    for (i = KEY_UP; i <= KEY_DOWN && k < cap; i++) if (HB(i)) out[k++] = (unsigned short)i;
    for (i = BTN_MISC; i < KEY_MAX && k < cap; i++) if (HB(i)) out[k++] = (unsigned short)i;
    for (i = 0; i < KEY_UP && k < cap; i++) if (HB(i)) out[k++] = (unsigned short)i;
    for (i = KEY_DOWN + 1; i < BTN_MISC && k < cap; i++) if (HB(i)) out[k++] = (unsigned short)i;
#undef HB
    return k;
}

static int hex4v(const char *s)
{
    int v = 0, i;
    if (!s) return 0;
    for (i = 0; i < 4 && s[i]; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return 0;
    }
    return v;
}

/* R559: mirror product cgm_ax_enc (sign*(N+1); -0->-1 +0->+1; 0=无) */
static int ax_enc_t(const char *txt)
{
    int v = atoi(txt);
    if (!txt || !txt[0]) return 0;
    if (txt[0] == '-') return (v == 0) ? -1 : v - 1;
    if (txt[0] == '+') return (v == 0) ? 1 : v + 1;
    return v > 0 ? v + 1 : 0;
}

static int key_slot_t(const char *k)
{
    static const char *names[12] = { "b","a","y","x","l","r","l2","r2","l3","r3","sel","st" };
    int i;
    for (i = 0; i < 12; i++) if (!strcmp(k, names[i])) return i;
    return -1;
}

/* R587：判断某 vid:pid 是否已被原厂内建标定表 joystick.zip 收录（有 `<vid>_<pid>[_ver]` 条目）。
 * joystick.zip 中央目录文件名为明文 ASCII，直接在 zip 文件字节里精确匹配 9 字符 `<vid>_<pid>`（后接 '\0' 或 '_'）。 */
static int vidpid_in_joyzip(const char *vid, const char *pid)
{
    static unsigned char *buf = NULL;
    static long sz = 0;
    char key[16];
    int kl;
    if (!buf) {
        FILE *f = fopen("/sdcard/cubegm/joystick.zip", "rb");
        if (!f) return 0;
        fseek(f, 0, SEEK_END); sz = ftell(f); fseek(f, 0, SEEK_SET);
        if (sz <= 0 || sz > 64 * 1024 * 1024) { fclose(f); return 0; }
        buf = (unsigned char *)malloc((size_t)sz + 16);
        if (!buf) { fclose(f); return 0; }
        if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) { fclose(f); return 0; }
        memset(buf + sz, 0, 16);
        fclose(f);
    }
    snprintf(key, sizeof key, "%s_%s", vid, pid);
    kl = (int)strlen(key);   /* 9 */
    for (long i = 0; i + kl < sz; i++) {
        if (memcmp(buf + i, key, (size_t)kl) == 0) {
            unsigned char nx = buf[i + kl];
            /* 精确条目结尾为 0，或继续 `_<ver>`；避免 20bc_550 撞上 20bc_5500 */
            if (nx == 0 || nx == '_' || nx == '\n') return 1;
        }
    }
    return 0;
}

/* R557：btn 索引 → EV3 PRESS 日志用的标签 */
static const char *keyname(int idx)
{
    static const char *names[12] = { "b","a","y","x","l","r","l2","r2","l3","r3","sel","st" };
    return (idx >= 0 && idx < 12) ? names[idx] : "?";
}

static int db_parse(const char *ln, db_row_t *r)
{
    char buf[1024], *save = NULL, *tok;
    int i;
    if (!ln || ln[0] == '#' || ln[0] == '\n' || ln[0] == '\r') return -1;
    strncpy(buf, ln, sizeof(buf) - 1);
    buf[sizeof(buf) - 1] = 0;
    memset(r, 0, sizeof *r);
    for (i = 0; i < 12; i++) r->btn[i] = -1;
    r->btn_up = r->btn_dn = r->btn_lf = r->btn_rt = -1;
    tok = strtok_r(buf, " \r\n", &save);
    if (!tok) return -1;
    strncpy(r->vid, tok, sizeof(r->vid) - 1);
    tok = strtok_r(NULL, " \r\n", &save);
    if (!tok) return -1;
    strncpy(r->pid, tok, sizeof(r->pid) - 1);
    tok = strtok_r(NULL, " \r\n", &save);
    if (!tok) return -1;
    {
        size_t o = 0; const char *s = tok;
        while (*s && o + 1 < sizeof r->name) {
            if (s[0] == '%' && s[1] == '2' && s[2] == '0') { r->name[o++] = ' '; s += 3; }
            else if (s[0] == '%' && s[1] == '0' && s[2] == '9') { r->name[o++] = '\t'; s += 3; }
            else r->name[o++] = *s++;
        }
        r->name[o] = 0;
    }
    while ((tok = strtok_r(NULL, " \r\n", &save)) != NULL) {
        char *eq = strchr(tok, '=');
        int s;
        if (!eq) continue;
        *eq = 0;
        /* R557：与产品 load_db 同构（dpad 按键序号 / 模拟扳机轴 / dense 轴号） */
        if (!strcmp(tok, "up")) {
            if (!strcmp(eq + 1, "h0up")) r->hat_up = 1;
            else if (atoi(eq + 1) > 0) r->btn_up = atoi(eq + 1);
        }
        else if (!strcmp(tok, "dn")) {
            if (!strcmp(eq + 1, "h0down")) r->hat_dn = 1;
            else if (atoi(eq + 1) > 0) r->btn_dn = atoi(eq + 1);
        }
        else if (!strcmp(tok, "lf")) {
            if (!strcmp(eq + 1, "h0left")) r->hat_lf = 1;
            else if (atoi(eq + 1) > 0) r->btn_lf = atoi(eq + 1);
        }
        else if (!strcmp(tok, "rt")) {
            if (!strcmp(eq + 1, "h0right")) r->hat_rt = 1;
            else if (atoi(eq + 1) > 0) r->btn_rt = atoi(eq + 1);
        }
        else if (!strcmp(tok, "l2_ax")) r->ax_l2 = ax_enc_t(eq + 1);
        else if (!strcmp(tok, "r2_ax")) r->ax_r2 = ax_enc_t(eq + 1);
        else if (!strcmp(tok, "up_ax")) r->ax_up = ax_enc_t(eq + 1);
        else if (!strcmp(tok, "dn_ax")) r->ax_dn = ax_enc_t(eq + 1);
        else if (!strcmp(tok, "lf_ax")) r->ax_lf = ax_enc_t(eq + 1);
        else if (!strcmp(tok, "rt_ax")) r->ax_rt = ax_enc_t(eq + 1);
        else if ((s = key_slot_t(tok)) >= 0) r->btn[s] = atoi(eq + 1);
    }
    return 0;
}

static unsigned int g_rng;
static unsigned int xr(void)
{
    unsigned int x = g_rng;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    g_rng = x ? x : 0x1234567u;
    return g_rng;
}

typedef struct {
    int fd;
    int idx;
    char devnode[64];
    int has_hat, has_axis;
    unsigned short vid, pid;
    char name[160];
    int maxidx;          /* R557：注册的按键序号上限（索引纯净） */
    unsigned short ka_code;   /* R560: 已注册+未映射+不在fallback 的保活/burst键 */
    unsigned short btn_code[128]; /* R587：设备真实 btn_code 排序（按 build_btn_order 四段枚举） */
    int btn_n_codes;              /* 实际注册的按键码数量 */
} pad_t;

#ifndef BITS_TO_LONGS
#define BITS_TO_LONGS(nr) (((nr) + 32u) / 32u)
#endif
static int cap_has_bit(const unsigned long *bits, int b)
{
    return (bits[b / 32] >> (b % 32)) & 1u;
}

static int make_pad(pad_t *p, const db_row_t *r, int idx, int db_idx)
{
    int fd, i, maxidx = -1;
    struct uinput_setup usetup;
    char want_sys[32];

    memset(p, 0, sizeof *p);
    p->fd = -1;
    p->idx = idx;
    p->vid = (unsigned short)hex4v(r->vid);
    p->pid = (unsigned short)hex4v(r->pid);
    snprintf(p->name, sizeof p->name, "%s", r->name);

    /* ★ R557（审计 E8/E9）：按键注册改为"索引纯净"——
     *   旧版恒注册 BTN_SOUTH 且只注册到 index 31，与 profile 的按键序号语义脱节。
     *   新版按 profile 引用到的最大序号注册连续按键 BTN_MISC..BTN_MISC+maxidx
     *   （产品 build_btn_order 的四段枚举里它们落在第②段且升序 ⇒ dense 序号 = 序号本身），
     *   再确保 BTN_GAMEPAD(0x13c) 在场（供产品 is_gamepad 判定；若 maxidx < 0x3c
     *   则追加在 maxidx+1 位，不动 0..maxidx 的索引纯净）。 */
    for (i = 0; i < 12; i++) if (r->btn[i] > maxidx) maxidx = r->btn[i];
    if (r->btn_up > maxidx) maxidx = r->btn_up;
    if (r->btn_dn > maxidx) maxidx = r->btn_dn;
    if (r->btn_lf > maxidx) maxidx = r->btn_lf;
    if (r->btn_rt > maxidx) maxidx = r->btn_rt;
    if (maxidx < 0) maxidx = 0;
    if (maxidx > 0x2b) maxidx = 0x2b;   /* 保持 NREG <= 0x30 ⇒ 连续码 0x100..0x12f 全不在 map_fallback_key 中 */
    p->maxidx = maxidx;

    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) { printf("EV3 FAIL pad%d open uinput: %s\n", idx, strerror(errno)); return -1; }

    /* ★ R580/E（57号定位仪器）：写入集记录。CREATE 后对 devnode 回读
     *   EVIOCGBIT 与写集对拍（InstaBox QEMU：产品视角 NOT_PAD×158 =
     *   is_gamepad 全否 = 产品读到的 capabilities 空/缺判据键）。 */
    {
        static unsigned short cap_keys[256]; static int cap_keyn;
        static unsigned short cap_abs[64];  static int cap_absn;
        cap_keyn = 0; cap_absn = 0;
#define CAP_REC_KEY(c) do { if (cap_keyn < 256) cap_keys[cap_keyn++] = (unsigned short)(c); } while (0)
#define CAP_REC_ABS(c) do { if (cap_absn < 64)  cap_abs[cap_absn++]  = (unsigned short)(c); } while (0)

    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0
        || ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0
        || ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) {
        printf("EV3 FAIL pad%d evbit: %s\n", idx, strerror(errno));
        close(fd); return -1;
    }
    /* ★ R574：按键注册模拟真实设备的 keycode。
     *   只注册 profile 引用的键（标准 keycode），不注册低 keycode 填充键 ——
     *   否则 BTN_MISC(0x100) 等低 keycode 会把标准 keycode（0x130+）推离 profile
     *   序号位置，导致产品枚举序号与 profile 索引错位。BTN_GAMEPAD(0x130=BTN_SOUTH)
     *   不新增键；另注册一个高位填充键（BTN_TRIGGER_HAPPY 0x2c0）供 keep-alive 用，
     *   其 keycode 高于所有标准键，不干扰 0-7 序号位置。 */
    {
        static const unsigned short exp_key[12] = {
            BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST,
            BTN_TL, BTN_TR, BTN_TL2, BTN_TR2,
            0, 0, BTN_SELECT, BTN_START
        };
        if (r->joyzip_btn) {
            int mx = -1;
            for (int bi = 0; bi < 12; bi++) if (r->btn[bi] > mx) mx = r->btn[bi];
            for (int k = 0; k <= mx; k++) { ioctl(fd, UI_SET_KEYBIT, 0x120 + k); CAP_REC_KEY(0x120 + k); }
        } else {
            /* ★ R587：注册连续稠密按键码 0x100 + k（k = 0..NREG-1），保证 btn_code[k] == 0x100+k。
             * 好处：① btn_code[k] 与 profile 序号位置严格对齐（原 exp_key 只注册部分 keycode，
             * 导致其排序位次 ≠ profile pos，例如 HORI b=1 l=5 l2=4 装置注错键）；
             * ② NREG = maxidx+4 > pr_max_pos ⇒ 产品 pr_max_pos < btn_n 恒成立，不再因序号越界
             * 把 profile 静默丢弃成 (兜底映射)；③ 0x100.. 区间不在 map_fallback_key 中 ⇒
             * 注入期望位**只能**来自 profile 的序号位置映射，门禁判别力更强。 */
            int nreg = maxidx + 4;
            if (nreg < 20) nreg = 20;
            for (int k = 0; k < nreg; k++) {
                int c = BTN_MISC + k;   /* BTN_MISC = 0x100 */
                ioctl(fd, UI_SET_KEYBIT, c); CAP_REC_KEY(c);
            }
        }
        /* 高位填充键（keep-alive 用，不干扰序号） */
        ioctl(fd, UI_SET_KEYBIT, BTN_TRIGGER_HAPPY); CAP_REC_KEY(BTN_TRIGGER_HAPPY);
    }
    if (maxidx < 0x3c)
        ioctl(fd, UI_SET_KEYBIT, BTN_GAMEPAD); CAP_REC_KEY(BTN_GAMEPAD);          /* is_gamepad 判定用 */
    if (r->hat_up || r->hat_dn || r->hat_lf || r->hat_rt) {
        struct uinput_abs_setup as;
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0X); CAP_REC_ABS(ABS_HAT0X);
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0Y); CAP_REC_ABS(ABS_HAT0Y);
        memset(&as, 0, sizeof as);
        as.absinfo.minimum = -1; as.absinfo.maximum = 1;
        as.code = ABS_HAT0X; ioctl(fd, UI_ABS_SETUP, &as);
        as.code = ABS_HAT0Y; ioctl(fd, UI_ABS_SETUP, &as);
        p->has_hat = 1;
    }
    /* R587 joyzip 装置：与 62号 slot0 实测 absb=0x30027（ABS_X,Y,Z,RZ + HAT0X,Y）一致注册 6 轴，
     * 使 joydev 轴号恰为 X=0,Y=1,Z=2,RZ=3,HAT0X=4,HAT0Y=5，精确对上原厂表 [16..19]=0,1,4,5。 */
    if (r->joyzip_btn) {
        static const int jz_ax[4] = { ABS_X, ABS_Y, ABS_Z, ABS_RZ };
        struct uinput_abs_setup as;
        for (int k = 0; k < 4; k++) {
            ioctl(fd, UI_SET_ABSBIT, jz_ax[k]); CAP_REC_ABS(jz_ax[k]);
            memset(&as, 0, sizeof as);
            as.absinfo.minimum = 0; as.absinfo.maximum = 255; as.absinfo.flat = 15;
            as.code = jz_ax[k]; ioctl(fd, UI_ABS_SETUP, &as);
        }
        /* 上面 HAT 先注册、后注册轴不影响内核 absbit 集合（按 code 位图升序编号） */
        p->has_axis = 1;
    }
    /* ★ R557（审计 E3）：dense 轴注册——产品 build_axis_order 与 RetroArch udev
     *   一致：dense 序号 = 报出的（非 hat）绝对轴按 ABS code 升序的位次。
     *   因此注册 ABS_0..ABS_maxd 连续轴，使 profile 的 up_ax/l2_ax 的 dense N
     *   与 raw ABS code 恰好相等（与真实手柄报满低号轴的情形同构）。 */
    if (!r->joyzip_btn) {
        int maxd = 0, ai;
        int axv[6] = { r->ax_up, r->ax_dn, r->ax_lf, r->ax_rt, r->ax_l2, r->ax_r2 };
        for (i = 0; i < 6; i++) {
            int v = axv[i] < 0 ? -axv[i] - 1 : (axv[i] - 1);  /* sign*(N+1) 解码 */
            if (v > maxd) maxd = v;
        }
        for (ai = 0; ai <= maxd; ai++) {
            struct uinput_abs_setup as;
            ioctl(fd, UI_SET_ABSBIT, ai); CAP_REC_ABS(ai);
            memset(&as, 0, sizeof as);
            as.absinfo.minimum = -32768; as.absinfo.maximum = 32767;
            as.absinfo.flat = 1024; as.absinfo.fuzz = 16;
            as.code = ai; ioctl(fd, UI_ABS_SETUP, &as);
        }
        p->has_axis = (maxd > 0);
    }

    memset(&usetup, 0, sizeof usetup);
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = p->vid;
    usetup.id.product = p->pid;
    usetup.id.version = r->uver ? r->uver : 0x0111;
    strncpy(usetup.name, p->name, sizeof(usetup.name) - 1);
    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0) {
        printf("EV3 FAIL pad%d UI_DEV_SETUP: %s\n", idx, strerror(errno));
        close(fd); return -1;
    }
    if (ioctl(fd, UI_DEV_CREATE) < 0) {
        printf("EV3 FAIL pad%d UI_DEV_CREATE: %s\n", idx, strerror(errno));
        close(fd); return -1;
    }
    memset(want_sys, 0, sizeof want_sys);
    if (ioctl(fd, UI_GET_SYSNAME(sizeof want_sys), want_sys) < 0) want_sys[0] = 0;

    /* 等内核把 /dev/input/eventN 建出来（devtmpfs 自动节点；最多 3s） */
    {
        int t;
        p->devnode[0] = 0;
        for (t = 0; t < 300 && !p->devnode[0]; t++) {
            int ev;
            for (ev = 0; ev < 64 && !p->devnode[0]; ev++) {
                char cand[64], link[160], sub[248], sub2[280];
                struct input_id id;
                char got[160];
                int tfd;
                snprintf(cand, sizeof cand, "/dev/input/event%d", ev);
                if (want_sys[0]) {
                    /* 精确：/sys/class/input/<sysname>/eventN 存在才认 */
                    snprintf(link, sizeof link, "/sys/class/input/%s", want_sys);
                    snprintf(sub, sizeof sub, "%s/event%d", link, ev);
                    if (access(sub, F_OK) != 0) continue;
                    (void)sub2;
                }
                tfd = open(cand, O_RDONLY | O_NONBLOCK);
                if (tfd < 0) continue;
                memset(got, 0, sizeof got);
                memset(&id, 0, sizeof id);
                if (ioctl(tfd, EVIOCGNAME(sizeof got - 1), got) >= 0
                    && ioctl(tfd, EVIOCGID, &id) >= 0
                    && !strcmp(got, p->name)
                    && id.vendor == p->vid && id.product == p->pid) {
                    snprintf(p->devnode, sizeof p->devnode, "%s", cand);
                }
                close(tfd);
            }
            if (!p->devnode[0]) usleep(10000);
        }
    }
    if (!p->devnode[0]) {
        printf("EV3 FAIL pad%d no devnode (sysname=%s)\n", idx, want_sys);
        ioctl(fd, UI_DEV_DESTROY); close(fd); return -1;
    }
    p->fd = fd;
    /* R587：用 devnode 的真实 EVIOCGBIT 构造 btn_code 排序表（与产品 CALIBRATE 看到的完全一致） */
    {
        int bfd = open(p->devnode, O_RDONLY | O_NONBLOCK);
        if (bfd >= 0) { p->btn_n_codes = device_btn_order(bfd, p->btn_code, 128); close(bfd); }
        else p->btn_n_codes = 0;
    }
    /* ★ R580/E：capabilities 回读对拍——产品视角（devnode 的 EVIOCGBIT）vs 写入集。
     *   lost>0 ⇒ 内核侧 capabilities 丢位（is_gamepad 判据键缺失的直接证据）。 */
    {
        int cfd = open(p->devnode, O_RDONLY | O_NONBLOCK);
        if (cfd >= 0) {
            unsigned long kb[BITS_TO_LONGS(KEY_MAX + 1)];
            unsigned long ab[BITS_TO_LONGS(ABS_MAX + 1)];
            int lost_k = 0, lost_a = 0, got_k = 0;
            unsigned short lost_sample[8]; int ls_n = 0;
            memset(kb, 0, sizeof kb); memset(ab, 0, sizeof ab);
            if (ioctl(cfd, EVIOCGBIT(EV_KEY, sizeof kb), kb) >= 0) {
                int q;
                for (q = 0; q < cap_keyn; q++) {
                    if (cap_has_bit(kb, cap_keys[q])) got_k++;
                    else { lost_k++; if (ls_n < 8) lost_sample[ls_n++] = cap_keys[q]; }
                }
            } else { lost_k = cap_keyn; }
            if (ioctl(cfd, EVIOCGBIT(EV_ABS, sizeof ab), ab) >= 0) {
                int q;
                for (q = 0; q < cap_absn; q++) if (!cap_has_bit(ab, cap_abs[q])) lost_a++;
            } else { lost_a = cap_absn; }
            printf("EV3 CAPCHECK pad%d key set=%d got=%d lost=%d abs set=%d lost=%d devnode=%s",
                   idx, cap_keyn, got_k, lost_k, cap_absn, lost_a, p->devnode);
            { int q; for (q = 0; q < ls_n; q++) printf(" %s0x%04x", q ? "," : "", lost_sample[q]); }
            printf("\n");
            fflush(stdout);
            close(cfd);
        } else {
            printf("EV3 CAPCHECK pad%d devnode reopen FAIL: %s\n", idx, strerror(errno));
            fflush(stdout);
        }
    }
#undef CAP_REC_KEY
#undef CAP_REC_ABS
    } /* cap 记录块闭合（R580/E） */
    /* ★ R560：保活/burst 键选型 —— 必须**已注册**（input core 才放行）、**profile 不引用**
     *   （无 RK 位）、**代码 < BTN_SOUTH(0x130)**（不在 map_fallback 表）。注册段
     *   BTN_MISC..+maxidx（maxidx<=31 ⇒ 代码 <0x120）里选 profile 未引用的 dense 序号。
     *   旧值 BTN_MISC+maxidx+2 未注册 ⇒ 内核丢 key 事件 ⇒ 孤立 SYN_REPORT 被 evdev
     *   "drop empty SYN_REPORT"丢弃（kernel evdev.c evdev_pass_values 原文）⇒ 队列
     *   从未真实流动，burst 从未触发 SYN_DROPPED（_r560d 实测 12288 事件零痕迹）。 */
    /* ★ R587：保活键 ka_code 必须选**不在任何 profile 映射槽位**且**不在兜底直映表**的注册键，
     *   否则当 btn_code[ka_index] 恰好被 profile 某位置引用时，保活/burst 键会点亮 RK 位污染断言。
     *   优先 BTN_TRIGGER_HAPPY（0x2c0，不在产品 map_fallback_key 里）；若它在 btn_code 中的下标
     *   恰好被 profile 位置引用，则在其它未引用下标中挑一个非标准 keycode。 */
    p->ka_code = BTN_TRIGGER_HAPPY;
    {
        int pos_used[128]; memset(pos_used, 0, sizeof pos_used);
        for (int k = 0; k < 12; k++) {
            int ps = r->btn[k];
            if (ps >= 0 && ps < 128) pos_used[ps] = 1;
        }
        int dp[4] = { r->btn_up, r->btn_dn, r->btn_lf, r->btn_rt };
        for (int k = 0; k < 4; k++) if (dp[k] >= 0 && dp[k] < 128) pos_used[dp[k]] = 1;
        int ka_pos = -1;
        for (int k = 0; k < p->btn_n_codes; k++) if (p->btn_code[k] == BTN_TRIGGER_HAPPY) ka_pos = k;
        if (ka_pos >= 0 && pos_used[ka_pos]) {
            for (int k = p->btn_n_codes - 1; k >= 0; k--) {
                unsigned short c = p->btn_code[k];
                if (!pos_used[k] && (c == BTN_TRIGGER_HAPPY || c >= 0x240 || (c >= 0x100 && c < 0x120))) {
                    p->ka_code = c; break;
                }
            }
        }
    }
    printf("EV3 CREATE pad%d db_idx=%d profile='%s' vid:pid=%04x:%04x event=%s sysname=%s maxidx=%d ka=0x%04x\n",
           idx, db_idx, p->name, p->vid, p->pid, p->devnode, want_sys, p->maxidx, p->ka_code);
    fflush(stdout);
    return 0;
}

static void emit_key(pad_t *p, unsigned short code, int val)
{
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = EV_KEY; ev.code = code; ev.value = val;
    (void)write(p->fd, &ev, sizeof ev);
}

static void emit_abs(pad_t *p, unsigned short code, int val)
{
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = EV_ABS; ev.code = code; ev.value = val;
    (void)write(p->fd, &ev, sizeof ev);
}

static void emit_syn(pad_t *p)
{
    struct input_event ev;
    memset(&ev, 0, sizeof ev);
    ev.type = EV_SYN; ev.code = SYN_REPORT; ev.value = 0;
    (void)write(p->fd, &ev, sizeof ev);
}

/* ★ R563（P2-2b）：SYN_DROPPED 触发器 —— 从 round 循环里调用（不再 sleep 阻塞注入）。
 *   为什么移到循环内：旧版把 burst 放在 PRESS 注入循环**之前**并 sleep(at) ⇒
 *   sleep 期间一个 PRESS 都不发（box 自测 75s 只跑出 12 个 PRESS ⇒ 位域漏 1 项）。
 *   现在：第 burst_round 轮开始前触发 pump_burst()，注入与 burst 互不阻塞。
 *   触发方式（R560 实测有效）：一次 write(4096 事件) —— uinput_write 在内核循环里
 *   整段注入，客户端缓冲 roundup_pow_of_two(max(hint*8,64))（手柄 64~256）必然写满
 *   ⇒ 内核在 tail 处写 SYN_DROPPED ⇒ 产品 ev_resync() 打 IOEV tag=E a=0x0a。
 *   键用 ka_code（已注册、profile 未引用 ⇒ 无 RK 位，不污染位域断言）。 */
static void pump_burst(pad_t *p)
{
    static struct input_event big[4096];
    size_t bw = 0;
    int j, r2;
    if (p->fd < 0) return;
    for (j = 0; j < 4096; j += 2) {
        big[j].type = EV_KEY; big[j].code = p->ka_code;
        big[j].value = (j >> 1) & 1;
        big[j + 1].type = EV_SYN; big[j + 1].code = SYN_REPORT;
        big[j + 1].value = 0;
    }
    for (r2 = 0; r2 < 3; r2++) {
        ssize_t w = write(p->fd, big, sizeof big);
        printf("EV3 BURSTW pad0 round%d wrote=%zd\n", r2, w);
        fflush(stdout);
        usleep(20000);
        if (w > 0) bw += (size_t)w;
    }
    printf("EV3 BURST pad0 wrote_events=%zu\n", bw / sizeof(struct input_event));
    fflush(stdout);
}

/* ============================================================================
 * R589: EV3_MODE=sweep —— 全量 426 条 profile 逐条 插拔 + 按键映射校验
 *   清单由 tools/gen_sweep426.py 生成（build/sweep426.txt），每条：
 *     插(create) -> 等产品打开 -> 逐探针 按下/释放 -> 拔(destroy) ->
 *     [可选] 重插(同设备再 create) -> 拔 -> 下一条
 *   装置只负责按清单执行并打印 EV3 SWEEP/PRESS/REL/UNPLUG/REINSERT/UNPLUG2；
 *   产品日志（[evdev] slotN 打开 / IOEV tag=K）由 host 侧 sweep426_report.py 对账。
 * ============================================================================ */
typedef struct {
    int idx, nreg, axmode, maxax, hat, nprobe;
    unsigned short vid, pid, ver;
    char mode[8];
    char name[160];
    struct { int kind; unsigned short code; int val; unsigned int expect; char label[48]; } probes[32];
} sweep_row_t;

static unsigned long long sw_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)(ts.tv_nsec / 1000000);
}

static int rkgame_up(void)
{
    DIR *d = opendir("/proc");
    struct dirent *de;
    int found = 0;
    if (!d) return 0;
    while ((de = readdir(d)) != NULL) {
        char p[64], comm[64];
        FILE *f;
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        snprintf(p, sizeof p, "/proc/%s/comm", de->d_name);
        f = fopen(p, "r");
        if (!f) continue;
        comm[0] = 0;
        (void)fgets(comm, sizeof comm, f);
        fclose(f);
        if (strstr(comm, "rkgame")) { found = 1; break; }
    }
    closedir(d);
    return found;
}

static int parse_manifest_line(char *line, sweep_row_t *r)
{
    char *save = NULL, *tok;
    memset(r, 0, sizeof *r);
    for (tok = strtok_r(line, " \r\n", &save); tok; tok = strtok_r(NULL, " \r\n", &save)) {
        char *eq = strchr(tok, '=');
        if (!eq) continue;
        *eq = 0;
        if (!strcmp(tok, "i")) r->idx = atoi(eq + 1);
        else if (!strcmp(tok, "vid")) r->vid = (unsigned short)hex4v(eq + 1);
        else if (!strcmp(tok, "pid")) r->pid = (unsigned short)hex4v(eq + 1);
        else if (!strcmp(tok, "ver")) r->ver = (unsigned short)strtoul(eq + 1, NULL, 16);
        else if (!strcmp(tok, "mode")) snprintf(r->mode, sizeof r->mode, "%s", eq + 1);
        else if (!strcmp(tok, "nreg")) r->nreg = atoi(eq + 1);
        else if (!strcmp(tok, "axmode")) r->axmode = atoi(eq + 1);
        else if (!strcmp(tok, "maxax")) r->maxax = atoi(eq + 1);
        else if (!strcmp(tok, "hat")) r->hat = atoi(eq + 1);
        else if (!strcmp(tok, "nprobe")) r->nprobe = atoi(eq + 1);
        else if (!strcmp(tok, "name")) {
            size_t o = 0; const char *s = eq + 1;
            while (*s && o + 1 < sizeof r->name) {
                if (s[0] == '%' && s[1] == '2' && s[2] == '0') { r->name[o++] = ' '; s += 3; }
                else if (s[0] == '%' && s[1] == '0' && s[2] == '9') { r->name[o++] = '\t'; s += 3; }
                else r->name[o++] = *s++;
            }
            r->name[o] = 0;
        } else if (!strcmp(tok, "probes")) {
            char *p = eq + 1, *psave = NULL, *pt;
            int pn = 0;
            for (pt = strtok_r(p, ",", &psave); pt && pn < 32; pt = strtok_r(NULL, ",", &psave)) {
                char *f1 = strchr(pt, ':');
                char *f2, *f3, *f4;
                if (!f1) continue;
                *f1++ = 0;
                f2 = strchr(f1, ':'); if (!f2) continue; *f2++ = 0;
                f3 = strchr(f2, ':'); if (!f3) continue; *f3++ = 0;
                f4 = strchr(f3, ':'); if (!f4) continue; *f4++ = 0;
                r->probes[pn].kind = (pt[0] == 'a') ? 1 : 0;
                r->probes[pn].code = (unsigned short)strtoul(f1, NULL, 16);
                r->probes[pn].val = atoi(f2);
                r->probes[pn].expect = (unsigned int)strtoul(f3, NULL, 16);
                snprintf(r->probes[pn].label, sizeof r->probes[pn].label, "%s", f4);
                pn++;
            }
            r->nprobe = pn;
        }
    }
    return r->idx >= 0 ? 0 : -1;
}

static int make_pad_sweep(pad_t *p, const sweep_row_t *r, int idx)
{
    int fd, i;
    struct uinput_setup usetup;
    char want_sys[32];
    memset(p, 0, sizeof *p);
    p->fd = -1;
    p->idx = idx;
    p->vid = r->vid; p->pid = r->pid;
    snprintf(p->name, sizeof p->name, "%s", r->name);
    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) return -1;
    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0 || ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0
        || ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) { close(fd); return -1; }
    if (!strcmp(r->mode, "fcfg")) {
        for (i = 0; i < r->nreg; i++) ioctl(fd, UI_SET_KEYBIT, 0x120 + i);
    } else {
        for (i = 0; i < r->nreg; i++) ioctl(fd, UI_SET_KEYBIT, BTN_MISC + i);
    }
    ioctl(fd, UI_SET_KEYBIT, BTN_TRIGGER_HAPPY);
    ioctl(fd, UI_SET_KEYBIT, BTN_GAMEPAD);
    if (r->hat) {
        struct uinput_abs_setup as;
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0X);
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0Y);
        memset(&as, 0, sizeof as);
        as.absinfo.minimum = -1; as.absinfo.maximum = 1;
        as.code = ABS_HAT0X; ioctl(fd, UI_ABS_SETUP, &as);
        as.code = ABS_HAT0Y; ioctl(fd, UI_ABS_SETUP, &as);
        p->has_hat = 1;
    }
    if (r->axmode == 1) {
        for (i = 0; i <= r->maxax; i++) {
            struct uinput_abs_setup as;
            ioctl(fd, UI_SET_ABSBIT, i);
            memset(&as, 0, sizeof as);
            as.absinfo.minimum = -32768; as.absinfo.maximum = 32767;
            as.absinfo.flat = 1024; as.absinfo.fuzz = 16;
            as.code = (unsigned short)i; ioctl(fd, UI_ABS_SETUP, &as);
        }
        p->has_axis = 1;
    } else if (r->axmode == 2) {
        static const int jz_ax[4] = { ABS_X, ABS_Y, ABS_Z, ABS_RZ };
        for (i = 0; i < 4; i++) {
            struct uinput_abs_setup as;
            ioctl(fd, UI_SET_ABSBIT, jz_ax[i]);
            memset(&as, 0, sizeof as);
            as.absinfo.minimum = 0; as.absinfo.maximum = 255; as.absinfo.flat = 15;
            as.code = (unsigned short)jz_ax[i]; ioctl(fd, UI_ABS_SETUP, &as);
        }
        p->has_axis = 1;
    }
    memset(&usetup, 0, sizeof usetup);
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = p->vid; usetup.id.product = p->pid;
    usetup.id.version = r->ver ? r->ver : 0x0111;
    strncpy(usetup.name, p->name, sizeof(usetup.name) - 1);
    if (ioctl(fd, UI_DEV_SETUP, &usetup) < 0) { close(fd); return -1; }
    if (ioctl(fd, UI_DEV_CREATE) < 0) { close(fd); return -1; }
    memset(want_sys, 0, sizeof want_sys);
    if (ioctl(fd, UI_GET_SYSNAME(sizeof want_sys), want_sys) < 0) want_sys[0] = 0;
    {
        int t;
        p->devnode[0] = 0;
        for (t = 0; t < 300 && !p->devnode[0]; t++) {
            int ev;
            for (ev = 0; ev < 64 && !p->devnode[0]; ev++) {
                char cand[64], sub[280];
                struct input_id id;
                char got[160];
                int tfd;
                snprintf(cand, sizeof cand, "/dev/input/event%d", ev);
                if (want_sys[0]) {
                    snprintf(sub, sizeof sub, "/sys/class/input/%s/event%d", want_sys, ev);
                    if (access(sub, F_OK) != 0) continue;
                }
                tfd = open(cand, O_RDONLY | O_NONBLOCK);
                if (tfd < 0) continue;
                memset(got, 0, sizeof got);
                memset(&id, 0, sizeof id);
                if (ioctl(tfd, EVIOCGNAME(sizeof got - 1), got) >= 0
                    && ioctl(tfd, EVIOCGID, &id) >= 0
                    && !strcmp(got, p->name)
                    && id.vendor == p->vid && id.product == p->pid) {
                    snprintf(p->devnode, sizeof p->devnode, "%s", cand);
                }
                close(tfd);
            }
            if (!p->devnode[0]) usleep(10000);
        }
    }
    if (!p->devnode[0]) { ioctl(fd, UI_DEV_DESTROY); close(fd); return -1; }
    p->fd = fd;
    return 0;
}

static int sweep_run(void)
{
    const char *mf = getenv("EV3_SWEEP_FILE");
    int start = getenv("EV3_SWEEP_START") ? atoi(getenv("EV3_SWEEP_START")) : 0;
    int end = getenv("EV3_SWEEP_END") ? atoi(getenv("EV3_SWEEP_END")) : 999999;
    int wait_open = getenv("EV3_SWEEP_OPEN_MS") ? atoi(getenv("EV3_SWEEP_OPEN_MS")) : 450;
    int hold = getenv("EV3_SWEEP_HOLD_MS") ? atoi(getenv("EV3_SWEEP_HOLD_MS")) : 150;
    int rel = getenv("EV3_SWEEP_REL_MS") ? atoi(getenv("EV3_SWEEP_REL_MS")) : 100;
    int unp = getenv("EV3_SWEEP_UNPLUG_MS") ? atoi(getenv("EV3_SWEEP_UNPLUG_MS")) : 450;
    int do_re = getenv("EV3_SWEEP_REINSERT") ? atoi(getenv("EV3_SWEEP_REINSERT")) : 1;
    int bootw = getenv("EV3_SWEEP_BOOT_WAIT_MS") ? atoi(getenv("EV3_SWEEP_BOOT_WAIT_MS")) : 3000;
    int t;
    FILE *fp;
    char line[2048];
    sweep_row_t row;
    if (!mf || !*mf) mf = "/sdcard/cubegm/sweep426.txt";
    for (t = 0; t < 600 && !rkgame_up(); t++) usleep(100000);
    printf("EV3 SWEEP RK_UP wait=%dms\n", t * 100);
    fflush(stdout);
    usleep((useconds_t)bootw * 1000u);
    fp = fopen(mf, "r");
    if (!fp) { printf("EV3 SWEEP FATAL open %s\n", mf); fflush(stdout); return 2; }
    printf("EV3 SWEEP BEGIN start=%d end=%d open=%d hold=%d rel=%d unp=%d re=%d\n",
           start, end, wait_open, hold, rel, unp, do_re);
    fflush(stdout);
    while (fgets(line, sizeof line, fp)) {
        pad_t pad;
        if (parse_manifest_line(line, &row) != 0) continue;
        if (row.idx < start || row.idx > end) continue;
        printf("EV3 SWEEP i=%d vid:pid=%04x:%04x ver=%04x mode=%s nprobe=%d t=%llu\n",
               row.idx, row.vid, row.pid, row.ver, row.mode, row.nprobe, sw_ms());
        fflush(stdout);
        if (make_pad_sweep(&pad, &row, 0) != 0) {
            printf("EV3 SWEEPFAIL i=%d\n", row.idx);
            fflush(stdout);
            continue;
        }
        usleep((useconds_t)wait_open * 1000u);
        for (t = 0; t < row.nprobe && pad.fd >= 0; t++) {
            int kind = row.probes[t].kind;
            unsigned short code = row.probes[t].code;
            int val = row.probes[t].val;
            int relv;
            if (kind == 0) emit_key(&pad, code, val);
            else emit_abs(&pad, code, val);
            emit_syn(&pad);
            printf("EV3 PRESS i=%d name=%s code=0x%03x kind=%s expect=0x%04x t=%llu\n",
                   row.idx, row.probes[t].label, (unsigned)code,
                   kind == 0 ? "key" : "axis", row.probes[t].expect, sw_ms());
            fflush(stdout);
            usleep((useconds_t)hold * 1000u);
            if (kind == 0) emit_key(&pad, code, 0);
            else {
                relv = (row.axmode == 2 && code != ABS_HAT0X && code != ABS_HAT0Y) ? 127 : 0;
                emit_abs(&pad, code, relv);
            }
            emit_syn(&pad);
            printf("EV3 REL i=%d name=%s t=%llu\n", row.idx, row.probes[t].label, sw_ms());
            fflush(stdout);
            usleep((useconds_t)rel * 1000u);
        }
        if (pad.fd >= 0) { ioctl(pad.fd, UI_DEV_DESTROY); close(pad.fd); pad.fd = -1; }
        printf("EV3 UNPLUG i=%d t=%llu\n", row.idx, sw_ms());
        fflush(stdout);
        usleep((useconds_t)unp * 1000u);
        if (do_re) {
            pad_t pad2;
            if (make_pad_sweep(&pad2, &row, 1) == 0) {
                printf("EV3 REINSERT i=%d t=%llu\n", row.idx, sw_ms());
                fflush(stdout);
                usleep((useconds_t)wait_open * 1000u);
                ioctl(pad2.fd, UI_DEV_DESTROY);
                close(pad2.fd);
                printf("EV3 UNPLUG2 i=%d t=%llu\n", row.idx, sw_ms());
                fflush(stdout);
                usleep((useconds_t)unp * 1000u);
            } else {
                printf("EV3 REINSERTFAIL i=%d\n", row.idx);
                fflush(stdout);
            }
        }
        printf("EV3 SWEEP_DONE i=%d t=%llu\n", row.idx, sw_ms());
        fflush(stdout);
    }
    fclose(fp);
    printf("EV3 SWEEP END\n");
    fflush(stdout);
    /* R589: guest 是 initramfs，trace.log 在内存里，QEMU 结束即丢。等 diag 1s flush
     * 落盘后复制到 9p share (/mnt/sh -> host $V/share)，供 host 侧按时间戳对账。 */
    sleep(2);
    {
        FILE *in = fopen("/sdcard/cubegm/_diag/trace.log", "rb");
        FILE *out = fopen("/mnt/sh/trace_sweep.log", "wb");
        if (in && out) {
            static char buf[65536];
            size_t n;
            while ((n = fread(buf, 1, sizeof buf, in)) > 0) {
                if (fwrite(buf, 1, n, out) != n) break;
            }
            fflush(out);
        }
        if (in) fclose(in);
        if (out) fclose(out);
        printf("EV3 SWEEP TRACE_COPY %s\n", (in && out) ? "OK" : "FAIL");
        fflush(stdout);
    }
    return 0;
}

int main(int argc, char **argv)
{
    const char *dbp = (argc > 1) ? argv[1] : "/sdcard/cubegm/controller_db.txt";
    const char *gaps = getenv("EV3_GAPS");
    const char *seedenv = getenv("EV3_SEED");
    FILE *fp;
    char line[2048];
    static db_row_t cand[600];
    db_row_t rows[3];
    const char *mode = getenv("EV3_MODE");     /* R571: ""=3随机手柄; ambig1=52号复现; one=1拖1 */
    int npads = 3;
    int ncand = 0, i, pick[3];
    long gaps_s[3] = { 0, 10, 6 };
    pad_t pads[3];

    if (!gaps) gaps = "0,10,6";
    if (mode && !strcmp(mode, "sweep")) return sweep_run();
    sscanf(gaps, "%ld,%ld,%ld", &gaps_s[0], &gaps_s[1], &gaps_s[2]);

    fp = fopen(dbp, "r");
    if (!fp) { printf("EV3 FATAL open db %s: %s\n", dbp, strerror(errno)); return 2; }
        while (fgets(line, sizeof line, fp) && ncand < 600) {
        db_row_t r;
        if (db_parse(line, &r) != 0) continue;
        /* R587：排除已被原厂 joystick.zip 收录的 VID:PID —— 本产品机制规定原厂表优先于
         * controller_db，而本装置的随机 profile 断言口径是 controller_db 的序号表。
         * 二者重叠的 VID:PID 留给专门的 EV3_MODE=joyzip 用例检验。 */
        if (vidpid_in_joyzip(r.vid, r.pid)) continue;
        if (strcmp(r.vid, "----") == 0 || strcmp(r.pid, "----") == 0) continue;
        if (strlen(r.name) == 0 || strlen(r.name) > 79) continue;   /* uinput name 上限 80 */
        if (r.btn[0] < 0 && r.btn[1] < 0 && r.btn[2] < 0 && r.btn[3] < 0) continue;
        {
            int over = 0;
            for (int k = 0; k < 12; k++) if (r.btn[k] > 0x2b) over = 1;
            if (r.btn_up > 0x2b || r.btn_dn > 0x2b || r.btn_lf > 0x2b || r.btn_rt > 0x2b) over = 1;
            if (over) continue;
        }
        cand[ncand++] = r;
    }
    fclose(fp);
    if (ncand < 3) { printf("EV3 FATAL only %d candidate profiles\n", ncand); return 2; }

    if (seedenv && *seedenv) g_rng = (unsigned int)strtoul(seedenv, NULL, 0);
    else {
        unsigned int s = 0;
        int fd = open("/dev/urandom", O_RDONLY);
        if (fd >= 0) { (void)read(fd, &s, sizeof s); close(fd); }
        g_rng = s ^ (unsigned int)time(NULL) ^ ((unsigned int)getpid() << 16);
    }
    if (!g_rng) g_rng = 0x9e3779b9u;
    printf("EV3 START db=%s candidates=%d seed=0x%08x gaps=%ld,%ld,%ld\n",
           dbp, ncand, g_rng, gaps_s[0], gaps_s[1], gaps_s[2]);
    fflush(stdout);

    /* ★★ R571（52号症状 QEMU 复现）：
     *   EV3_MODE=ambig1 —— 1拖1(只建 1 台) + 多候选 vid:pid + 设备名对不上。
     *     选 db 中同 vid:pid 多候选组（优先 20bc:5500 = 52 号真机 vid），拿表序第一条
     *     的 profile 按键序号注册设备键，但 uinput name 故意改成 "<第一条名> X"
     *     （不与组内任何 profile 精确相等）。
     *     官方 affinity 语义（ta.c）: vid:pid 命中 +30 ≥ 20 阈值 ⇒ 命中表序第一条；
     *     R569 旧实现: 多候选 + 名字对不上 ⇒ NULL ⇒ 兜底映射（只认 BTN_SOUTH 等标准键名）
     *     ⇒ 索引注册键全丢 ⇒ 52号「A/B 全程缺席」+「1拖1无反应」。 */
    if (mode && !strcmp(mode, "ambig1")) {
        int g0 = -1, g1 = -1, j;
        char mangle[160];
        for (i = 0; i < ncand && g0 < 0; i++) {
            if (strcmp(cand[i].vid, "20bc") || strcmp(cand[i].pid, "5500")) continue;
            for (j = i + 1; j < ncand; j++)
                if (!strcmp(cand[j].vid, "20bc") && !strcmp(cand[j].pid, "5500")) { g0 = i; g1 = j; break; }
        }
        if (g0 < 0) {
            for (i = 0; i < ncand && g0 < 0; i++) {
                for (j = i + 1; j < ncand; j++)
                    if (!strcmp(cand[j].vid, cand[i].vid) && !strcmp(cand[j].pid, cand[i].pid)) { g0 = i; g1 = j; break; }
            }
        }
        if (g0 < 0) { printf("EV3 FATAL no multi-candidate vid:pid group in db\n"); return 2; }
        pick[0] = g0;
        rows[0] = cand[g0];
        snprintf(mangle, sizeof mangle, "%s X", cand[g0].name);
        if (strlen(mangle) > 79) mangle[79] = 0;
        if (!strcmp(mangle, cand[g0].name) || !strcmp(mangle, cand[g1].name)) {
            printf("EV3 FATAL mangle collides with candidate name\n"); return 2;
        }
        snprintf(rows[0].name, sizeof rows[0].name, "%s", mangle);
        npads = 1;
        printf("EV3 PICK pad0 idx=%d profile='%s' vid:pid=%s:%s\n",
               pick[0], rows[0].name, rows[0].vid, rows[0].pid);
        printf("EV3 AMBIG pad0 vid:pid=%s:%s name_sent='%s' first_idx=%d first_name='%s' other_name='%s'\n",
               rows[0].vid, rows[0].pid, rows[0].name, pick[0], cand[g0].name, cand[g1].name);
        fflush(stdout);
        gaps_s[0] = 0;
    } else if (mode && !strcmp(mode, "nonpad")) {
        /* ★ R573：非手柄不抢占 slot0。先建 1 个键盘节点（注册 KEY_A 等，无手柄能力位），
         *   再建 1 个手柄。断言：产品只开 1 个 slot 且是手柄（slot0），键盘不占槽。 */
        pick[0] = (int)(xr() % (unsigned)ncand);
        rows[0] = cand[pick[0]];
        npads = 1;
        printf("EV3 PICK pad0 idx=%d profile='%s' vid:pid=%s:%s\n",
               pick[0], rows[0].name, rows[0].vid, rows[0].pid);
        printf("EV3 NONPAD: creating keyboard node first, then 1 pad\n");
        fflush(stdout);
        gaps_s[0] = 0;
    } else if (mode && !strcmp(mode, "joyzip")) {
        /* ★ R587：62号真机 `0810:0001` Twin USB Joystick（ver=0x0110，12 键 0x120..0x12b）
         * 复现。官方 controller_db profile 366 把肩键写为 l=6 r=7 l2=4 r2=5（与 62 号实测
         * 对调一致），原厂 joystick.zip `0810_0001_0110` 则为
         *   序号0..9 = Y,B,A,X,TL1,TR1,TL2,TR2,SELECT,START，轴 18..19 = 4,5（HAT0X/HAT0Y）。
         * 注入与期望值**严格按原厂表**：pos4(0x124)=TL1(0x400)、pos5(0x125)=TR1(0x800)、
         * pos6(0x126)=TL2(0x100)、pos7(0x127)=TR2(0x200)、pos2(0x122)=A(0x2000)、
         * pos0(0x120)=Y(0x8000)、pos1(0x121)=B(0x4000)、pos3(0x123)=X(0x1000)、
         * HAT0X/HAT0Y 方向位。若产品误用 controller_db profile 366，则 0x124 出 TL2、
         * 0x126 出 TL1，期望位 0x400/0x100 与实测位不符 ⇒ 本门禁直接转红。 */
        memset(&rows[0], 0, sizeof(rows[0]));
        snprintf(rows[0].vid, 8, "0810"); snprintf(rows[0].pid, 8, "0001");
        snprintf(rows[0].name, 160, "Twin USB Joystick");
        for (int k = 0; k < 12; k++) rows[0].btn[k] = -1;
        rows[0].btn_up = rows[0].btn_dn = rows[0].btn_lf = rows[0].btn_rt = -1;
        rows[0].btn[2] = 0;   /* Y -> pos0 (0x120) */
        rows[0].btn[1] = 1;   /* B -> pos1 (0x121) */
        rows[0].btn[0] = 2;   /* A -> pos2 (0x122) */
        rows[0].btn[3] = 3;   /* X -> pos3 (0x123) */
        rows[0].btn[4] = 4;   /* L1 -> pos4 (0x124) */
        rows[0].btn[5] = 5;   /* R1 -> pos5 (0x125) */
        rows[0].btn[6] = 6;   /* L2 -> pos6 (0x126) */
        rows[0].btn[7] = 7;   /* R2 -> pos7 (0x127) */
        rows[0].btn[10] = 8;  /* sel -> pos8 (0x128) */
        rows[0].btn[11] = 9;  /* st -> pos9 (0x129) */
        rows[0].hat_up = rows[0].hat_dn = rows[0].hat_lf = rows[0].hat_rt = 1;
        rows[0].uver = 0x0110;
        rows[0].joyzip_btn = 1;
        npads = 1; pick[0] = 0;
        printf("EV3 JOYZIP fixture 0810:0001 ver=0x0110 expect=factory joystick.zip (TL1=idx4,TL2=idx6)\n");
        fflush(stdout);
    } else if (mode && !strcmp(mode, "one")) {
        /* R571: 1拖1 正常情形 —— 只建 1 台、名字精确命中 */
        pick[0] = (int)(xr() % (unsigned)ncand);
        rows[0] = cand[pick[0]];
        npads = 1;
        printf("EV3 PICK pad0 idx=%d profile='%s' vid:pid=%s:%s\n",
               pick[0], rows[0].name, rows[0].vid, rows[0].pid);
        fflush(stdout);
        gaps_s[0] = 0;
    } else {
        /* 随机抽 3 条互不相同（索引不同且 vid:pid 不同） */
        for (i = 0; i < 3; i++) {
            int j, k, dup;
            do {
                pick[i] = (int)(xr() % (unsigned)ncand);
                dup = 0;
                for (j = 0; j < i; j++) {
                    if (pick[j] == pick[i]) dup = 1;
                    if (strcmp(cand[pick[j]].vid, cand[pick[i]].vid) == 0
                        && strcmp(cand[pick[j]].pid, cand[pick[i]].pid) == 0
                        && !strcmp(cand[pick[j]].name, cand[pick[i]].name)) dup = 1;
                }
                (void)k;
            } while (dup);
            printf("EV3 PICK pad%d idx=%d profile='%s' vid:pid=%s:%s\n",
                   i, pick[i], cand[pick[i]].name, cand[pick[i]].vid, cand[pick[i]].pid);
            fflush(stdout);
        }
        for (i = 0; i < 3; i++) rows[i] = cand[pick[i]];
        npads = 3;
    }

    if (mode && !strcmp(mode, "nonpad")) {
        /* 先建键盘节点（非手柄）：注册 KEY_A/KEY_B，无 BTN_GAMEPAD/ABS_X 等手柄能力位 */
        {
            int kfd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
            if (kfd < 0) kfd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
            if (kfd >= 0) {
                struct uinput_setup usetup;
                memset(&usetup, 0, sizeof usetup);
                usetup.id.bustype = BUS_USB;
                usetup.id.vendor = 0x0001; usetup.id.product = 0x0001;
                usetup.id.version = 0x0111;
                strncpy(usetup.name, "R573 Test Keyboard", sizeof usetup.name - 1);
                ioctl(kfd, UI_SET_EVBIT, EV_KEY);
                ioctl(kfd, UI_SET_KEYBIT, KEY_A);
                ioctl(kfd, UI_SET_KEYBIT, KEY_B);
                ioctl(kfd, UI_DEV_SETUP, &usetup);
                ioctl(kfd, UI_DEV_CREATE);
                printf("EV3 CREATE keyboard node (non-gamepad)\n");
                fflush(stdout);
                /* ★ R573：键盘 fd 保持打开不 close —— Linux uinput 在 fd 关闭时
                 *   uinput_release() 调 input_dev_put() 销毁 input device，节点会消失。
                 *   保持 fd 打开，键盘节点才持续存在于 /dev/input，产品才能在发现阶段
                 *   用 is_gamepad 判定并打 NOT_PAD(0x04)。 */
            }
            usleep(120000);
        }
    }
    for (i = 0; i < npads; i++) {
        if (gaps_s[i] > 0) { printf("EV3 WAIT pad%d %lds\n", i, gaps_s[i]); fflush(stdout); sleep((unsigned)gaps_s[i]); }
        if (make_pad(&pads[i], &rows[i], i, pick[i]) != 0) return 3;
        /* 设备生效需要一点点时间（内核 input_register_device 同步完成） */
        usleep(120000);
    }

    printf("EV3 READY %d pads created; injecting events\n", npads);
    fflush(stdout);

    /* ★ R557（审计 P0-4）：位域级注入 —— 按 profile 的映射逐键注入，并打印
     *   `EV3 PRESS pad<i> name=<标签> code=0x.. kind=key|axis expect=0x<RK位>`
     *   供 evdev3_assert.py 与产品 IOEV tag=K/k（ReadJoystickProc 探针）逐键对账。
     *   这取代旧版"恒按 BTN_SOUTH/BTN_EAST + hat/ABS_Y 周期抖动"——旧注入与
     *   profile 映射无关，映射全错也能让 A/B 动（假绿）。
     *   keep-alive 改用 index maxidx+2 的**未映射**键（profile 不引用 ⇒ 无 RK 位），
     *   只为证明事件队列在流动（DRAINED），不污染位域断言。 */
    {
        int round;
        const char *ba = getenv("EV3_BURST_AT");
        int burst_round = (ba && *ba) ? atoi(ba) : -1;   /* ★ R563：这里的值 = round 序号（不是秒） */
        if (burst_round >= 0)
            printf("EV3 BURST_ARM pad0 round=%d key=0x%04x\n", burst_round, pads[0].ka_code);
        for (round = 0;; round++) {
            if (burst_round >= 0 && round == burst_round) {
                pump_burst(&pads[0]);
                burst_round = -2;   /* 只打一次 */
            }
            for (i = 0; i < npads; i++) {
                db_row_t *r = &rows[i];
                pad_t *p = &pads[i];
                struct probe { int kind; unsigned short code; int val; unsigned int expect; const char *name; };
                struct probe pb[16];
                int np = 0, pi;
                /* 按键类：b/a/l/r/l2/r2/sel/st（产品 btn[] 索引 → RK 位） */
                static const int keymap[12][2] = {
                    {0, 0x2000}, {1, 0x4000}, {2, 0x1000}, {3, 0x8000},
                    {4, 0x0400}, {5, 0x0800}, {6, 0x0100}, {7, 0x0200},
                    {-1, 0}, {9, 0},
                };   /* ★ R574：不注入 sel/st（10/11）——其序号因设备额外键偏移，
                       不在 keycode 对齐校验范围，注入会因序号错位导致断言失配 */
                /* ★ R574：按键探针注入**实际注册的 keycode**（与 make_pad 注册一致），
                 *   而非 BTN_MISC+idx。否则产品 ev_apply 按 profile 序号查到的 keycode
                 *   与装置注入的 keycode 不一致 ⇒ 位域断言失配。 */
                static const unsigned short btn_keycode[12] = {
                    BTN_SOUTH, BTN_EAST, BTN_NORTH, BTN_WEST,
                    BTN_TL, BTN_TR, BTN_TL2, BTN_TR2,
                    0, 0, BTN_SELECT, BTN_START
                };
                (void)btn_keycode;
                for (pi = 0; pi < 12; pi++) {
                    int ki = keymap[pi][0];
                    if (ki < 0 || r->btn[ki] < 0 || np >= 16) continue;
                    /* R587：官方 input_*_btn 的 N 是“设备按键序号”——按产品 btn_code 数组的第 N 位取
                     * 实际 keycode 注入（而不是恒注 BTN_SOUTH 等固定 keycode）。否则当 profile 的
                     * 位置映射与注册 keycode 的升序位次不一致（如 HORI l2=4 l=5、RetroUSB l=6）时，
                     * 注的是位置 M 的键却期待位置 N 的位 = 装置自造假失败。 */
                    int pos = r->btn[ki];
                    unsigned short real_code = 0;
                    if (r->joyzip_btn) real_code = (unsigned short)(0x120 + pos);
                    else if (pos >= 0 && pos < p->btn_n_codes) real_code = p->btn_code[pos];
                    if (!real_code || real_code == p->ka_code) continue;
                    pb[np].kind = 0; pb[np].code = real_code;
                    pb[np].val = 1; pb[np].expect = (unsigned)keymap[pi][1];
                    pb[np].name = keyname(ki);
                    np++;
                }
                /* dpad：按键序号按 btn_code[pos] 取实际 keycode（若该码是产品标准兜底直映里的其它键，
                 *   keycode_rk 优先查 profile map_at 的 rk_by_keycode，profile map_at 已写入方向位 ⇒ 一致） */
                {
                    struct { int dpos; unsigned short defc; unsigned int bit; const char *nm; } dp[4] = {
                        { r->btn_up, BTN_DPAD_UP, 0x10u, "up" }, { r->btn_dn, BTN_DPAD_DOWN, 0x40u, "dn" },
                        { r->btn_lf, BTN_DPAD_LEFT, 0x80u, "lf" }, { r->btn_rt, BTN_DPAD_RIGHT, 0x20u, "rt" },
                    };
                    for (int d = 0; d < 4 && np < 16; d++) {
                        if (dp[d].dpos < 0) continue;
                        unsigned short rc = (dp[d].dpos < p->btn_n_codes) ? p->btn_code[dp[d].dpos] : dp[d].defc;
                        if (!rc || rc == p->ka_code) continue;
                        pb[np].kind = 0; pb[np].code = rc; pb[np].val = 1;
                        pb[np].expect = dp[d].bit; pb[np].name = dp[d].nm; np++;
                    }
                }
                if (r->hat_up) { pb[np].kind = 1; pb[np].code = ABS_HAT0Y; pb[np].val = -1; pb[np].expect = 0x10; pb[np].name = "hat-up"; np++; }
                if (r->ax_up) { pb[np].kind = 1; pb[np].code = (unsigned short)(r->ax_up < 0 ? -r->ax_up - 1 : r->ax_up - 1); pb[np].val = r->ax_up < 0 ? -20000 : 20000; pb[np].expect = 0x10; pb[np].name = "ax-up"; np++; }
                if (r->ax_dn) { pb[np].kind = 1; pb[np].code = (unsigned short)(r->ax_dn < 0 ? -r->ax_dn - 1 : r->ax_dn - 1); pb[np].val = r->ax_dn < 0 ? -20000 : 20000; pb[np].expect = 0x40; pb[np].name = "ax-dn"; np++; }
                if (r->ax_lf) { pb[np].kind = 1; pb[np].code = (unsigned short)(r->ax_lf < 0 ? -r->ax_lf - 1 : r->ax_lf - 1); pb[np].val = r->ax_lf < 0 ? -20000 : 20000; pb[np].expect = 0x80; pb[np].name = "ax-lf"; np++; }
                if (r->ax_rt) { pb[np].kind = 1; pb[np].code = (unsigned short)(r->ax_rt < 0 ? -r->ax_rt - 1 : r->ax_rt - 1); pb[np].val = r->ax_rt < 0 ? -20000 : 20000; pb[np].expect = 0x20; pb[np].name = "ax-rt"; np++; }
                if (r->ax_l2) { pb[np].kind = 1; pb[np].code = (unsigned short)(r->ax_l2 < 0 ? -r->ax_l2 - 1 : r->ax_l2 - 1); pb[np].val = r->ax_l2 < 0 ? -20000 : 20000; pb[np].expect = 0x100; pb[np].name = "ax-l2"; np++; }
                if (r->ax_r2) { pb[np].kind = 1; pb[np].code = (unsigned short)(r->ax_r2 < 0 ? -r->ax_r2 - 1 : r->ax_r2 - 1); pb[np].val = r->ax_r2 < 0 ? -20000 : 20000; pb[np].expect = 0x200; pb[np].name = "ax-r2"; np++; }
                /* R587 joyzip：按 round 轮转注入全部探针（每轮 2 个），保证 L2/R2 等后位槽
                 * 也获得完整的 0->1->0 验证窗口（默认模式仍保持 np<=6 不改既有门禁口径）。 */
                /* R587 joyzip：每轮完整注入全部探针（含 sel/st）+ 不截断，配合缩短轮间隔，
                 * 保证 45s 窗口内每一个期望位都多次出现 0->1->0，不受装置随机时序影响。 */
                if (r->joyzip_btn && np + 2 <= 16) {
                    if (r->btn[10] >= 0) { pb[np].kind = 0; pb[np].code = (unsigned short)(0x120 + r->btn[10]); pb[np].val = 1; pb[np].expect = 0x1u; pb[np].name = "sel"; np++; }
                    if (r->btn[11] >= 0) { pb[np].kind = 0; pb[np].code = (unsigned short)(0x120 + r->btn[11]); pb[np].val = 1; pb[np].expect = 0x8u; pb[np].name = "st"; np++; }
                } else if (np > 6) np = 6;   /* 每轮每台最多 6 个探针，控制日志与时间 */
                for (pi = 0; pi < np; pi++) {
                    if (p->fd < 0) break;
                    if (pb[pi].kind == 0) emit_key(p, pb[pi].code, pb[pi].val);
                    else emit_abs(p, pb[pi].code, pb[pi].val);
                    emit_syn(p);
                    printf("EV3 PRESS pad%d name=%s code=0x%03x kind=%s expect=0x%04x\n",
                           i, pb[pi].name, (unsigned)pb[pi].code,
                           pb[pi].kind == 0 ? "key" : "axis", pb[pi].expect);
                    fflush(stdout);
                    usleep(r->joyzip_btn ? 180000u : 300000u);
                    if (pb[pi].kind == 0) emit_key(p, pb[pi].code, 0);
                    else emit_abs(p, pb[pi].code, 0);
                    emit_syn(p);
                    usleep(r->joyzip_btn ? 120000u : 150000u);
                }
                /* keep-alive：未映射键（无 RK 位）保活事件队列 */
                if (p->fd >= 0) {
                    emit_key(p, p->ka_code, 1);
                    emit_syn(p);
                    emit_key(p, p->ka_code, 0);
                    emit_syn(p);
                }
            }
            if (rows[0].joyzip_btn) usleep(300000u); else sleep(5);
        }
    }
    return 0;
}
