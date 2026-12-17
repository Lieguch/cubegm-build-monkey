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
} db_row_t;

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

static int key_slot_t(const char *k)
{
    static const char *names[12] = { "b","a","y","x","l","r","l2","r2","l3","r3","sel","st" };
    int i;
    for (i = 0; i < 12; i++) if (!strcmp(k, names[i])) return i;
    return -1;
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
        if (!strcmp(tok, "up")) { if (!strcmp(eq + 1, "h0up")) r->hat_up = 1; }
        else if (!strcmp(tok, "dn")) { if (!strcmp(eq + 1, "h0down")) r->hat_dn = 1; }
        else if (!strcmp(tok, "lf")) { if (!strcmp(eq + 1, "h0left")) r->hat_lf = 1; }
        else if (!strcmp(tok, "rt")) { if (!strcmp(eq + 1, "h0right")) r->hat_rt = 1; }
        else if (!strcmp(tok, "up_ax")) r->ax_up = atoi(eq + 1);
        else if (!strcmp(tok, "dn_ax")) r->ax_dn = atoi(eq + 1);
        else if (!strcmp(tok, "lf_ax")) r->ax_lf = atoi(eq + 1);
        else if (!strcmp(tok, "rt_ax")) r->ax_rt = atoi(eq + 1);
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
} pad_t;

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

    for (i = 0; i < 12; i++) if (r->btn[i] > maxidx) maxidx = r->btn[i];
    if (maxidx < 0) maxidx = 0;
    if (maxidx > 31) maxidx = 31;

    fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) fd = open("/dev/input/uinput", O_WRONLY | O_NONBLOCK);
    if (fd < 0) { printf("EV3 FAIL pad%d open uinput: %s\n", idx, strerror(errno)); return -1; }

    if (ioctl(fd, UI_SET_EVBIT, EV_KEY) < 0
        || ioctl(fd, UI_SET_EVBIT, EV_ABS) < 0
        || ioctl(fd, UI_SET_EVBIT, EV_SYN) < 0) {
        printf("EV3 FAIL pad%d evbit: %s\n", idx, strerror(errno));
        close(fd); return -1;
    }
    for (i = 0; i <= maxidx; i++)
        ioctl(fd, UI_SET_KEYBIT, BTN_MISC + i);
    ioctl(fd, UI_SET_KEYBIT, BTN_SOUTH);
    if (r->hat_up || r->hat_dn || r->hat_lf || r->hat_rt) {
        struct uinput_abs_setup as;
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0X);
        ioctl(fd, UI_SET_ABSBIT, ABS_HAT0Y);
        memset(&as, 0, sizeof as);
        as.absinfo.minimum = -1; as.absinfo.maximum = 1;
        as.code = ABS_HAT0X; ioctl(fd, UI_ABS_SETUP, &as);
        as.code = ABS_HAT0Y; ioctl(fd, UI_ABS_SETUP, &as);
        p->has_hat = 1;
    }
    if (r->ax_up || r->ax_dn || r->ax_lf || r->ax_rt) {
        struct uinput_abs_setup as;
        ioctl(fd, UI_SET_ABSBIT, ABS_X);
        ioctl(fd, UI_SET_ABSBIT, ABS_Y);
        memset(&as, 0, sizeof as);
        as.absinfo.minimum = -32768; as.absinfo.maximum = 32767;
        as.absinfo.flat = 1024; as.absinfo.fuzz = 16;
        as.code = ABS_X; ioctl(fd, UI_ABS_SETUP, &as);
        as.code = ABS_Y; ioctl(fd, UI_ABS_SETUP, &as);
        p->has_axis = 1;
    }

    memset(&usetup, 0, sizeof usetup);
    usetup.id.bustype = BUS_USB;
    usetup.id.vendor = p->vid;
    usetup.id.product = p->pid;
    usetup.id.version = 0x0111;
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
    printf("EV3 CREATE pad%d db_idx=%d profile='%s' vid:pid=%04x:%04x event=%s sysname=%s\n",
           idx, db_idx, p->name, p->vid, p->pid, p->devnode, want_sys);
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

int main(int argc, char **argv)
{
    const char *dbp = (argc > 1) ? argv[1] : "/sdcard/cubegm/controller_db.txt";
    const char *gaps = getenv("EV3_GAPS");
    const char *seedenv = getenv("EV3_SEED");
    FILE *fp;
    char line[2048];
    static db_row_t cand[600];
    int ncand = 0, i, pick[3];
    long gaps_s[3] = { 0, 10, 6 };
    pad_t pads[3];

    if (!gaps) gaps = "0,10,6";
    sscanf(gaps, "%ld,%ld,%ld", &gaps_s[0], &gaps_s[1], &gaps_s[2]);

    fp = fopen(dbp, "r");
    if (!fp) { printf("EV3 FATAL open db %s: %s\n", dbp, strerror(errno)); return 2; }
    while (fgets(line, sizeof line, fp) && ncand < 600) {
        db_row_t r;
        if (db_parse(line, &r) != 0) continue;
        if (strcmp(r.vid, "----") == 0 || strcmp(r.pid, "----") == 0) continue;
        if (strlen(r.name) == 0 || strlen(r.name) > 79) continue;   /* uinput name 上限 80 */
        if (r.btn[0] < 0 && r.btn[1] < 0 && r.btn[2] < 0 && r.btn[3] < 0) continue;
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

    for (i = 0; i < 3; i++) {
        if (gaps_s[i] > 0) { printf("EV3 WAIT pad%d %lds\n", i, gaps_s[i]); fflush(stdout); sleep((unsigned)gaps_s[i]); }
        if (make_pad(&pads[i], &cand[pick[i]], i, pick[i]) != 0) return 3;
        /* 设备生效需要一点点时间（内核 input_register_device 同步完成） */
        usleep(120000);
    }

    printf("EV3 READY 3 pads created; injecting events\n");
    fflush(stdout);
    /* 常驻：周期性注入 → 保证 rkgame 主循环持续读到事件（TRACE/CGM_EV_DRAINED 可见） */
    {
        int tick = 0;
        for (;;) {
            for (i = 0; i < 3; i++) {
                if (pads[i].fd < 0) continue;
                emit_key(&pads[i], BTN_SOUTH, (tick & 1) ? 0 : 1);
                emit_key(&pads[i], BTN_EAST, (tick & 2) ? 0 : 1);
                if (pads[i].has_hat) emit_abs(&pads[i], ABS_HAT0X, (tick & 1) ? 1 : -1);
                if (pads[i].has_axis) emit_abs(&pads[i], ABS_Y, (tick & 1) ? -20000 : 20000);
                emit_syn(&pads[i]);
            }
            tick++;
            sleep(1);
        }
    }
    return 0;
}
