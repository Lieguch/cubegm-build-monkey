#!/bin/sh
# R353 诊断版重编（root.dat 定位探针）——云端执行脚本
cd /data/workspace/1to1 || exit 9
rm -rf build/diag_obj build/upstream 2>/dev/null
export CC="/data/home/.local/lib/python3.13/site-packages/ziglang/zig cc"
sh tools/build_diag.sh /data/workspace/rkgame.diag2 > /tmp/bd.log 2>&1
echo done > /tmp/bd.done
ls -la /data/workspace/rkgame.diag2 2>/dev/null || tail -5 /tmp/bd.log
