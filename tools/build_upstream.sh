#!/bin/sh
# ============================================================
# build_upstream.sh — 编译上游组件（1:1 符号级对齐工厂）
#
# 组件与证据：
#   stb   : stb_truetype v1.22（头文件版本宏）→ C 编译
#           ★ B6A 修复（R277）：原厂 ≤1.22，CI 此前误用 v1.26。
#           v1.26 (2021-08-28) "fix broken rasterizer" 会改变字体 rasterization 输出，
#           导致 frame_hash_abi 与原厂分歧（Factory=dfdaf563 vs Rebuild=ae825958）。
#           与原厂 ≤1.22 对齐，消除字体渲染版本差异。
#   mxml  : mini-XML **v2.9**（工厂实证：mxmlDelete 真递归⇒<2.10；无 mxml_free⇒<2.10；
#           无 2.11 新 API⇒<2.11；有 mxmlFindPath/mxmlGet*⇒>=2.7。换 2.9 后 DIVERGE 75->57）
#           ★ 旧注释写「v3.3.1（16 个静态函数全集比对）」—— 那个判据**没有判别力**：
#             实测 2.6..3.1 的库本体静态函数名集合完全一致（tools/mxml_version_fingerprint.py）。
#   mp3   : Helix MP3 RealNetworks fixpnt（pub/statname.h STAT_PREFIX=xmp3）→ C 编译
#   libiconv: 见 --libiconv 说明（需真源码，本批不含）
#
# 用法:
#   CC="<zig> cc" ZIG_GLOBAL_CACHE_DIR=... sh tools/build_upstream.sh [outdir]
# ============================================================
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
OUT="${1:-$ROOT/build/upstream}"
CC="${CC:-}"
PY="${PY:-python}"
# ★ 2026-10-04（第 138 轮）统一到**唯一权威探测** tools/cgm_cc_probe.sh
#   （本文件此前自带一份拷贝，现改为 source，避免"同一规则写两处"）。
. "$(cd "$(dirname "$0")" && pwd)/cgm_cc_probe.sh" \
    || { echo "!! 编译器探测失败（见 cgm_cc_probe.sh 的说明）" >&2; exit 13; }
mkdir -p "$OUT"

# ★★★ 2026-10-04（第 138 轮）根治：原为 `CC="${CC:-arm-linux-gnueabihf-gcc}"`（**硬编**）。
#   实测事故（云开发工作区只装了 ziglang）：
#     `CC=arm-linux-gnueabihf-gcc` ⇒ 不存在 ⇒ xunzip 的 CXX 被 sed 拼成
#     **`arm-linux-gnueabihf-g c++`**（连编译器名都被切断）⇒ 自举编译失败
#     ⇒ `XUnzip.o` 缺失 ⇒ `link_audit` 报「XUnzip 编译失败」，
#        而真因是"编译器不存在"这条被静默掉的信息。
#   与 tools/build_guest_shim.sh、三个桩脚本同款：按
#   「① CC 环境变量 ② arm 交叉 gcc ③ zig 在 PATH ④ zig 作为 python 包」顺序探测。
#   探测结果**必须打印** ⇒ 报告能自证"这轮用什么编的"。
winpath() {
    if command -v cygpath >/dev/null 2>&1; then cygpath -m "$1"; else printf '%s' "$1"; fi
}

# ★★ R447（2026-12-07）：zig cc 默认 Thumb ⇒ 与原厂 ARM 模式不符（见 link_audit.sh 同款根因）。
#   -mno-thumb 强制 ARM 模式，与原厂逐字对齐。
case "$CC" in
  *zig*) ARCH="-target arm-linux-gnueabihf -mno-thumb -mfloat-abi=hard -mfpu=neon" ;;
  *)     ARCH="-marm -march=armv7-a -mfloat-abi=hard -mfpu=neon -fno-pic" ;;
