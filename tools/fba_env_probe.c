/* R510: 最小 libretro host —— dlopen 原厂 libemu_fba.so，记录 core 调 environment(cmd) 的全序列。
 * 编译: arm-linux-gnueabihf-gcc -O0 -o fba_env_probe fba_env_probe.c -ldl
 * 运行: qemu-arm -L /usr/arm-linux-gnueabihf ./fba_env_probe <so> <rom>
 * 目的: 铁证 core 读 ROM 需要哪些 environment cmd（不靠静态猜）。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dlfcn.h>
#include <stdint.h>

typedef int (*env_fn)(unsigned, void*);
typedef void (*vid_fn)(const void*, unsigned, unsigned, size_t);
typedef size_t (*aud_fn)(const int16_t*, size_t);
typedef void (*pol_fn)(void);
typedef int16_t (*inp_fn)(unsigned, unsigned, unsigned, unsigned);
typedef void (*set_env_fn)(env_fn);

static int g_env_reject_all = 1;   /* 1=全拒(与未实现case一致) 0=实现 GET_SYSTEM_DIRECTORY 等 */
static char g_sysdir[512];

static void progress_cb(const char *task, float p) {
    fprintf(stderr, "PROGRESS [%s] %.2f\n", task ? task : "(null)", p);
}
static int environment(unsigned cmd, void *data) {
    unsigned v0 = data ? *(unsigned*)data : 0;
    fprintf(stderr, "ENV cmd=%u (0x%x) *data=%#x\n", cmd, cmd, v0);
    if (!g_env_reject_all && data) {
        if (cmd == 9)  { *(const char**)data = g_sysdir; return 1; }
        if (cmd == 31) { *(const char**)data = "/sdcard/cubegm/saves"; return 1; }
        if (cmd == 10) { *(unsigned*)data = 2; return 1; }                   /* SET_PIXEL_FORMAT: 接受 */
        if (cmd == 37) { /* SET_GEOMETRY: 接受，不动 data */ return 1; }
        if (cmd == 1)  { return 1; }                                          /* SET_ROTATION: 接受 */
        if (cmd == 16) { return 0; }                                          /* SET_VARIABLES: 拒(同真机) */
        if (cmd == 15) { return 0; }
    }
    return 0;
}
static void video_refresh(const void *d, unsigned w, unsigned h, size_t p) {
    static int n; if (n++ < 5) fprintf(stderr, "VIDEO_REFRESH data=%p %ux%u pitch=%zu\n", d, w, h, p);
}
static size_t audio_batch(const int16_t *d, size_t f) { (void)d; return f; }
static void input_poll(void) {}
static int16_t input_state(unsigned a, unsigned b, unsigned c, unsigned d) { (void)a;(void)b;(void)c;(void)d; return 0; }

int main(int argc, char **argv) {
    if (argc < 3) { fprintf(stderr, "usage: %s <so> <rom> [accept]\n", argv[0]); return 2; }
    if (argc > 3) g_env_reject_all = 0;
    snprintf(g_sysdir, sizeof g_sysdir, "/sdcard/cubegm/cores");
    void *h = dlopen(argv[1], RTLD_NOW | RTLD_GLOBAL);
    if (!h) { fprintf(stderr, "dlopen fail: %s\n", dlerror()); return 3; }
    set_env_fn se = (set_env_fn)dlsym(h, "retro_set_environment");
    void (*sv)(vid_fn) = dlsym(h, "retro_set_video_refresh");
    void (*sa)(aud_fn) = dlsym(h, "retro_set_audio_sample_batch");
    void (*sp)(pol_fn) = dlsym(h, "retro_set_input_poll");
    void (*si)(inp_fn) = dlsym(h, "retro_set_input_state");
    void (*ri)(void) = dlsym(h, "retro_init");
    int (*rl)(const void*) = dlsym(h, "retro_load_game");
    void (*rr)(void) = dlsym(h, "retro_run");
    if (!se||!sv||!sa||!sp||!si||!ri||!rl||!rr) { fprintf(stderr, "dlsym fail\n"); return 4; }
    se(environment); sv(video_refresh); sa(audio_batch); sp(input_poll); si(input_state);
    /* R513：注册 progress 回调（core 加载进度） */
    typedef void (*prog_fn)(void*, const char*, float);
    prog_fn pc = (prog_fn)dlsym(h, "retro_set_progress_callback");
    if (pc) pc(NULL, progress_cb);
    ri();
    /* retro_game_info: path, data, size, meta */
    struct { const char *path; const void *data; size_t size; const char *meta; } g;
    g.path = argv[2]; g.data = NULL; g.size = 0; g.meta = NULL;
    fprintf(stderr, "== retro_load_game(%s) reject_all=%d\n", argv[2], g_env_reject_all);
    int r = rl(&g);
    fprintf(stderr, "== retro_load_game ret=%d\n", r);
    /* R513：dump 帧缓冲表（视频分配是否发生） */
    { void **fa = (void**)dlsym(h, "g_fba_frame_addr");
      int *fi = (int*)dlsym(h, "g_fba_frame_index");
      unsigned *fe = (unsigned*)dlsym(h, "nFramesEmulated");
      unsigned *fr = (unsigned*)dlsym(h, "nFramesRendered");
      fprintf(stderr, "g_fba_frame_addr=%p [%p, %p] index=%d nEmu=%u nRnd=%u\n",
              (void*)fa, fa?fa[0]:0, fa?fa[1]:0, fi?*fi:-1, fe?*fe:0, fr?*fr:0); }
    int i; for (i = 0; i < 120; i++) rr();
    fprintf(stderr, "== 120 frames done\n");
    return 0;
}
