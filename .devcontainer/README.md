# GitHub Codespaces 构建环境

本目录包含 GitHub Codespaces 的 devcontainer 配置，用于替代 CNB 云开发（额度已耗尽）作为 rkgame 1:1 复刻的构建环境。

## 使用方式

1. 在 GitHub 仓库 `Lieguch/cubegm-build-monkey` 页面，点击绿色按钮 **"Code"** → **"Codespaces"** → **"Create codespace on master"**
2. 或者直接访问：`https://github.com/Lieguch/cubegm-build-monkey/codespaces/new`
3. Codespaces 容器创建后，会自动运行 `.devcontainer/post-create.sh` 安装工具链：
   - `gcc-arm-linux-gnueabihf` / `binutils-arm-linux-gnueabihf`（ARM 交叉工具链）
   - `qemu-user`（qemu-user 行为差分门禁）
   - `strace` / `gdb-multiarch`（调试支持）
   - `ziglang==0.16.0`（与 CI 同一工具链）
4. 在 Codespaces 终端中执行构建：

```bash
# ★ R277：替换 stb_truetype 为 v1.22（与原厂 ≤1.22 对齐，修复 B6A）
git clone --depth 1 --branch v1.22 https://github.com/nothings/stb.git /tmp/stb_v122
cp /tmp/stb_v122/stb_truetype.h src/upstream/stb/stb_truetype.h
head -1 src/upstream/stb/stb_truetype.h   # 应输出：// stb_truetype.h - v1.22 - public domain

# 编译上游组件
sh tools/build_upstream.sh

# 严格原型编译门禁（214/214 零错误）
sh tools/check_arity_compile.sh

# 完整链接
sh tools/link_full.sh

# 验证产物
ls -la build/rkgame.rebuilt.elf
sha256sum build/rkgame.rebuilt.elf

# 推送触发 GitHub CI 验证 B6A
git add -A
git commit -m "R280: stb_truetype v1.22 aligned, rebuild for B6A fix"
git push github master
```

## 环境变量

post-create.sh 会自动设置：
- `ZIG`：zig 可执行文件路径
- `CC`：`$ZIG cc`（ARM 交叉编译器）
- `ZIG_GLOBAL_CACHE_DIR`：`/mnt/workspace/.zig-cache`（避免 zig 全局缓存并发问题）

所有变量已写入 `~/.bashrc`，新终端自动生效。

## 注意

- Codespaces 免费额度：每月 120 核心小时（标准实例），足够多次构建
- 容器停止后工作区内容保留，但已安装的工具链需重新创建容器
- 构建需要网络访问 GitHub（获取源码、Bootlin63 工具链等）