esac
# ★ 与工厂对齐（见 recon_build.sh 顶部说明）
# ★★ R445（2026-12-07）：钉 _FILE_OFFSET_BITS=32/_TIME_BITS=32（理由同 link_audit.sh：
#   Debian 13 armhf gcc14 默认 64 位偏移重定向，工厂全部 32 位 open/mmap，须逐字对齐）。
FIDELITY="-fno-stack-protector -U_FORTIFY_SOURCE -D_FORTIFY_SOURCE=0 -D_FILE_OFFSET_BITS=32 -D_TIME_BITS=32 -DNDEBUG"
# ★ 2026-09-28：优化档可覆盖（构建事实对齐实验用）。
#   实测证据（mxml 单变量，见 BUILD-FACT-ALIGNMENT.md）：工厂 = **真 glibc 2.24 头 + -O2**。
#     · 真头：`putc`→`_IO_putc`、`getc`→`_IO_getc`
#     · ≥-O1（即非 -Os，因 -Os 定义 __OPTIMIZE_SIZE__ 关掉 extern-inline）：`strdup`→`__strdup`
UPOPT="${UPOPT:--Os}"
# ★★★ 2026-10-01（第 104 轮）**优化档根因修复**：`-O2` -> `-Os`。
#   依据 = `tools/upstream_opt_matrix.py` 的机械扫描（编译器固定为 zig cc = 我们实际用的那一个，
#   唯一变量是档位）。判据 M1 =「与工厂**体积逐字节相同**的共有函数个数」（巧合概率极低）：
#     stb  ：-O2 → 3   ｜ **-Os → 19**  ｜ M2 体积比中位 1.120 → 0.994
#     mxml ：-O2 → 3   ｜ **-Os → 23**  ｜ M2 1.200 → **1.000**
#     mp3  ：-O2 → 1   ｜ **-Os → 6**   ｜ M2 1.216 → 0.950
#   合计 M1 7 → **48**（7 倍）。报告：`report/upstream_opt_matrix.txt`。
#   ★ 与 §0.47「换编译器判负」不矛盾：那个实验的样本混入了"我们重建的 C"的误差，
#     本扫描的样本是**未被重建的上游源码** ⇒ 唯一变量是编译档。
#   ★ `report/dwarf_recon.txt` 里的 `-O2` 只来自 8 个 glibc/CRT CU，**不代表**上游库 ——
#     这正是把"上游库档位"当成已知事实所犯的错。
# ★ 2026-09-28：头集合改为**尾置**（`EXTRA_INC_TRAIL`）——必须在组件自己的 `-I` 之后，
#   否则会盖住组件 vendored 的头（实测：盖住 libiconv 的 iconv.h ⇒ converters.h 编译失败）。
CFLAGS="-c $UPOPT -w -fno-strict-aliasing $ARCH $FIDELITY"
# ★★ 与工厂对齐的第二层：**per-TU 优化档**（2026-09-27 新证据）
#   工厂 DWARF 只覆盖 8 个 CRT/glibc CU ⇒ 应用对象无 DWARF，拿不到 per-TU 的 `-O`。
#   改用**代码形态普查**（tools/codegen_style_census.py，判"帧指针 + r0..r3 全部落栈"的 -O0 序言）：
#       工厂 804 个函数里 **304 个是 -O0 形态**，且 **304 个全部属于 libiconv**；
#       mxml / stb / unzip / mp3 / 应用 **0 个** -O0 形态。
#       交叉表： Thumb∩O0=304 ｜ Thumb∩OTHER=4 ｜ ARM∩O0=0 ｜ ARM∩OTHER=496
#   ⇒ 工厂构建 = 「**libiconv 整 TU 用 `-O0 -mthumb`，其余 ARM + 优化**」。
#   ⇒ 这就是 iconv 族逐函数对拍**全部分歧**的根因：-O0 不删未使用的开头参数（ABI 保持
#     名义形态 r0..r3 = conv,pwc,s,n）；我们在 -Os 下编，LLVM 删掉未使用的 `conv`
#     ⇒ **ABI 左移一格** ⇒ 喂参错位 ⇒ 假发散。证据与最小复现见 `ROOTCAUSE-ABI-SHIFT.md`。
#
#   ★★ 2026-09-27 实测纠错（我先前把第一次链接失败的归因写错了，此处更正）：
#      第一次把 libiconv 改成 `-O0` 后链接失败，报
#          ld.lld: undefined symbol: pipe2 / preadv64 / pwritev64
#      我当时写成"libiconv 在 -O0 下引用了 glibc≥2.10 符号"—— **错了**。
#      lld 的完整报文显示真实引用方是 **zig 自带运行库归档 `libubsan_rt.a`**
#      （`Io.Threaded.processSpawnPosix` / `fileReadPositional`，Threaded.zig）。
#      原因：**zig 的 `-O0` 是 Debug 档 ⇒ 默认启用运行时安全检查 ⇒ 把 libubsan_rt.a 拉进链接**，
#      而该归档引用了我们 glibc 2.7 sysroot 里没有的 `pipe2/preadv64/pwritev64`。
#      ⇒ 与 libiconv 源码无关，**用 `-fno-sanitize=all` 关掉安全检查即可**（下面已加）。
#      （附带仍成立的一条事实：我们的 zig 腿按 glibc **2.7** 出，工厂 CRT DWARF 显示 glibc **2.24**；
#        这是**独立**的一项错配，见 PROJECT-MEMORY §0.17，不由此错误链条推断。）

