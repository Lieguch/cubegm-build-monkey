#!/usr/bin/env python3
# R585b patch:
#  A. EVIOCGKEY 成功判据改为 ret >= 0（内核 bits_to_user 返回字节数 len；60号 ret=96 证明旧 ==0 恒假）
#  B. 方向状态按官方有状态协议用事件流维护；EVIOCGABS 轴/hat 回写只在 SYN_DROPPED 重同步时做
#     pad_sync(slot, with_axes)：poll 末尾 with_axes=0（仅 EVIOCGKEY 当前态校准按键），SYN_REPORT 后 with_axes=1（全量）
#  C. diag 低频 hat 快照探针（每 64 次 poll 一次，纯观测不写回）供下轮真机核对 ai.value
import os
P = 'src/upgrade/evdev_gamepad.c'
s = open(P, encoding='utf-8', newline='').read().replace('\r\n', '\n')
def rep(old, new, cnt=1):
    global s
    n = s.count(old)
    assert n == cnt, f"count={n} for {old[:80]!r}"
    s = s.replace(old, new, cnt)

# forward decl update
rep("static void recompute_key(slot_t *s);", "static void recompute_key(slot_t *s);\nstatic void pad_sync(int slot, int with_axes);")

# pad_sync signature and EVIOCGKEY >= 0
rep("""static void pad_sync(int slot)
{
    slot_t *s = &g_slots[slot];""", """static void pad_sync(int slot, int with_axes)
{
    slot_t *s = &g_slots[slot];""")
rep("""            if (ioctl(fd, EVIOCGKEY(sizeof keyb), keyb) == 0) {""", """            /* ★ R585b（60号真机 + kernel v4.4 drivers/input/evdev.c 官方源码双证）：
             *   EVIOCGKEY 成功经 bits_to_user() 返回**字节数 len**（真机实测 ret=96），
             *   旧写 `== 0` ⇒ 本段在真机 4082 次调用里**一次都没执行过**，EVIOCGKEY
             *   当前态校准完全失效（漏按/漏松/瞬态全靠事件流，丢事件即卡键或丢键）。
             *   判据改 ret >= 0（负数才是 -EFAULT/-ENOMEM 失败）。 */
            if (ioctl(fd, EVIOCGKEY(sizeof keyb), keyb) >= 0) {""")

# wrap axis section in with_axes, and add diag hat snapshot probe
old_axblock = """    /* 轴 / hat 当前态回写（官方 EVIOCG* 语义）；hat 只写 key_hat 组、轴只写 key_ax 组 */
    {
        int a, m;"""
new_axblock = """    /* ★ R585b：轴 / hat 当前态回写**只在 SYN_DROPPED 重同步（with_axes=1）时执行**。
     *   依据 kernel.org 官方 event-codes.html：
     *     "The input protocol is a stateful protocol. Events are emitted only when
     *      values of event codes have changed." —— 方向（hat/轴）由事件流按值维护；
     *     SYN_DROPPED 的官方处理才是 "...query the device (using EVIOCG* ioctls)
     *     to obtain its current state"。
     *   60号根因：每帧对轴/hat 做 EVIOCGABS 回写，hat value==0 会把刚置上的方向位清掉，
     *   方向位在到达 ReadJoystickProc 之前就没了（60号 K 位域方向位 0 次、而 hat 事件
     *   大量流入）。改掉每帧回写同时每 slot 每帧省掉 ~8 次 ioctl（含成员 fd 重复查询）。 */
    if (with_axes) {
        int a, m;"""
rep(old_axblock, new_axblock)

# diag 低频 hat 快照探针：放在 last_axv 标记处
rep("""    if (!s->last_axv_init) s->last_axv_init = 1;
#endif""", """    if (!s->last_axv_init) s->last_axv_init = 1;
    /* 纯观测（不写回）：每 64 次 poll 查一次 hat 当前态值，验证内核快照值与事件值的关系 */
    {
        static unsigned poll_ticks[4];
        unsigned tk = ++poll_ticks[slot & 3];
        if ((tk & 0x3fu) == 1u) {
            unsigned short hc[2] = { ABS_HAT0X, ABS_HAT0Y };
            for (int h = 0; h < 2; h++) {
                struct input_absinfo ai;
                memset(&ai, 0, sizeof ai);
                if (ioctl(s->fd, EVIOCGABS(hc[h]), &ai) >= 0)
                    CGM_EV_TRACE(0x1e80u | (unsigned)hc[h] | ((unsigned)(slot & 3u) << 8),
                                 (unsigned)(ai.value & 0xffffu));
            }
        }
    }
#endif""")

# call sites: SYN_DROPPED resync -> with_axes=1 ; end of poll -> with_axes=0
rep("""                                pad_sync(slot);""", """                                pad_sync(slot, 1);""")
# 最后一个 pad_sync(slot) 调用（poll 末尾）
idx = s.rindex("    pad_sync(slot);")
s = s[:idx] + "    pad_sync(slot, 0);" + s[idx + len("    pad_sync(slot);"):]

open(P + '.tmp', 'w', encoding='utf-8', newline='\n').write(s)
os.replace(P + '.tmp', P)
print("R585b patched")
