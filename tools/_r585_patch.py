#!/usr/bin/env python3
# R585 patch for src/upgrade/evdev_gamepad.c (60号真机根因修复)
# 1) 删预探 read16/pending（EAGAIN 把未初始化栈数据当事件应用 = 60号 KEYEVENT 伪行/垃圾值根因）
# 2) 位域按来源分离（key_key / key_hat / key_ax / key_stick），合并 s->key，禁止跨源清位
# 3) 键码映射两路一致：rk_by_keycode 命中或 map_fallback_key 兜底（EVIOCGKEY 不再漏 dpad）
# 4) hat 与轴可同时工作（修 p->hat_* 非空时吞掉 l2_ax/r2_ax 等轴扳机）
# 5) 兜底左摇杆方向（无 hat 声明、无方向轴声明时 ABS_X/ABS_Y -> 方向位，60号 slot0 唯一事件即此）
# 6) 探针无损编码（KEYEVENT 拆 type/code/value，位图全 32 位字，EVIOCGKEY/EVIOCGABS/s->key 变化即报）
import os, re

P = 'src/upgrade/evdev_gamepad.c'
src = open(P, 'rb').read().decode('utf-8')
orig_len = len(src)
assert '\r\n' not in src

def rep(old, new, cnt=1):
    global src
    n = src.count(old)
    assert n == cnt, f"count={n} expected={cnt} for: {old[:90]!r}"
    src = src.replace(old, new, cnt)

# ---- 1. slot_t 增加字段（保留旧字段以免破坏结构偏移习惯，但不再使用 pending/has_pending） ----
rep("""    unsigned int sync_key;
} slot_t;""", """    unsigned int sync_key;
    /* ★ R585：位域按**来源**分离，最后合并成 s->key，禁止跨来源清除。
     *   60号教训：pad_sync 每帧用 EVIOCGABS 回写 hat（value==0 时清掉该轴两位），
     *   把事件流/其它来源刚置上的方向位抹掉 ⇒ 方向位永远出不来。
     *   key_key   = EV_KEY 事件 + EVIOCGKEY 当前态
     *   key_hat   = ABS_HAT0X/Y（事件流 + EVIOCGABS）
     *   key_ax    = profile 轴映射（ax_up/dn/lf/rt 或 hat 分支、l2_ax/r2_ax 轴扳机）
     *   key_stick = 兜底左摇杆方向（profile 未声明方向来源时的 ABS_X/ABS_Y） */
    unsigned int key_key, key_hat, key_ax, key_stick;
    /* 仅 diag 探针的边沿状态（不参与逻辑） */
    unsigned int last_kb[16];
    int      last_axv[64];
    int      last_axv_init;
    unsigned int last_key;
    int      last_key_init;
} slot_t;""")

# slot_calibrate / slot_alloc 重置 key（L746 附近）
rep("""    s->key = 0;""", """    s->key = 0;
    s->key_key = s->key_hat = s->key_ax = s->key_stick = 0;""")

