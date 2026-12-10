#!/usr/bin/env python3
"""R510: 最小 libretro host —— dlopen 原厂 libemu_fba.so，记录 core 调用的 environment(cmd) 全序列。
目的：铁证 core 读 ROM 需要哪些 environment 能力（不靠静态猜）。
运行环境：InstaBox (Linux arm64 用户态可跑 armhf? 否) —— 本脚本设计为在 **armhf QEMU-user** 下运行，
         或由 host 编译成 32 位 ARM 可执行后跑。
"""
import ctypes, sys, os, struct, time

SO = sys.argv[1] if len(sys.argv) > 1 else "/sdcard/cubegm/cores/libemu_fba.so"
ROM = sys.argv[2] if len(sys.argv) > 2 else "/sdcard/000/s1945p.zip"

ENV_CALLS = []      # [(cmd, ptr_val0)]
PX_FMT = []

# 回调原型: bool environment(unsigned cmd, void* data)
@ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_uint, ctypes.c_void_p)
def environment(cmd, data):
    v0 = ctypes.cast(data, ctypes.POINTER(ctypes.c_uint)).contents.value if data else 0
    ENV_CALLS.append((cmd, v0))
    sys.stderr.write("ENV cmd=%d (0x%x) data=%#x *data=%#x\n" % (cmd, cmd, data or 0, v0))
    sys.stderr.flush()
    return 0    # 全部拒绝（与我方未实现 case 一致）——看 core 是否因此不读 ROM

@ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint, ctypes.c_uint, ctypes.c_size_t)
def video_refresh(data, w, h, pitch):
    sys.stderr.write("VIDEO_REFRESH data=%#x %dx%d pitch=%d\n" % (data or 0, w, h, pitch)); sys.stderr.flush()

@ctypes.CFUNCTYPE(ctypes.c_size_t, ctypes.c_void_p, ctypes.c_size_t)
def audio_batch(data, frames):
    return frames

@ctypes.CFUNCTYPE(None)
def input_poll():
    pass

@ctypes.CFUNCTYPE(ctypes.c_short, ctypes.c_uint, ctypes.c_uint, ctypes.c_uint, ctypes.c_uint)
def input_state(port, dev, idx, iid):
    return 0

lib = ctypes.CDLL(SO, mode=ctypes.RTLD_GLOBAL)
lib.retro_set_environment(environment)
lib.retro_set_video_refresh(video_refresh)
lib.retro_set_audio_sample_batch(audio_batch)
lib.retro_set_input_poll(input_poll)
lib.retro_set_input_state(input_state)
lib.retro_init()

class GameInfo(ctypes.Structure):
    _fields_ = [("path", ctypes.c_char_p), ("data", ctypes.c_void_p), ("size", ctypes.c_size_t), ("meta", ctypes.c_char_p)]

g = GameInfo(ROM.encode(), None, 0, None)
sys.stderr.write("== retro_load_game(%s)\n" % ROM); sys.stderr.flush()
t0 = time.time()
r = lib.retro_load_game(ctypes.byref(g))
sys.stderr.write("== retro_load_game ret=%d 用时=%.2fs\n" % (r, time.time() - t0)); sys.stderr.flush()
for i in range(60):
    lib.retro_run()
sys.stderr.write("== 60 帧 retro_run 完成; video_refresh 次数=%d\n" % 0); sys.stderr.flush()
sys.stderr.write("== environment cmd 统计: %s\n" % sorted(set(c for c, _ in ENV_CALLS))); sys.stderr.flush()
