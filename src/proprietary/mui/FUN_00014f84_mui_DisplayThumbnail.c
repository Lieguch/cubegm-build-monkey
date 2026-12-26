/* ============================================================
 * mui_DisplayThumbnail   @ 0x00014f84   size=568B   callers=1
 * module: 02_mui_menu_ui
 * ============================================================ */

/* ---- 重建注入：Ghidra 函数文件本身无 include ---- */
#include "ghidra_compat.h"
#include "globals.h"
#include "proto.h"

void mui_DisplayThumbnail(void)

{
  gh_u4 *iVar1;
  int iVar2;
  void *__ptr;
  gh_u1 *puVar4;
  gh_u4 local_38c;
  /* ★ R180 根修（GAP 18.02，与 R173 FBA_Load / R179 八条同构）：
   * -0x388..-0x35c 是 mui_blockcopy(param_1=&local_370, param_2=&local_388) 的
   * **连续 12 个 int 参数槽**。Ghidra 把它们拆成 12 个独立标量，于是 C 层
   * `&local_370` / `&local_388` 只让**首元素**的地址逃逸；`mui_blockcopy` 却按
   * `int*` 索引 param_1[1..5] / param_2[1..5]（= local_36c..35c / local_384..374）。
   * 按 C 标准这是跨对象访问（UB）⇒ `-Os` 判定后 11 个槽为死存储并整段删除。
   * 实测铁证（云机 arm-linux-gnueabihf-gcc 14.2）：
   *   -O0：`bl mui_blockcopy` 前 13 条栈 str（12 槽全写）
   *   -Os：调用前仅 2 条 str（`str r4,[r1]`=param_2[0]、`str r3,[sp,#20]`=param_1[0]）
   *        ⇒ 其余 10 槽是栈垃圾 ⇒ 缩略图 blit 用错 stride/src/dst，行为发散。
   * 集合级 Δ 门禁**放行了本条**：af29c/af2a0/af6b8/af6bc/af6c0/af6c4 在本函数
   * 的 memcpy 循环里仍被引用 ⇒ 符号未消失 ⇒ Δ=[]（GAP 18.01 盲区，已由
   * dce_ref_diff.py --count 出现次数级判据堵住）。
   * 数组化让地址逃逸覆盖整段：mui_blockcopy(&blk[6],&blk[0]) 后
   * [6..11] 收 param_1、[0..5] 收 param_2，-Os 不再消除任何一个槽。
   * 回退：本段整体还原为 12 个标量声明 + 原调用即可。 */
  int blk[12];
  gh_u1 auStack_358 [128];
  gh_u1 auStack_2d8 [128];
  char acStack_258 [128];
  char acStack_1d8 [128];
  /* ★★★ R305 根修（真机 SIGSEGV 归因 · ZIPENTRY 尺寸/取址族 · 本轮真机实证）：
   *
   * 【症状】真机 0.2-0.4s 闪重启；crash.txt = SIGSEGV si_code=1(MAPERR)
   *   si_addr=0x10001000（不在 /proc/self/maps 任何区 ⇒ 野指针），ms=5868；
   *   调用链 UnzipItem → TUnzip::Unzip → unzReadCurrentFile → inflate
   *   → inflate_blocks → inflate_codes（pc=0x60d7d4 落在 inflate_codes sym@0x60d404+2384 内）。
   *   寄存器 r3=0x10001000（= si_addr）、r2=0xb2f116d8（合法映射）⇒ 解压中读到坏指针。
   *
   * 【机制 · 我方 ELF 机器码实锤】本函数 `size_t local_30;` **声明后从未赋值**
   *   ⇒ -Os 下 r0 残留 ⇒ `malloc(local_30)` 实为 **malloc(0)**（实测机器码 0x4e558c
   *   `bl 0x4015d0`，其前 r0 的最后写入 = FindZipItemA 的返回值 0）。
   *   随后 `UnzipItem(iVar1,local_38c,__ptr,0,3)` 走 ZIP_MEMORY 路径：工厂
   *   TUnzip::Unzip 以 16KB 为块循环填满 dst（unzReadCurrentFile(uf,out,16384);
   *   out += 16384;）⇒ dst 尺寸不足 ⇒ 连续越界写 ⇒ 堆破坏 ⇒ inflate 内部
   *   解引用坏指针 ⇒ SIGSEGV ⇒ 设备重启（0.2-0.4s 闪重启即此因）。
   *
   * 【工厂真相 · 权威源 tool/factory_t1.txt（835 函数带符号反汇编）+ 字节指纹校准】
   *   - 本函数工厂真实基址 = 0x14f84 - 0xb474 = **0x9B10**
   *     （校准方式：`sub sp,sp,#884`（e24ddfdd）在 factory_text.bin 全 blob 唯一命中
   *      @0xb478，且 +32 处 `mov r2,#128` 恰为 idx9 ⇒ 偏移 0xb474 对应 Ghidra 0x14f84）
   *   - 工厂把 ZIPENTRY 放栈上：`add r9,sp,#576`（= sp+144*4）
   *   - 工厂 malloc 尺寸 = `LDR r0,[sp,#872]` = ZIPENTRY + 296 = **unc_size**
   *     （原始字 @0x15080 `e59d0368` = LDR r0,[sp,#872]；@0x15084 `ebffd1ac` = BL malloc）
   *   ⇒ 工厂语义 = `malloc(unc_size)`，与 Find → Get 填充的
   *      `ze->unc_size = ufi.uncompressed_size`（src/upstream/xunzip/unzip.cpp:3959）精确对应。
   *
   * 【布局】ZIPENTRY sizeof = **304**（工厂 `memset(r0,#304)` + Get 的 304B memcpy 自洽；
   *   unc_size@296、额外字段@300）。原声明 **296B 少 4 字节** ⇒ unc_size 落在缓冲外。
   *
   * 【修复】本地 ZIPENTRY 改用 R284 基建 `ze_t`（304B、对齐 4、含 `_296_4_`），
   *   malloc 实参 = `auStack_158._296_4_`（= unc_size），删除未赋值的 local_30。
   *   顺带消除原 `gh_u1[296]` 的非对齐 int 访问隐患（改后偏移 296 处按对齐 4 访问）。
   *
   * 【回退】本段整体还原为 `gh_u1 auStack_158[296]` + `size_t local_30` +
   *   `__ptr = malloc(local_30);` 即可（但会重新引入 malloc(0) 崩溃）。 */
  ze_t auStack_158;

  /* ★★★ R326（2026-11-06，真机 21 轮 SIGSEGV 防御）：
   *   真机 21 轮 crash：缩略图线程在 000.dat 遍历中 fread 内部 SIGSEGV
   *   （si_addr=0x3a98，pc 在 libc fread，FILE 结构字段被踩）。
   *   已证伪：UAF（fopen 同地址复用）/双关（17 open=16 close+1 在用）/
   *   几何并发越界（6b8/6c0/6c4 仅 LoadConfig 写一次）/free×遍历（崩时未按键）。
   *   已确证：每 1.2s 全量 2×3905 条遍历（找不到时无限重试，清零分支后 index
   *   不递增）＝30 万次 fread 的病态负载 × 与主线程长并发＝踩踏暴露窗口。
   *   ★ 修法 A（本条）：缓存「该 index 无缩略图」结论——清零分支即定论，
   *     后续同 index 直接跳过遍历（可见行为不变：仍显示空白）。
   *     这把并发/IO 窗口从无限次收窄到 1 次，不动 XUnzip 一行（1:1 安全）。 */
  /* ★★★ R587 缩略图重扫根治（62号真机全量日志铁证，取代 R326 的残缺缓存）：
   *
   * 【62号实证病因】
   *   ① 原厂节拍（0x1972c）：缩略图线程首轮 + 此后每 64 拍（≈1.07s）调一次本函数。
   *   ② 两帧状态机（0x14f84 机器码）：找到 `_00k.raw` 后 `DAT_003af280++`；找不到且 seq!=0
   *      时清 `DAT_003af280=0` 再查 `_000.raw`。
   *      62号实测：命中 `_000.raw` **119 次**、命中 `_001.raw` **0 次**，而 `want=_001.raw`
   *      产生了 **200,656 行 ZIPNAME 比较**（占总 ZIPNAME 的 53%）——每轮先全表 miss `_001`
   *      再重查 `_000`。
   *   ③ R326 缓存副作用：缓存 `want_idx!=0` 无图时既没把 `DAT_003af280` 清 0，也没画回退的
   *      `_000.raw`，而是贴 `menu.raw` 把已显示的缩略图盖掉；且 `_000` 本身不存在时不缓存。
   *   ④ 主线程等待：`mui_type:48`、`mui_recent:216/317`、`mui_shoucang:201/313`、
   *      `mui_search:61`、`mui_setting:65`、`mui_video_setting` 等在
   *      `while ((DisplayThumbnailflag & 8) != 0) usleep(1000)` 死等缩略图线程清位 3。
   *      62号实测最长连续 **5,310 次 usleep(1000)（每次 sleep ≥1ms ⇒ 硬下界 ≥5.31 秒
   *      不读手柄、不执行菜单分支、不调按键音 SoundPlay）**，另有 1,886/846/677 三段。
   *
   * 【修法：像素缓存 + 按 (file_idx, seq) 精确负缓存，画面语义与原厂 1:1】
   *   · 同 `file_idx`（DAT_003af27c）的某 `seq` 若已确认不存在，登记单槽 `(miss_fidx, miss_seq)`。
   *     再次命中时不再开包：
   *       - `seq!=0` miss ⇒ 置 `DAT_003af280=0` 继续走 `_000.raw`（像素缓存命中则直接贴 `_000`
   *         像素并 `DAT_003af280++` —— 与原厂回退到 `_000` 的画面和计数完全一致）；
   *       - `seq==0` miss ⇒ 贴 `menu.raw` 底图块后返回（同原厂 0x15138 分支）。
   *   · 已解压成功的那一帧像素（`w*h*2` 字节，源坐标 `blk[1]=blk[2]=0` —— 由机器码
   *     0x150c8/0x150cc `str r4(=0),[sp,#0x14]/[sp,#0x18]` 证实）缓存在静态内存：
   *     周期重入若实际目标 `(file_idx, want_seq)` 未变，直接从内存贴到 `DAT_003af29c` 并照常
   *     `DAT_003af280 = want_seq + 1` —— **0 次 fopen、0 次 Find、0 次解压**。
   *     像素缓存同时避免 `DAT_003af28c` 的 `menu.raw` 底图在后台重绘时擦掉缩略图。
   */
  static int  s_cache_valid = 0;
  static int  s_cache_fidx = -1;
  static unsigned int s_cache_seq = 0xffffffffu;
  static unsigned char *s_pix = NULL;
  static unsigned int s_pix_cap = 0;
  /* 16 槽直接映射的 (file_idx, seq_mask) 负缓存：记录每个 file_idx 哪些 seq（0..63）已确认不存在。
   * 即使 seq 在 0/1 之间交替（_001 不存在回退到 _000）也互不覆盖，杜绝缓存抖动。 */
  static struct { int fidx; unsigned long long mask; } s_miss_tab[16];
  int cur_fidx = (int)DAT_003af27c;
  unsigned int want_seq = DAT_003af280;
  unsigned int w = DAT_003af6c0, h = DAT_003af6c4;
  unsigned int dst_stride = DAT_003af2a0 * 2u;
  unsigned int dx = DAT_003af6b8, dy = DAT_003af6bc;
  int mi = cur_fidx & 15;
  int open_done = 0;

  if (s_miss_tab[mi].fidx != cur_fidx) { s_miss_tab[mi].fidx = cur_fidx; s_miss_tab[mi].mask = 0; }
#define TH_MISS_IS(f, s)  ((s_miss_tab[mi].fidx == (f)) && (unsigned int)(s) < 64u \
                           && ((s_miss_tab[mi].mask >> (unsigned int)(s)) & 1ULL))

  /* 若已知 want_seq 不存在：与原厂回退一致，非零 seq 回退到 seq=0 */
  if (TH_MISS_IS(cur_fidx, want_seq)) {
    if (want_seq != 0) {
      DAT_003af280 = 0;
      want_seq = 0;
      /* 若回退的 seq=0 本身也不存在，直接走下面的 menu.raw 分支（已命中负缓存，0 IO） */
    }
  }

  /* 目标为 seq=0 且已知不存在 ⇒ 贴 menu.raw 底图块返回（同原厂 0x15138），0 IO */
  if (want_seq == 0 && TH_MISS_IS(cur_fidx, 0)) {
    if (DAT_003af28c != 0 && DAT_003af29c != 0) {
      int r2;
      for (r2 = 0; r2 < (int)h; r2++) {
        int off = (int)(dst_stride * (unsigned int)(r2 + (int)dy));
        memcpy((void *)((int)DAT_003af29c + off + (int)dx * 2),
               (void *)((int)DAT_003af28c + (int)dx * 2 + *DAT_003af28c + off),
               (int)(w << 1));
      }
    }
#ifdef CGM_DIAG_TRACE_INPUT
    { extern void cgm_probe_io(int tag, unsigned a, unsigned b);
      cgm_probe_io('T', 0x0300u | (unsigned)(cur_fidx & 0xffffu), 0u); }
#endif
    return;
  }

  /* 像素缓存命中：直接重贴内存像素（0 文件 IO），并保持原厂 `DAT_003af280++` 计数推进 */
  if (s_cache_valid && s_pix != NULL && s_cache_fidx == cur_fidx
      && s_cache_seq == want_seq && s_pix_cap >= w * h * 2u && DAT_003af29c != 0
      && (int)(w * h) > 0) {
    unsigned int r;
    for (r = 0; r < h; r++) {
      memcpy((void *)((int)DAT_003af29c + dst_stride * (dy + r) + dx * 2),
             s_pix + (w * 2u) * r, w * 2u);
    }
    DAT_003af280 = want_seq + 1u;
#ifdef CGM_DIAG_TRACE_INPUT
    { extern void cgm_probe_io(int tag, unsigned a, unsigned b);
      cgm_probe_io('T', 0x0100u | (unsigned)(cur_fidx & 0xffffu), want_seq); }
#endif
    return;
  }

  puVar4 = auStack_358;
  mui_extract_basepath(puVar4,&file_info_list + DAT_003af27c * 0x404,0x80);
  mui_extract_basename(auStack_2d8,&file_info_list + DAT_003af27c * 0x404,0x80);
  sprintf(acStack_258,"%s/%s/%s.dat",root_path,puVar4,puVar4);
  iVar1 = OpenZipU(acStack_258,0,2);
  open_done = (iVar1 != 0);
  if (iVar1 == 0) {
    RARCH_LOG("open %s fail\n",acStack_258);
  }
  else {
    while( true ) {
      unsigned int qseq = DAT_003af280;
      sprintf(acStack_1d8,"%s_%03d.raw",auStack_2d8,qseq,puVar4);
      puVar4 = (gh_u1 *)&auStack_158;   /* R305：auStack_158 改 ze_t union，需显式取字节址 */
      iVar2 = FindZipItemA(iVar1,acStack_1d8,1,&local_38c,(ZIPENTRY *)&auStack_158);
      if (iVar2 == 0) {
        /* 开包后发现目标项其实在像素缓存里（例如回退路径或先前已缓存该 seq）⇒ 直接贴内存不重解压 */
        if (s_cache_valid && s_pix != NULL && s_cache_fidx == cur_fidx
            && s_cache_seq == qseq && s_pix_cap >= w * h * 2u && DAT_003af29c != 0) {
          unsigned int r;
          CloseZipU(iVar1);
          for (r = 0; r < h; r++)
            memcpy((void *)((int)DAT_003af29c + dst_stride * (dy + r) + dx * 2),
                   s_pix + (w * 2u) * r, w * 2u);
          DAT_003af280 = qseq + 1u;
          return;
        }
        break;
      }
      /* 登记负缓存（不清除同 file_idx 其它 seq 的负缓存位） */
      if (qseq < 64u) s_miss_tab[mi].mask |= (1ULL << qseq);
      if (qseq == 0) {
        if (DAT_003af28c != 0 && DAT_003af29c != 0) {
          int r2;
          for (r2 = 0; r2 < (int)h; r2++) {
            int off = (int)(dst_stride * (unsigned int)(r2 + (int)dy));
            memcpy((void *)((int)DAT_003af29c + off + (int)dx * 2),
                   (void *)((int)DAT_003af28c + (int)dx * 2 + *DAT_003af28c + off),
                   (int)(w << 1));
          }
        }
        CloseZipU(iVar1);
#ifdef CGM_DIAG_TRACE_INPUT
        { extern void cgm_probe_io(int tag, unsigned a, unsigned b);
          cgm_probe_io('T', 0x0200u | (unsigned)(cur_fidx & 0xffffu), 0u); }
#endif
        return;
      }
      DAT_003af280 = 0;   /* 原厂回退：seq 清 0 后同包继续查 _000.raw */
    }
    want_seq = DAT_003af280;   /* 实际命中的 seq（回退后为 0） */
    __ptr = malloc(auStack_158._296_4_);
    if (__ptr == NULL) {
      CloseZipU(iVar1);
      return;
    }
    if (UnzipItem(iVar1,local_38c,__ptr,0,3) != 0) {
      free(__ptr);
      CloseZipU(iVar1);
      return;
    }
    if ((int)(w * h) > 0 && DAT_003af29c != 0) {
      if (s_pix_cap < w * h * 2u) {
        if (s_pix != NULL) free(s_pix);
        s_pix_cap = w * h * 2u;
        s_pix = (unsigned char *)malloc(s_pix_cap);
        if (s_pix == NULL) s_pix_cap = 0;
      }
      if (s_pix != NULL) {
        unsigned int r;
        for (r = 0; r < h; r++)
          memcpy(s_pix + (w * 2u) * r, (unsigned char *)__ptr + (w * 2u) * r, w * 2u);
        s_cache_valid = 1;
        s_cache_fidx = cur_fidx;
        s_cache_seq = want_seq;
      }
    }
    blk[3] = DAT_003af6c0;
    blk[7] = DAT_003af6b8;
    blk[4] = DAT_003af6c4;
    blk[8] = DAT_003af6bc;
    blk[9] = DAT_003af6b8 + DAT_003af6c0;
    blk[5] = DAT_003af6c0 << 1;
    blk[10] = DAT_003af6bc + DAT_003af6c4;
    blk[6] = (int)DAT_003af29c;
    blk[11] = DAT_003af2a0 << 1;
    blk[0] = (int)__ptr;
    blk[1] = 0;   /* 机器码 0x150c8: str r4(=0),[sp,#0x14]（工厂源左=0） */
    blk[2] = 0;   /* 机器码 0x150cc: str r4(=0),[sp,#0x18]（工厂源上=0） */
    mui_blockcopy(&blk[6],&blk[0]);
    free(__ptr);
    DAT_003af280 = DAT_003af280 + 1;
    CloseZipU(iVar1);
  }
#ifdef CGM_DIAG_TRACE_INPUT
  if (open_done) {
    extern void cgm_probe_io(int tag, unsigned a, unsigned b);
    cgm_probe_io('T', 0x0000u | (unsigned)(cur_fidx & 0xffffu), want_seq);
  }
#endif
  (void)open_done;
  return;
}