# ---- 2. map_fallback 拆为 key/hat 纯函数 + keycode_rk（供事件流与 EVIOCGKEY 共用） ----
old_mf_start = src.index("static unsigned int map_fallback(const struct input_event *ev)")
old_mf_end = src.index("static int code_of_index(slot_t *s, int idx)")
src = src[:old_mf_start] + """static unsigned int map_fallback_key(int code)
{
    switch (code) {
    case BTN_SOUTH:      return RK_A;
    case BTN_EAST:       return RK_B;
    case BTN_NORTH:      return RK_Y;
    case BTN_WEST:       return RK_X;
    case BTN_TL:         return RK_TL1;
    case BTN_TR:         return RK_TR1;
    case BTN_TL2:        return RK_TL2;
    case BTN_TR2:        return RK_TR2;
    case BTN_SELECT:     return RK_SELECT;
    case BTN_START:      return RK_START;
    case BTN_DPAD_UP:    return RK_UP;
    case BTN_DPAD_DOWN:  return RK_DOWN;
    case BTN_DPAD_LEFT:  return RK_LEFT;
    case BTN_DPAD_RIGHT: return RK_RIGHT;
    default:             return 0;
    }
}

/* 键码 -> RK 位（两路同一函数：事件流 EV_KEY 与 pad_sync 的 EVIOCGKEY 当前态共用） */
static unsigned int keycode_rk(const slot_t *s, int code)
{
    unsigned int hit = 0;
    if (code >= 0 && code < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]))
        hit = s->rk_by_keycode[code];
    if (!hit) hit = map_fallback_key(code);
    return hit;
}

/* hat 位计算：返回 set / clr（互斥清两位，value==0 同时清该轴两位） */
static void hat_bits(unsigned short code, int value, unsigned int *setp, unsigned int *clrp)
{
    unsigned int set = 0, clr = 0;
    if (code == ABS_HAT0Y) {
        clr = RK_UP | RK_DOWN;
        if (value < 0) set = RK_UP;
        else if (value > 0) set = RK_DOWN;
    } else if (code == ABS_HAT0X) {
        clr = RK_LEFT | RK_RIGHT;
        if (value < 0) set = RK_LEFT;
        else if (value > 0) set = RK_RIGHT;
    }
    *setp = set; *clrp = clr;
}

static void recompute_key(slot_t *s)
{
    s->key = s->key_key | s->key_hat | s->key_ax | s->key_stick;
}

""" + src[old_mf_end:]