# ★★★ 2026-09-28：**构建事实**（臂 C 实测，见 BUILD-FACT-ALIGNMENT.md）
#   工厂用**真 glibc 2.24 头**（证据：`putc`→`_IO_putc`、`getc`→`_IO_getc`；
#   真头 `stdio.h:587` 把 putc 定义为无条件宏）＋ clang 不做 `strcmp(x,"lit")==0`→`bcmp`
#   的变换（GCC 不做，需 `-fno-builtin-strcmp`）。
#   头搜索顺序**必须**是「组件自己的头 → GCC include → GCC include-fixed → sysroot/usr/include」：
#     · 额外头排在组件 `-I` 之前会盖住组件 vendored 头（实测盖住 libiconv 的 iconv.h）；
#     · 真 glibc 的 limits.h 用 `#include_next`，不插 GCC include-fixed 会跳进 zig 自带的新版
#       glibc limits.h ⇒ `'__GLIBC_USE' is not defined`。
CGM_TC="${CGM_TC:-$ROOT/cache_tc/bootlin63}"
CGM_GI="$CGM_TC/lib/gcc/arm-buildroot-linux-gnueabihf/6.3.0/include"
CGM_GIF="$CGM_TC/lib/gcc/arm-buildroot-linux-gnueabihf/6.3.0/include-fixed"
CGM_GD="$CGM_TC/arm-buildroot-linux-gnueabihf/sysroot/usr/include"
if [ ! -f "$CGM_GD/stdio.h" ] || [ ! -f "$CGM_GI/stddef.h" ]; then
    echo "★★ 缺工厂同期真头（$CGM_GD）—— 这是构建事实，不是可选优化。" >&2
    echo "   先跑：sh tools/fetch_bootlin63.sh" >&2
    exit 4
fi
CGM_HDR="-nostdinc -I$CGM_GI -I$CGM_GIF -I$CGM_GD"
CGM_FID_EXTRA="-fno-builtin-strcmp"

LIBOPT="${LIBOPT:--O0}"
# ★★★★ 2026-10-20（R219）**读者请注意：下面这段「回退记录」已被后续轮次覆盖，不要照它决策。**
#   现行生效配置（以代码为准，勿读注释猜）：
#     · 上游库 stb/mxml/mp3 → `UPOPT=-Os`（见本文件上方 `UPOPT="${UPOPT:--Os}"`）
#     · libiconv/libcharset → `LIBOPT=-O0` **+ `-mthumb`**，且由**真 GCC** 编（`ICONV_CC`）
#   两条历史结论的现状：
#     ① 下面「`-Os` 净恶化 ⇒ 回退 `-O0`」——那是**用 zig 编 libiconv** 时代的结论；
#        R115 已把 libiconv 改为真 GCC `-O0 -mthumb`（zig 静默忽略 -mthumb 才是真根因），
#        该结论**不再适用于当前配置**，不要据此拒绝 `-Os`/`-O2` 实验。
#     ② 下面「工厂 296 个函数全是 Thumb，我方 Thumb=0，已登记待办」——**R115 已根修**
#        （云上实测 308→0）；R219 把同一配置搬进 CI（`1to1-verify.yml` 的
#        cache-bootlin63 + s52 + P3 的 `ICONV_CC`），并首次把 `isa_mode_gate.py` 立为 CI 硬门禁。
#   ⇒ 保留下文原始记录（审计可追溯），但**不得**当作现行决策依据。
# ★★★ 2026-10-01（第 107 轮）**回退记录**：曾试改为 `-Os`，**实测净恶化，已回退**。
#   实测（同产物、同判据）：`-O0` → 函数总数 788 / PASS 766 / **DIVERGE 17**；
#                          `-Os` → 函数总数 756 / PASS 714 / **DIVERGE 37**。
#   根因：`-O0` **不内联** ⇒ libiconv 的 charset 转换函数各自独立存在，与工厂的 300+ 个
#     独立函数**集合对齐**；`-Os` 把小函数内联掉 ⇒ **32 个函数直接消失**。
#   ★ 我的判据失误（**必须记住**）：libiconv 扫描用的是"空前缀 + 工厂交集" ⇒
#     M3（工厂独有）/M4（我方独有）在**空前缀**下失去意义，于是只剩 M2（体积比中位）
#     ⇒ 被 `-O0` 的 M2=1.853 误导，而**漏掉了"函数消失"这个最严重的退化**。
#     ⇒ 纪律 110：空/宽前缀的组件扫描，**必须**把"共有函数数"也当判据。
#   ★ 仍然成立、且已登记的未对齐项：工厂 libiconv 相关 **296 个函数全是 Thumb**，
#     我方 809 个函数 Thumb = 0（全 ARM）。`zig cc` **静默忽略 `-mthumb`**
#     （实测 `-O2` 与 `-O2 -mthumb` 产物**逐字节相同**；`-Xclang -mthumb` 报 unknown argument）
#     ⇒ Thumb 只能用**真 GCC**（Linux）产出，已登记为待办（`tools/isa_mode_gate.py` 棘轮守着）。
# ★★★ 2026-10-01（第 107 轮）**libiconv/libcharset 的档位根因修复**：`-O0` -> `-Os`。
#   依据 = `_r107_iconv_thumb.py` 的机械判定（编译器固定 zig cc，唯一变量 = 档位；
#   样本 = libiconv17/iconv.c 与 libcharset/localcharset.c，与工厂**同源码**）：
#     档位    M1 体积逐字节相同   M2 体积比中位
#     -O0     0                  1.853   ← 原用档，**所有档位里最差**
#     -O1/-O2 0                  0.844
#     -Os     1                  0.783   ← 采纳
#   ★ 原 `-O0` 的依据是 `codegen_style_census` 的"工厂 304 个 -O0 形态函数全属 libiconv"，
#     **本轮实测推翻**：工厂 libiconv 相关 296 个函数**全是 Thumb**（见下），
#     而 Thumb 的序言（`push {r7,lr}; sub sp,#8; add r7,sp,#0`）与 -O0 序言形似 ⇒ **误判**。
#   ★ 仍未对齐的部分：工厂 libiconv 是 **Thumb**，我方 809 个函数 Thumb = 0（全 ARM）；
#     `zig cc` **静默忽略 `-mthumb`**（实测 `-O2` 与 `-O2 -mthumb` 产物逐字节相同；
#     `-Xclang -mthumb` 报 unknown argument）⇒ Thumb 只能用**真 GCC**（Linux）产出。已登记。
LIBCFLAGS="-c $LIBOPT -fno-sanitize=all -w -fno-strict-aliasing $ARCH $FIDELITY"

