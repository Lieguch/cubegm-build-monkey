#!/bin/bash
# ============================================================
# GitHub Codespaces post-create 脚本 —— rkgame 1:1 构建环境初始化
# 在 Codespaces 容器首次创建后运行一次，安装构建所需工具链
# ============================================================
set -e

echo "=== 安装系统依赖 ==="
sudo apt-get update -qq
sudo apt-get install -y -qq \
  gcc-arm-linux-gnueabihf \
  binutils-arm-linux-gnueabihf \
  qemu-user \
  strace \
  gdb-multiarch \
  bzip2 \
  wget \
  curl \
  git \
  make \
  patch

echo "=== 安装 zig (与 CI 同一工具链 ziglang==0.16.0) ==="
pip install --quiet --disable-pip-version-check ziglang==0.16.0
ZIG="$(python3 -c 'import ziglang,os;print(os.path.join(os.path.dirname(ziglang.__file__),"zig"))')"
chmod +x "$ZIG"
# 将 zig 加入 PATH（持久化）
echo "export ZIG=\"$ZIG\"" >> ~/.bashrc
echo 'export CC="$ZIG cc"' >> ~/.bashrc
echo 'export PATH="$PATH:$(dirname "$ZIG")"' >> ~/.bashrc
export CC="$ZIG cc"
export ZIG_GLOBAL_CACHE_DIR=/mnt/workspace/.zig-cache
echo 'export ZIG_GLOBAL_CACHE_DIR=/mnt/workspace/.zig-cache' >> ~/.bashrc

echo "=== 验证编译器 ==="
"$ZIG" cc --version 2>&1 | head -1
arm-linux-gnueabihf-gcc --version | head -1

echo "=== 环境初始化完成 ==="
echo "ZIG=$ZIG"
echo "CC=$CC"