# ---- 3. ev_apply 重写 ----
ea_s = src.index("static void ev_apply(int slot, const struct input_event *ev)\n{")
ea_e = src.index("/* ---------------- 对外接口 ---------------- */")
src = src[:ea_s] + """static void ev_apply(int slot, const struct input_event *ev)
{
    slot_t *s = &g_slots[slot];
    const cgm_prof *p = s->match;
    unsigned int hit = 0;

    if (ev->type == EV_KEY) {
        hit = keycode_rk(s, (int)ev->code);
        if (hit) {
            if (ev->value != 0) s->key_key |= hit;
            else                s->key_key &= ~hit;
            recompute_key(s);
        }
        return;
    }
    if (ev->type != EV_ABS) return;

    /* hat 一律走独立来源 key_hat（官方值域 -1/0/+1，kernel.org event-codes）。
     * 旧实现在 value==0 时把两位都清，会把其它来源（按键/轴）的方向位一起清掉。 */
    if (ev->code == ABS_HAT0X || ev->code == ABS_HAT0Y) {
        unsigned int set = 0, clr = 0;
        hat_bits(ev->code, ev->value, &set, &clr);
        s->key_hat = (s->key_hat & ~clr) | set;
        recompute_key(s);
        return;
    }

    /* 轴扳机 l2_ax/r2_ax：无论 profile 是否声明 hat 都生效（60号 slot1 的 ABS_Z/RZ 即此，
     * 旧实现被 hat 分支挡在门外 ⇒ L2/R2 位恒 0）。 */
    {
        int trig_done = 0;
        if (p != NULL && (p->ax_l2 || p->ax_r2)) {
            int d = axis_dense(&s->axis, ev->code);
            if (d >= 0 && s->axis.cal[d][0] >= 0) {
                long dv = (long)ev->value - s->axis.cal[d][0];
                int f = s->axis.cal[d][1];
                int r2 = ax_eval(p->ax_r2, d, dv, f);
                int l2 = ax_eval(p->ax_l2, d, dv, f);
                unsigned int set = 0, clr = 0;
                if (r2 > 0) set |= RK_TR2; else if (r2 < 0) clr |= RK_TR2;
                if (l2 > 0) set |= RK_TL2; else if (l2 < 0) clr |= RK_TL2;
                if (set || clr) {
                    s->key_ax = (s->key_ax | set) & ~clr;
                    recompute_key(s);
                    trig_done = 1;
                }
            }
        }
        /* profile 方向轴映射（仅当 profile 不用 hat 作方向）：写 key_ax 组 */
        if (p != NULL && !(p->hat_up || p->hat_dn || p->hat_lf || p->hat_rt)) {
            int d = axis_dense(&s->axis, ev->code);
            if (d >= 0 && s->axis.cal[d][0] >= 0 &&
                (p->ax_up || p->ax_dn || p->ax_lf || p->ax_rt)) {
                int c = s->axis.cal[d][0];
                int f = s->axis.cal[d][1];
                long dv = (long)ev->value - c;
                unsigned int set = 0, clr = 0;
                struct { int spec; unsigned int bit; } axes[4] = {
                    { p->ax_up, RK_UP }, { p->ax_dn, RK_DOWN },
                    { p->ax_lf, RK_LEFT }, { p->ax_rt, RK_RIGHT },
                };
                for (int i = 0; i < 4; i++) {
                    int r = ax_eval(axes[i].spec, d, dv, f);
                    if (r > 0) set |= axes[i].bit;
                    else if (r < 0) clr |= axes[i].bit;
                }
                s->key_ax = (s->key_ax | set) & ~clr;
                recompute_key(s);
                return;
            }
        }
        (void)trig_done;
        /* 兜底左摇杆方向：设备无 hat 方向、也无 profile 方向轴映射时，ABS_X/ABS_Y 决定
         * 方向位（仅写自己的 key_stick 组，不触碰 key_hat/key_key，多源互不覆盖）。
         * 依据：60号真机 slot0 唯一流入的事件就是 ABS_X/ABS_Y（值 0/127/255 满量程摆动），
         * 而旧 map_fallback 完全不含轴方向 ⇒ 该设备方向恒 0。 */
        if (ev->code == ABS_X || ev->code == ABS_Y) {
            int has_hat_dir = (p != NULL) && (p->hat_up || p->hat_dn || p->hat_lf || p->hat_rt);
            /* 有 hat 能力但 profile 未声明时（profile 用键位方向），仍保留摇杆方向；
             * 只有 profile 明确把方向定在 hat 上时让位（避免双源重复置位/清除抖动）。 */
            if (!has_hat_dir || p == NULL) {
                int d = axis_dense(&s->axis, ev->code);
                if (d >= 0) {
                    int c = s->axis.cal[d][0];
                    long dv = (long)ev->value - c;
                    long th = (long)s->axis.cal[d][1] * 4;
                    if (th < 1) th = 1;
                    unsigned int set = 0, clr = 0;
                    if (ev->code == ABS_X) {
                        clr = RK_LEFT | RK_RIGHT;
                        if (dv < -th) set = RK_LEFT;
                        else if (dv > th) set = RK_RIGHT;
                    } else {
                        clr = RK_UP | RK_DOWN;
                        if (dv < -th) set = RK_UP;
                        else if (dv > th) set = RK_DOWN;
                    }
                    s->key_stick = (s->key_stick & ~clr) | set;
                    recompute_key(s);
                }
            }
        }
    }
}

""" + src[ea_e:]

# forward decl for keycode_rk (used in pad_sync before its definition)
rep("static void ev_apply(int slot, const struct input_event *ev);",
    "static void ev_apply(int slot, const struct input_event *ev);\nstatic unsigned int keycode_rk(const slot_t *s, int code);")