# ★★★ 第 115 轮（2026-10-02）Thumb 根修：libiconv/libcharset **独立用真 GCC 编 Thumb**。
#   工厂构建事实（第 107 轮已证）：libiconv 296 个函数全是 Thumb，`.comment`=GCC 6.x，
#   即工厂用 `arm-linux-gnueabihf-gcc -O0 -mthumb` **单独**编这两个 TU；应用层才是 ARM。
#   `zig cc` **静默忽略 -mthumb**（实测 -O2 与 -O2 -mthumb 产物逐字节相同）——
#   这是 zig(clang 驱动)对本 target 的限制，不是 libiconv 的问题。
#   联网核实（第 115 轮）：LLVM D33448 / HowToCrossCompileBuiltinsOnArm.rst / llvm-dev ——
#   在**真 clang/gcc** 下 `-mthumb` 或 `thumbv7-linux-gnueabihf` 完整支持 Thumb2。
#   ⇒ 根修 = libiconv 走独立的 ICONV_CC（默认=$CC，保本机 zig 仍可编 ARM 对象）；
#     云上设 ICONV_CC=<真 GCC> 即产出 Thumb。收敛验证交 `tools/isa_mode_gate.py`
#     （期望 mismatch 从基线 308 大幅下降）。这是**工具链根因**，非补丁。
# ★★★ 2026-10-20（R219）**单一真源**：bootlin63 若就绪就自动用于 libiconv，不靠每个 workflow 各写一份。
#   理由（纪律"同一规则禁止写两处"）：R219 先在 `1to1-verify.yml` 里写了 `ICONV_CC=…`，
#   而 `1to1-qemu-behav.yml` / `gcc-vs-clang-fidelity.yml` 同样调本脚本却没写 ⇒
#   **同一 commit 的两个门禁会测到两份不同的二进制**（一份 Thumb、一份 ARM），
#   任何"行为一致"的结论都失去可比性。⇒ 把"用哪个编译器"收敛到本文件一处。
#   ★ 探测式而非路径式：必须能**真的跑起来**（`--version` 成功）才采用 ——
#     否则本机 Windows 上有 `cache_tc/bootlin63`（Linux ELF）会被误用 ⇒ 编译全崩。
_BL="$ROOT/cache_tc/bootlin63/bin/arm-buildroot-linux-gnueabihf-gcc"
if [ -z "${ICONV_CC:-}" ] && [ -x "$_BL" ] && "$_BL" --version >/dev/null 2>&1; then
    ICONV_CC="$_BL"
    echo "== libiconv 编译器：bootlin63 真 GCC（工厂同期，产出 Thumb2）=="
