#!/usr/bin/env python3
"""R587 变异注入自证：每个机制改坏后跑同一套单测，断言必须转红（rc!=0）才算门禁有牙齿。"""
import os
import subprocess
import sys

ROOT = '/data/home/rkgame'
os.chdir(ROOT)

WRAP = '--wrap=read,--wrap=ioctl,--wrap=fstat,--wrap=open,--wrap=close,--wrap=opendir,--wrap=inotify_init1,--wrap=inotify_add_watch,--wrap=fseek,--wrap=fread'
CXXF = '-O1 -g -DCGM_DIAG_TRACE_INPUT -Isrc/compat -Isrc/upgrade -Isrc/upstream/xunzip/posix -Isrc/upstream/xunzip -D_FILE_OFFSET_BITS=32 -fno-pie'


def sh(cmd):
    r = subprocess.run(['bash', '-c', cmd], capture_output=True, text=True)
    return r.returncode, r.stdout + r.stderr


def build_ev(bdir, mod_ev_text):
    os.makedirs(f'{bdir}/inc/src/upgrade', exist_ok=True)
    open(f'{bdir}/inc/src/upgrade/evdev_gamepad.c', 'w').write(mod_ev_text)
    # test_evdev_60.c includes "../src/upgrade/evdev_gamepad.c" relative to its own directory
    os.makedirs(f'{bdir}/tools', exist_ok=True)
    os.symlink(os.path.abspath('src/upgrade/evdev_gamepad.c'), f'{bdir}/unused') if False else None
    # make directory layout <bdir>/tools/test.c and <bdir>/src/upgrade/evdev_gamepad.c so "../src/..." resolves naturally
    os.remove(f'{bdir}/inc/src/upgrade/evdev_gamepad.c')
    os.makedirs(f'{bdir}/src/upgrade', exist_ok=True)
    open(f'{bdir}/src/upgrade/evdev_gamepad.c', 'w').write(mod_ev_text)
    open(f'{bdir}/tools/test.c', 'w').write(open('tools/test_evdev_60.c').read())
    # cgm_upgrade.h lives alongside evdev_gamepad.c when included via "cgm_upgrade.h" -> -Isrc/upgrade covers it
    cmd = (
        f'g++ {CXXF} -w -c tools/zip_c_shim.cpp -o {bdir}/zshim.o && '
        f'gcc {CXXF} -w -c {bdir}/tools/test.c -o {bdir}/test.o && '
        f'g++ -no-pie {bdir}/test.o {bdir}/zshim.o build/r587_ut/buttontoi_x86.o -Wl,{WRAP} -o {bdir}/ev_bin'
    )
    rc, out = sh(cmd)
    if rc != 0:
        raise RuntimeError(f'compile failed for {bdir}:\n{out[-2000:]}')
    return f'{bdir}/ev_bin'


def main():
    all_ok = True
    ev_orig = open('src/upgrade/evdev_gamepad.c').read()
    muts = [
        ('M1_no_factory_table',
         ('if (fc != NULL) {', 'if (0 && fc != NULL) {'),
         ['C9']),
        ('M2_pos_fallback_on_profile',
         ('if (pr == NULL) {\n        static const int default_slots', 'if (1) {\n        static const int default_slots'),
         ['C10']),
        ('M3_idle_rescan_storm',
         ('if (!any_free && g_recheck_miss < 3) {', 'if (!any_free) {\n                g_last_recheck = 0;'),
         ['C12']),
        ('M4_fcfg_fallback_reenabled',
         ('if (!hit && !s->use_fcfg) hit = map_fallback_key(code);', 'if (!hit) hit = map_fallback_key(code);'),
         ['C9']),
    ]
    for tag, (old, new), expect_cases in muts:
        assert old in ev_orig, f'anchor missing: {tag}'
        bdir = f'build/r587_mut/{tag}'
        os.makedirs(bdir, exist_ok=True)
        binp = build_ev(bdir, ev_orig.replace(old, new, 1))
        rc, out = sh(f'{binp} golden/sdcard_min/controller_db.txt golden/sdcard_min/joystick.zip 2>&1')
        fail_lines = [l.strip() for l in out.splitlines() if l.strip().startswith('FAIL')]
        hit_expected = any(c in l for l in fail_lines for c in expect_cases)
        ok = (rc != 0 and hit_expected)
        all_ok &= ok
        print(f"[{'PASS' if ok else 'FAIL'}] {tag}: test rc={rc} fails={len(fail_lines)} expected_in={expect_cases}")
        for l in fail_lines[:4]:
            print('    ', l[:130])

    # M5: zip 缓存被绕过（强制退回线性扫描）-> fseek 次数断言必须红
    zorig = open('src/upstream/xunzip/unzip.cpp').read()
    zo = '    if (s->cd.state != 0) return (s->cd.state == 1);'
    zn = '    return 0;\n' + zo
    assert zo in zorig
    bdir = 'build/r587_mut/M5_linear_zip'
    os.makedirs(f'{bdir}/src', exist_ok=True)
    open(f'{bdir}/unzip.cpp', 'w').write(zorig.replace(zo, zn, 1))
    t_src = open('tools/test_unzip_cache.cpp').read().replace('../src/upstream/xunzip/unzip.cpp', 'unzip.cpp')
    open(f'{bdir}/test_zip.cpp', 'w').write(t_src)
    cmd = (f'g++ -std=gnu++11 -O1 -g -D_FILE_OFFSET_BITS=32 -Isrc/upstream/xunzip/posix -Isrc/upstream/xunzip '
           f'{bdir}/test_zip.cpp -Wl,--wrap=fseek,--wrap=fread -o {bdir}/zip_bin')
    rc, out = sh(cmd)
    if rc != 0:
        raise RuntimeError(f'M5 compile failed: {out[-1000:]}')
    rc, out = sh(f'{bdir}/zip_bin golden/sdcard_min/joystick.zip build/r587_ut 2>&1')
    fl = [l.strip() for l in out.splitlines() if l.strip().startswith('FAIL')]
    ok = (rc != 0 and any('fseek' in l for l in fl))
    all_ok &= ok
    print(f"[{'PASS' if ok else 'FAIL'}] M5_linear_zip_bypass: rc={rc} fails={len(fl)}")
    for l in fl[:3]:
        print('    ', l[:130])

    print('== MUTATION SELF-CHECK RESULT:', 'ALL_RED_AS_EXPECTED' if all_ok else 'SOME_SURVIVED', '==')
    sys.exit(0 if all_ok else 1)


if __name__ == '__main__':
    main()