# ---- 4. pad_sync 重写：key 写 key_key（用 keycode_rk 与事件流同源）+ hat/轴探针 ----
ps_s = src.index("static void pad_sync(int slot)\n{")
ps_e = src.index("/* ---------------- 事件应用 ---------------- */")
src = src[:ps_s] + """static void pad_sync(int slot)
{
    slot_t *s = &g_slots[slot];
    if (s->fd < 0 || s->state != ST_READY) return;
    /* ★ R585：保持 R578b diff 合并语义（错过的 press 置位、错过的 release 清位），
     *   但只作用于 key_key 组，且键码 -> RK 位与事件流完全同一函数 keycode_rk
     *   （旧实现 EVIOCGKEY 只查 rk_by_keycode，不查兜底 ⇒ 命中 profile 但 BTN_DPAD_*
     *    不在 profile 序号表时，内核态查询这一路也拿不到方向位）。 */
    {
        unsigned int cur = 0;
        int m;
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
            int i;
            if (fd < 0) continue;
            memset(keyb, 0, sizeof keyb);
            if (ioctl(fd, EVIOCGKEY(sizeof keyb), keyb) == 0) {
                for (i = 0; i <= KEY_MAX; i++)
                    if (has_bit(keyb, i))
                        cur |= keycode_rk(s, i);
            }
        }
        s->key_key |= cur;
        s->key_key &= ~(s->sync_key & ~cur);
        s->sync_key = cur;
        recompute_key(s);
    }
    /* 轴 / hat 当前态回写（官方 EVIOCG* 语义）；hat 只写 key_hat 组、轴只写 key_ax 组 */
    {
        int a, m;
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            if (fd < 0) continue;
            for (a = 0; a < s->axis.ax_n; a++) {
                struct input_absinfo ai;
                struct input_event e;
                if (ioctl(fd, EVIOCGABS(s->axis.ax_code[a]), &ai) < 0) continue;
                memset(&e, 0, sizeof e);
                e.type = EV_ABS; e.code = (unsigned short)s->axis.ax_code[a]; e.value = ai.value;
                ev_apply(slot, &e);
            }
            {
                unsigned short hats[2] = { ABS_HAT0X, ABS_HAT0Y };
                for (int h = 0; h < 2; h++) {
                    struct input_absinfo ai;
                    struct input_event e;
                    if (ioctl(fd, EVIOCGABS(hats[h]), &ai) < 0) continue;
                    memset(&e, 0, sizeof e); e.type = EV_ABS; e.code = hats[h]; e.value = ai.value;
                    ev_apply(slot, &e);
                }
            }
        }
    }
#ifdef CGM_DIAG_TRACE_INPUT
    /* 探针：evdev 最终位域变化即报（tag a=0x1e00|slot 低4位, b=s->key），
     * 与 ReadJoystickProc 的 K 行对照，直接区分"evdev 算出没算出"与"上游是否传上去"。 */
    if (!s->last_key_init || s->key != s->last_key) {
        CGM_EV_TRACE(0x1e00u | (unsigned)(slot & 0xful), (unsigned)s->key);
        s->last_key = s->key; s->last_key_init = 1;
    }
#endif
}

""" + src[ps_e:]

# ---- 5. cgm_evdev_poll：删预探 pending + 只排真实 read 的事件 + 全成员 fstat 校验 ----
old_chk = """        if (!removed) {
            struct input_event one;
            ssize_t n = read(s->fd, &one, sizeof one);
            if (n < 0 && (errno == ENODEV || errno == EIO)) removed = 1;
            else if (n == 0) {
                g_zero_cnt[slot]++;
                if (g_zero_cnt[slot] >= 3) { removed = 1; g_zero_cnt[slot] = 0; }
            } else {
                g_zero_cnt[slot] = 0;
                s->pending = one; s->has_pending = 1;
            }
        }"""
new_chk = """        /* ★ R585：删除"主 fd 预探 read(16) + pending"段。
         *   根因（60号真机 + 源码逐行核实）：fd 为 O_NONBLOCK，队列无数据时 read 返回 -1
         *   且 errno=EAGAIN；旧 if/else 链对 `n<0` 只判 ENODEV/EIO，EAGAIN 落进 else ⇒
         *   把**未初始化的栈变量 one** 当有效事件写进 s->pending 并置 has_pending=1，
         *   随后在批量循环里被当作真实事件 ev_apply 并打 KEYEVENT —— 于是出现
         *   `read ret=-1` 后紧跟 KEYEVENT（0x6b2a4255 等栈垃圾）、同一值反复重放。
         *   移除检测保留 fstat（st_rdev 变化/EBADF 即设备已释放），read 的 ENODEV/EIO
         *   仍在下方批量循环内处理。 */
        if (!removed) {
            if (fstat(s->fd, &st_now) < 0) removed = 1;
        }"""