fi
ICONV_CC="${ICONV_CC:-$CC}"
# ★ ICONV_CC 可能 ≠ $CC（云上用真 GCC，本机/CI 仍是 zig）⇒ 目标/架构参数必须跟着 ICONV_CC 走，
#   不能复用上面只跟 $CC 分支的 $ARCH —— 否则本机/CI 的 zig 会收到 `-march=armv7-a` 而无
#   `-target` ⇒ 默认 x86_64 target 直接报 "unsupported option -march"（回归）。
case "$ICONV_CC" in
  *zig*) ICONV_ARCH="-target arm-linux-gnueabihf -mno-thumb -mfloat-abi=hard -mfpu=neon" ;;
  *)     ICONV_ARCH="-marm -march=armv7-a -mfloat-abi=hard -mfpu=neon -fno-pic" ;;
esac
# ★★ R447：原 `-mthumb` 的注释「zig cc 静默忽略 ⇒ 回到 ARM」是**错误假设** ——
#   实测 zig cc 对 `-target arm-linux-gnueabihf` **默认就生成 Thumb**（16 位指令），
#   并非忽略 -mthumb。⇒ 去掉 -mthumb，由 ICONV_ARCH 的 -mno-thumb 统一钉 ARM 模式。
ICONV_FLAGS="-c $LIBOPT -fno-sanitize=all -w -fno-strict-aliasing $ICONV_ARCH $FIDELITY"

say() { echo "== $* =="; }

# ★★★ ICONV_ONLY=1：只编 libiconv/libcharset（第 115 轮 Thumb 根修实验专用），跳过
#   stb/mxml/mp3 —— 它们已由上传的 `build/upstream/*.o`（zig ARM）供应，不重编，
#   从而把「libiconv 变 Thumb」做成严格单变量（其余上游库保持 zig ARM 不变）。
#   默认 0 = 全量（原行为逐字不变）。
if [ "${ICONV_ONLY:-0}" != "1" ]; then

# ---------- 1) stb_truetype ----------
say "stb_truetype v1.22"
SDL="$ROOT/src/upstream/stb"
if $CC $CFLAGS -I"$(winpath "$SDL")" ${EXTRA_INC_TRAIL:-$CGM_HDR} "$(winpath "$SDL/stb_truetype_impl.c")" -o "$(winpath "$OUT/stb_truetype.o")" 2>"$OUT/_err_stb.txt"; then
    echo "  OK stb_truetype.o"
else
    echo "  FAIL stb"; head -3 "$OUT/_err_stb.txt"
fi

# ---------- 2) mini-XML v2.9 ----------
say "mini-XML v2.9"
MD="$ROOT/src/upstream/mxml"
mxml_ok=0; mxml_bad=0
for f in "$MD"/mxml-*.c; do
    [ -f "$f" ] || continue
    b=$(basename "$f" .c)
    # testmxml.c 是示例程序，不编
    if $CC $CFLAGS -I"$(winpath "$MD")" ${EXTRA_INC_TRAIL:-$CGM_HDR} "$(winpath "$f")" -o "$(winpath "$OUT/mxml_$b.o")" 2>"$OUT/_err_$b.txt"; then
        mxml_ok=$((mxml_ok + 1))
    else
        mxml_bad=$((mxml_bad + 1)); echo "  FAIL $b"; head -3 "$OUT/_err_$b.txt"
    fi
done
echo "  mxml: OK $mxml_ok / FAIL $mxml_bad"