rep(old_chk, new_chk)

rep("""                ssize_t n;
                /* pending 是主 fd 的单事件预探（removal 检测产物），只随主 fd 消费 */
                if (cur == s->fd && s->has_pending) {
                    memcpy(&batch[0], &s->pending, sizeof s->pending);
                    s->has_pending = 0;
                    n = (ssize_t)sizeof s->pending;
                } else {
                    n = read(cur, batch, sizeof batch);
                }""", """                ssize_t n;
                n = read(cur, batch, sizeof batch);""")

# KEYEVENT 无损编码：a = 0x11xx 里放 type? 用 a=0x1000|(type) 会和现有 tag 冲突 => a=0x1b00|type 更稳。
# 采用: a = 0x1b00u | (e->type & 0xffu)  => type 低 8 位; b = (code<<16)|(val&0xffff)
# 解析端: type=a&0xff, code=(b>>16)&0xffff, val=(int16)(b&0xffff)
rep("""                        CGM_EV_TRACE(CGM_EV_KEYEVENT,
                            (unsigned)(((unsigned)e->type << 16) | ((unsigned)e->code << 8)
                                       | ((unsigned)(e->value & 0xff))));""", """                        /* ★ R585：旧编码 (type<<16)|(code<<8)|(value&0xff) 对 code>=0x100 的
                         *   bit8 与 type 的 bit0 碰撞（BTN_TL 0x136 被解成 0x36=54 键盘键）。
                         *   改：a = 0x1b00 | type（低 8 位为 type），
                         *       b = (code & 0xffff)<<16 | (value & 0xffff)（value 取低 16 位符号数） */
                        CGM_EV_TRACE(0x1b00u | ((unsigned)e->type & 0xffu),
                            (((unsigned)e->code & 0xffffu) << 16) | ((unsigned)e->value & 0xffffu));""")

# ---- 6. slot_calibrate 探针：记录合并后 keyb/absb 全 32 位字 + 设备 keybit（含 BTN_* word8/9） ----
rep("""    /* 能力对齐（含 R574 keycode 级校验） */""", """#ifdef CGM_DIAG_TRACE_INPUT
    /* ★ R585 探针：slot 级合并后的 keyb / absb 全 32 位字（旧 0x14 探针漏了 word8/9，
     *   而 BTN_SOUTH..BTN_TR2 在 word8 末、BTN_* 主体在 word9 ⇒ 真机位图采样全零假象）。
     *   a = 0x1c00|wq（keyb 第 wq 字，wq<32），b = 完整 32 位字；仅打非零字。
     *   a = 0x1c80|wq（absb 第 wq 字），b = 完整 32 位字；仅打非零字。 */
    for (int wq = 0; wq < (int)BITS_TO_LONGS(KEY_MAX + 1) && wq < 32; wq++)
        if (keyb[wq]) CGM_EV_TRACE(0x1c00u | (unsigned)wq, (unsigned)keyb[wq]);
    for (int wq = 0; wq < (int)BITS_TO_LONGS(ABS_MAX + 1) && wq < 32; wq++)
        if (absb[wq]) CGM_EV_TRACE(0x1c80u | (unsigned)wq, (unsigned)absb[wq]);
#endif
    /* 能力对齐（含 R574 keycode 级校验） */""")

# ---- 7. pad_sync 的 EVIOCGKEY 位图（探针放循环外便于按 word 输出，避免放大每 poll 写盘量） ----
# 仅当值变化时输出 -> 在上方 key 合并段里加；简单做法：在 probe 辅助函数中重读一次会翻倍 ioctl，
# 改为把循环内 keyb 收集到局部数组再统一输出。

old_key_loop = """        unsigned int cur = 0;
        int m;
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
            int i;
            if (fd < 0) continue;
            memset(keyb, 0, sizeof keyb);
            if (ioctl(fd, EVIOCGKEY(sizeof keyb), keyb) == 0) {
                for (i = 0; i <= KEY_MAX; i++)
                    if (has_bit(keyb, i))
                        cur |= keycode_rk(s, i);
            }
        }
        s->key_key |= cur;"""
new_key_loop = """        unsigned int cur = 0;
        unsigned long merged[BITS_TO_LONGS(KEY_MAX + 1)];
        int m;
        memset(merged, 0, sizeof merged);
        for (m = 0; m < s->mfd_n && m < CGM_PAD_MAX_MEMBERS; m++) {
            int fd = s->mfd[m];
            unsigned long keyb[BITS_TO_LONGS(KEY_MAX + 1)];
            int i, w;
            if (fd < 0) continue;
            memset(keyb, 0, sizeof keyb);
            if (ioctl(fd, EVIOCGKEY(sizeof keyb), keyb) == 0) {
                for (i = 0; i <= KEY_MAX; i++)
                    if (has_bit(keyb, i))
                        cur |= keycode_rk(s, i);
                for (w = 0; w < (int)BITS_TO_LONGS(KEY_MAX + 1) && w < 32; w++)
                    merged[w] |= keyb[w];
            }
        }
#ifdef CGM_DIAG_TRACE_INPUT
        /* 内核当前按下键位（全 32 位字，按字变化才打）：a = 0x1d00|wq, b = keyb[wq]。
         * 直接回答"面键/方向键在 EVIOCGKEY 里到底有没有位"。 */
        for (int wq = 0; wq < (int)BITS_TO_LONGS(KEY_MAX + 1) && wq < 16; wq++) {
            unsigned int v32 = (unsigned int)merged[wq];
            if (!s->last_key_init || v32 != s->last_kb[wq]) {
                s->last_kb[wq] = v32;
                if (v32) CGM_EV_TRACE(0x1d00u | (unsigned)wq, v32);
            }
        }
#endif
        s->key_key |= cur;"""
rep(old_key_loop, new_key_loop)

# 轴值探针：在 pad_sync 轴回写里记录每个 axis code 的最近值（变化即打 a=0x1f00|code）
old_ax = """                if (ioctl(fd, EVIOCGABS(s->axis.ax_code[a]), &ai) < 0) continue;
                memset(&e, 0, sizeof e);"""
new_ax = """                if (ioctl(fd, EVIOCGABS(s->axis.ax_code[a]), &ai) < 0) continue;
#ifdef CGM_DIAG_TRACE_INPUT
                {
                    unsigned int idx = (unsigned)s->axis.ax_code[a] & 0x3fu;
                    if (!s->last_axv_init || s->last_axv[idx] != ai.value) {
                        s->last_axv[idx] = ai.value;
                        CGM_EV_TRACE(0x1f00u | (unsigned)s->axis.ax_code[a],
                                     (unsigned)(ai.value & 0xffff));
                    }
                }
#endif
                memset(&e, 0, sizeof e);"""
rep(old_ax, new_ax)
rep("""        s->last_key = s->key; s->last_key_init = 1;
    }
#endif""", """        s->last_key = s->key; s->last_key_init = 1;
    }
    if (!s->last_axv_init) s->last_axv_init = 1;
#endif""")

# ---- 8. discover 处 0x14 位图探针扩到 word 8/9 全 32 位（保留旧 a 编码格式但去掉移位损失） ----
old_p14 = """                {
                    int wq;
                    for (wq = 2; wq <= 7; wq++)
                        CGM_EV_TRACE(0x14u, (unsigned)(0xA0000000u | (unsigned)wq
                                    | ((unsigned)keyb[wq] << 8)));
                    for (wq = 10; wq <= 12; wq++)
                        CGM_EV_TRACE(0x14u, (unsigned)(0xB0000000u | (unsigned)wq
                                    | ((unsigned)keyb[wq] << 8)));
                }
                if (rk < 0 || ra < 0)
                    CGM_EV_TRACE(0x14u, (unsigned)(0xF0000000u
                            | ((unsigned)errno & 0xffffu)));"""