# ---------- 3) Helix MP3 (fixpnt) ----------
say "Helix MP3 fixpnt (STAT_PREFIX=xmp3)"
PD="$ROOT/src/upstream/mp3"
mp3_ok=0; mp3_bad=0
for f in "$PD"/real/*.c; do
    [ -f "$f" ] || continue
    b=$(basename "$f" .c)
    # 纯数据文件：其表由工厂 .rodata 镜像供应（factory_image.S 已别名），跳过编译
    case "$b" in mp3tabs|trigtabs|hufftabs) echo "  SKIP $b（纯数据，由工厂镜像供应）"; continue ;; esac
    MP3EXTRA=""
    case "$b" in mp3dec) MP3EXTRA="-DMP3GetNextFrameInfo=mp3_unused_GetNextFrameInfo" ;; esac
    if $CC $CFLAGS $MP3EXTRA -I"$(winpath "$PD")" -I"$(winpath "$PD/pub")" -I"$(winpath "$PD/real")" ${EXTRA_INC_TRAIL:-$CGM_HDR} \
         "$(winpath "$f")" -o "$(winpath "$OUT/mp3_$b.o")" 2>"$OUT/_err_mp3_$b.txt"; then
        mp3_ok=$((mp3_ok + 1))
    else
        mp3_bad=$((mp3_bad + 1)); echo "  FAIL $b"; head -3 "$OUT/_err_mp3_$b.txt"
    fi
done
echo "  mp3: OK $mp3_ok / FAIL $mp3_bad"

fi   # end ICONV_ONLY

# ---------- 4) GNU libiconv 1.17（真源码，非桩） ----------
say "GNU libiconv 1.17"
LD="$ROOT/src/upstream/libiconv17"
if [ -f "$LD/iconv.c" ]; then
    if $ICONV_CC $ICONV_FLAGS -I"$(winpath "$LD")" "$(winpath "$LD/iconv.c")" ${EXTRA_INC_TRAIL:-$CGM_HDR} -o "$(winpath "$OUT/libiconv_iconv.o")" 2>"$OUT/_err_libiconv.txt"; then
        echo "  OK libiconv_iconv.o"
    else
        echo "  FAIL libiconv"; head -3 "$OUT/_err_libiconv.txt"
    fi
else
    echo "  SKIP（缺 src/upstream/libiconv17/iconv.c）"
fi

# ---------- 5) libiconv 附属：libcharset/localcharset.c（locale_charset） ----------
LC="$ROOT/src/upstream/libcharset"
if [ -f "$LC/localcharset.c" ]; then
    if $ICONV_CC $ICONV_FLAGS -I"$(winpath "$LD")" -I"$(winpath "$LC")" "$(winpath "$LC/localcharset.c")" ${EXTRA_INC_TRAIL:-$CGM_HDR} -o "$(winpath "$OUT/libiconv_localcharset.o")" 2>"$OUT/_err_localcharset.txt"; then
        echo "  OK libiconv_localcharset.o"
    else
        echo "  FAIL localcharset"; head -3 "$OUT/_err_localcharset.txt"
    fi
fi

# ---------- 6) xunzip（C++ 移植）**自举** ----------
# ★★2026-10-03（第121 轮，判据 XUNZIP-BOOTSTRAP.md）**结构性根治**。
#   病灶：`link_full.sh:146` 期望 `src/upstream/xunzip/XUnzip.o`，
#     而 `.gitignore` 排除 `*.o`（红线 3：构建产物不入库）
#     ⇒ **任何新克隆 / 新云工作区都必然缺它**
#     ⇒ `link_audit` rc=4 / `link_full` rc=12，整轮构建报废。
#   而 `cnb_ladder.sh:99` 早就用 `UP=` **显式上传**它——
#     ⇒ **同一个"预编译产物依赖"写了两处，其中一处（这里）漏了**。
#   根治：由本脚本**自己编出来**，任何环境都能自举；
#   `link_full.sh` 的 `DIAG_XUNZIP` 覆盖机制保持不变（诊断版仍可替换）。
XU="$ROOT/src/upstream/xunzip"
XU_O="$XU/XUnzip.o"
if [ -s "$XU/unzip.cpp" ] && [ -s "$XU/zip.cpp" ]; then
    # C++ 编译器：$CC 形如 "<zig> cc" / "arm-linux-gnueabihf-gcc" ⇒ 换成对应的 c++/g++
    # ★★ 2026-10-04（第 138 轮）修 sed 缺陷：原式
    #   `s|[[:space:]]*cc[[:space:]]*$| c++|; s|[[:space:]]*gcc[[:space:]]*$| g++|`
    # ★★ 2026-10-04（第 138 轮）修 sed 缺陷 —— 两处（自证抓到的）：
    #   ① **顺序错**：原式
    #      `s|[[:space:]]*cc[[:space:]]*$| c++|; s|[[:space:]]*gcc[[:space:]]*$| g++|`
    #      对 `arm-linux-gnueabihf-gcc` 会**先**命中第一条（尾部 `cc`）⇒ 拼成
    #      `arm-linux-gnueabihf-g c++` ⇒ 连编译器名都被切断。
    #   ② **分隔符冲突**：`(^|[/ ])` 里的 alternation `|` 与 `s|...|...|` 的分隔符
    #      同字符 ⇒ `sed: unknown option to 's'`（自证时 5/5 腿全空）。
    #   修法：分隔符换成 `#`（模式里不会出现），并按后缀优先级一次替换。
    CXX=$(printf '%s' "$CC" | sed -E \
        -e 's#(^|[/ ])arm-linux-gnueabihf-gcc$#\1arm-linux-gnueabihf-g++#' \
        -e 's#(^|[/ ])arm-buildroot-linux-gnueabihf-gcc$#\1arm-buildroot-linux-gnueabihf-g++#' \
        -e 's#(^|[/ ])gcc$#\1g++#' \
        -e 's#[[:space:]]+cc$# c++#')
    # _need=1 表示"要编译"。先看现成 .o 是否**已是最新**（源不比它新）⇒ 可跳过。
    # ★ 反过来写会出静默假绿：改了源码却沿用旧 .o。
    # ★★ 2026-10-04（第 138 轮）补 fail-closed：`.o` **不存在**时必须编译。
    #   实测病灶：`XUnzip.o` 被上一轮失败的 `link_audit` 删除（该脚本的纪律是
    #   "编译失败即删目标对象、禁止链接陈旧对象"），而本脚本的 `_need` 判据只比
    #   **时间戳**（`if [ -s "$XU_O" ]`）⇒ 目标不存在时**整个 if 块被跳过**
    #   ⇒ 静默不编译、不报错 ⇒ 后续 `link_audit` 报「XUnzip 编译失败」而真因是
    #   **"上一步删了它，这一步没重建"**。两轮都看不出因果。
    #   修法：`_need` 初始为 1，**仅在 .o 存在且不陈旧**时才置 0。
    _need=1
    if [ -s "$XU_O" ]; then
        _stale=0
        for _s in unzip.cpp zip.cpp operator_shim.cpp unzip.h zip.h; do
            if [ -f "$XU/$_s" ] && [ "$XU/$_s" -nt "$XU_O" ]; then _stale=1; break; fi
        done
        [ "$_stale" = "0" ] && _need=0
    fi
    if [ "$_need" = "1" ]; then
        echo "-- xunzip：自举编译 C++（$CXX）"
        # ★★★ 2026-10-04（第 130 轮）**根修：C++17 移除 `register` ⇒ 自举必失败**。
        #   症状（云开发实测，link rc=12 阻断）：`unzip.cpp` 用 zlib 原生的
        #     `register uInt j;` / `register int k;` …（5 处），而 `zig c++` 默认
        #     **C++17** ⇒ 报 `ISO C++17 does not allow 'register' storage class
        #     specifier [-Wregister]`（5 errors generated）⇒ `XUnzip.o` 缺失
        #     ⇒ `link_full.sh` 的 fail-closed 直接报「XUnzip 对象不存在」exit 12。
        #   根因：**标准版本不匹配**（不是源码坏、不是工具链缺功能）。
        #     权威依据：cppreference「Storage class specifiers」——`register`
        #     "deprecated (until C++17)"；WG21 **N4340**《Remove Deprecated Use of
        #     the register Keyword》自 C++17 起移除该 specifier。
        #   修法：显式钉到 **gnu++11**（工厂 CFLAGS 同款 `gnu11` 口径，见
        #     `PROJECT-MEMORY` 工厂 CFLAGS `-std=gnu11`），不用 `-std=c++17` 硬改源码。
        #   回退：删除 `${XU_STD:-}` 即可（但会重新链接失败 —— 它是必需的）。
        XU_STD="${XU_STD:--std=gnu++11}"
        # ★★ 2026-10-04（第 130 轮）**根修之二：XUnzip 编译缺 `-target` ⇒ 编出宿主 x86-64**。
        #   症状（修完 `-std` 后暴露的新失败）：`ld.lld: error: XUnzip.o is
        #     incompatible with armelf_linux_eabi`。
        #   根因：原命令 `$CXX -c …` **完全没有目标三元组参数**。`$CXX` 只是把
        #     `$CC`（形如 `<zig> cc`）里的 `cc` 换成 `c++` —— **`<zig>` 后面没有跟
        #     `-target arm-linux-gnueabihf`**（那个参数在本脚本里是通过 `$ARCH`
        #     传给各组件的，XUnzip 这一行**从来没带上**）⇒ `zig c++` 按默认宿主
        #     目标编译 ⇒ 产出 `EM_X86_64 / ELFCLASS64` 的 .o。
        #   实测证据：改前 `XUnzip.o` header = `EM_X86_64 / ELFCLASS64`；
        #     显式加 `-target arm-linux-gnueabihf` 后 = `EM_ARM / ELFCLASS32` ✓。
        #   ★ 连带解释了一个更早的怪现象：`elf_syms.py` 读 `XUnzip.o` 得到 0 符号 ——
        #     那不是工具坏，而是**它在读一个 x86-64 对象**（详见 elf_syms.py 的
        #     ELF64 支持说明；该支持本身仍需保留，用于诊断这类目标错配）。
        #   修法：目标参数与 `$ARCH` **同源**（`$ARCH` 已按 `$CC` 区分 zig / 非 zig）。
        #   回退：删掉 `$ARCH` 即可（但会重新链接失败 —— 目标是必需的）。
        # ★ 顺带修的第三个缺陷：`EXTRA_XU_FLAGS` 原是**裸引用**（无 `:-` 默认值），
        #   而本脚本开头 `set -u` ⇒ 外部未传该变量时**整条命令死在 shell 展开阶段**
        #   （报 `EXTRA_XU_FLAGS: unbound variable`），连编译都没开始、错误日志为空。
        #   潜伏原因是早先 `_need` 分支从未真正执行到。现已改为 `${EXTRA_XU_FLAGS:-}`，
        #   与本文件其它 `EXTRA_INC_TRAIL` 的写法对齐。
        if $CXX -c $ARCH $CGM_FID_EXTRA $XU_STD -O2 -w -fno-exceptions -fno-rtti -D_FILE_OFFSET_BITS=32 -D_TIME_BITS=32 -DNDEBUG ${EXTRA_XU_FLAGS:-} \
             -I"$(winpath "$XU")" -I"$(winpath "$XU/posix")" \
             "$(winpath "$XU/unzip.cpp")" -o "$(winpath "$XU_O")" 2>"$OUT/_err_xunzip.txt"; then
            echo "   OK XUnzip.o（$(wc -c < "$XU_O") B，$XU_STD）"
        else
            echo "   FAIL xunzip 自举（$XU_STD）"; head -6 "$OUT/_err_xunzip.txt" 2>/dev/null
            rm -f "$XU_O"
        fi
    else
        echo "-- xunzip：XUnzip.o 已是最新（$(wc -c < "$XU_O") B），跳过编译"
    fi
    # 符号自检：必须能提供工厂那 5 个 XUnzip_* 入口，缺则**响亮失败**
    # ★★★ 2026-10-04（第 130 轮）**修正自检口径**（原口径从一开始就是错的）。
    #   原来 grep 的是**裸名** `OpenZipU/FindZipItemA/UnzipItem/CloseZipU/GetZipItemA`，
    #   但本组件是 **C++ 编译**（`unzip.cpp`），导出的是 **Itanium mangled 名**；
    #   工厂侧同样如此 —— `upstream/factory_component_funcs.json` 的 XUnzip 段
    #   **64 个符号全部是 mangled 名**，且**根本没有** `OpenZipU`/`CloseZipU`
    #   （工厂用的是 `TUnzip` 类的成员函数）。
    #   ⇒ 原口径即使编译成功也会**永远报"缺入口符号"**（假失败），
    #     而 `exit 12` 又会阻断整条构建 ⇒ 仪器缺陷伪装成代码缺陷。
    #   修正为按**工厂真实符号名**核对（取自 factory_component_funcs.json 的 TUnzip 段）。
    if [ -s "$XU_O" ]; then
        _sy=$($PY "$(winpath "$ROOT/tools/elf_syms.py")" "$(winpath "$XU_O")" 2>/dev/null)
        _miss=""
        for _s in _ZN6TUnzip4OpenEPvjj _ZN6TUnzip5CloseEv _ZN6TUnzip3GetEiP8ZIPENTRY \
                 _ZN6TUnzip5UnzipEiPvjj _ZN6TUnzip4FindEPKchPiP8ZIPENTRY; do
            printf '%s' "$_sy" | grep -q "	$_s" || _miss="$_miss $_s"
        done
        if [ -n "$_miss" ]; then
            echo "★★ XUnzip.o 缺工厂入口符号（mangled 口径）：$_miss ⇒ 就地失败（不靠下游 undefined 兜底）" >&2
            exit 12
        fi
        echo "   符号自检通过（TUnzip 工厂入口 5 个，mangled 口径）"
    fi
else
    echo "★ xunzip 源缺失（$XU/unzip.cpp 或 zip.cpp）—— 若确实不需要可忽略；" >&2
    echo "  若需要请从 zip_utils.zip 解包（见 src/upstream/xunzip/.XUnzip.src.sha256）。" >&2
fi

echo "== 产物 =="
ls -1 "$OUT"/*.o 2>/dev/null | wc -l
echo "== 符号核对 =="
{
    for o in "$OUT"/*.o; do
        [ -f "$o" ] || continue
        $PY "$(winpath "$ROOT/tools/elf_syms.py")" "$(winpath "$o")" 2>/dev/null
    done
} > "$OUT/_syms.tsv"
for s in stbtt_InitFont stbtt_ScaleForPixelHeight stbtt_GetFontVMetrics \
         mxmlFindElement mxmlLoadFile mxmlSaveFile mxmlDelete MP3InitDecoder MP3Decode \
         libiconv libiconv_open libiconv_close; do
    printf "  %-30s %s\n" "$s" "$(awk -F'\t' -v s="$s" '$1=="DEFINED" && $2==s {c++} END{print c+0}' "$OUT/_syms.tsv")"
done