new_p14 = """                /* ★ R585：旧 0xA0/0xB0 编码把 word 左移 8 位 ⇒ 只留低 24 位，且漏采
                 *   word 8/9（0x100-0x13f 正是全部 BTN_*，60号 pad 位图因此"全零"）。
                 *   改：a = 0x1400|wq，b = 完整 32 位 keyb[wq]（覆盖 word0..31 中非零字）。 */
                for (int wq = 0; wq < 32; wq++) {
                    if (keyb[wq])
                        CGM_EV_TRACE(0x1400u | (unsigned)wq, (unsigned)keyb[wq]);
                }
                for (int wq = 0; wq < 8; wq++) {
                    if (absb[wq])
                        CGM_EV_TRACE(0x1580u | (unsigned)wq, (unsigned)absb[wq]);
                }
                if (rk < 0 || ra < 0)
                    CGM_EV_TRACE(0x15f0u, (unsigned)errno & 0xffffu);"""
rep(old_p14, new_p14)

# ---- 9. build_keycode_map 统计口径：扫全 1024（原只扫 0..255，BTN_* 在 0x130+ 全在 256 外 ⇒ 恒 n=0） ----
rep("""        int n = 0;
        for (i = 0; i < 256; i++) if (s->rk_by_keycode[i]) n++;
        CGM_EV_TRACE(0x12u, (unsigned)(n | (s->rk_by_keycode[BTN_TR] ? 0x100 : 0)));""", """        int n = 0;
        for (i = 0; i < (int)(sizeof s->rk_by_keycode / sizeof s->rk_by_keycode[0]); i++)
            if (s->rk_by_keycode[i]) n++;
        CGM_EV_TRACE(0x12u, (unsigned)(n | (s->rk_by_keycode[BTN_TR] ? 0x10000u : 0)));""")

# ---- 10. build_keycode_map profile 分支：dpad 也直接按 keycode 映射（不依赖 profile btn_up 序号位置） ----
rep("""        {
            int dpad_pos[4] = { pr->btn_up, pr->btn_dn, pr->btn_lf, pr->btn_rt };
            unsigned short dpad_exp[4] = { BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT };
            unsigned int dpad_rk[4] = { RK_UP, RK_DOWN, RK_LEFT, RK_RIGHT };
            for (i = 0; i < 4; i++) {
                int pos = dpad_pos[i];
                if (pos >= 0 && pos < s->btn_n && s->btn_code[pos] == dpad_exp[i])
                    s->rk_by_keycode[dpad_exp[i]] = dpad_rk[i];
            }
        }""", """        {
            /* ★ R585：BTN_DPAD_* 在 kernel input-event-codes.h 里语义唯一（0x220..0x223），
             *   与 profile 的 btn_up 序号声明方式无关。旧实现仅当 profile 用序号声明 dpad
             *   且位置 keycode 匹配时才映射 ⇒ 对 hat 型 profile（up=h0up）设备若同时上报
             *   BTN_DPAD_*，事件/EVIOCGKEY 都拿不到方向（兜底 map_fallback_key 现在会兜住，
             *   此处仍同步建表，保证查询接口 cgm_evdev_* 一致性）。 */
            unsigned short dpad_exp[4] = { BTN_DPAD_UP, BTN_DPAD_DOWN, BTN_DPAD_LEFT, BTN_DPAD_RIGHT };
            unsigned int dpad_rk[4] = { RK_UP, RK_DOWN, RK_LEFT, RK_RIGHT };
            for (i = 0; i < 4; i++)
                s->rk_by_keycode[dpad_exp[i]] = dpad_rk[i];
        }""")

open(P + '.tmp', 'w', encoding='utf-8', newline='\n').write(src)
os.replace(P + '.tmp', P)
print("patched OK, len", orig_len, "->", len(src))
