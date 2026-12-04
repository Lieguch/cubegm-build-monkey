/* proto.h — 函数原型（反编译签名行） */
#ifndef RK_PROTO_H
#define RK_PROTO_H
#include "ghidra_compat.h"
#include "globals.h"

extern gh_u4 main(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void RARCH_LOG_V(char *, __gnuc_va_list);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void RARCH_LOG(char *param_1, ...);
extern void GetConfig(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern int get_executable_path(char *param_1,char *param_2,size_t param_3);
extern void dispmeninfo(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void outputxy1(gh_byte *param_1);
extern void spi_printf(char *param_1, ...); /* 原厂为变参（AAPCS32 va_start 序言） */
extern gh_u4 * ShareMemCreat(void); /* 对齐 Ghidra 定义 FUN_0000a774 */
extern gh_u4 ShareMemClose(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void xintiao(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void XintiaoThread(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 UpdateROMProc(int param_1,int param_2);
extern void DateToTmuDate(gh_uint param_1);
extern void UpdateROM(char *param_1);
extern void TestUSBJoy(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_longlong GetTick(void); /* 原厂返回 64 位微秒；Ghidra 漏判返回值 */
extern void WaitNMI(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void TestRun(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 TestLibz0(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void TestLibz1(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void * sunxi_gpio_init(void); /* 对齐 Ghidra 定义 FUN_0000ba1c */
extern gh_u4 sunxi_gpio_set_cfgpin(int param_1,int param_2);
extern gh_uint sunxi_gpio_get_cfgpin(gh_uint param_1);
extern gh_u4 sunxi_gpio_output(int, int);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_uint sunxi_gpio_input(gh_uint param_1);
extern void sunxi_gpio_cleanup(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern char * get_from_line(char *param_1,int param_2); /* 对齐 Ghidra 定义 FUN_0000bf9c */
extern gh_u4 GetInputInfo(char *param_1,char *param_2);
extern gh_uint ReadUSBJoy(int param_1);
extern void InitMDJoystick(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void ReadPS2JS(gh_uint param_1,gh_byte *param_2,gh_byte *param_3);
extern void ReadJoystickProc(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void processvblank(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void ReadJoystickThread(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void timer_thread(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void SetBacklight(int param_1);
extern void InitIOSignal(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void OutputIOSignal(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 ReadJoystick(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void osDelay(int param_1);
extern void SPI_WW(gh_uint param_1);
extern gh_uint SPI_RR(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 SPI_Read(gh_u4 param_1);
extern void SPI_Read_BUF(gh_u4 param_1,int param_2,gh_u1 *param_3);
extern void SPI_Write_BUF(gh_u4 param_1,int param_2,gh_u1 *param_3);
extern void SPI_Write(gh_u4 param_1,gh_u4 param_2);
extern void RxMode(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void TxMode(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern int getticks(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void RF_Joystick_timer_isr(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void InitRFJoystick(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void InitJoystick(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 GetDecodeData(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void InitDecode(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void ReInitDecode(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 ScaleDisplayThread(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 run_process_constprop_0(char *param_1);
extern gh_u4 InitDisplay(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 dispFlip(void *param_1,gh_u4 param_2,gh_u4 param_3,gh_u4 param_4);
extern void video_driver_set_rotation(gh_u4 param_1);
extern void video_driver_set_colormode(gh_u4);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void DeinitDisplay(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void InitSound(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void DeinitSound(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
/* ★ R264：原为 K&R 空参 ⇒ 编译器不校验；工厂是 2 实参（r0=缓冲, r1=0x2df）并尾转给 driver.so */
extern void PlaySound(void *param_1,gh_u4 param_2);
extern gh_uint ucrc32(gh_uint param_1,gh_byte *param_2,gh_uint param_3);
extern gh_u4 * OpenZipU(void *param_1,gh_uint param_2,gh_uint param_3); /* 对齐 Ghidra 定义 FUN_00012cd0 */
extern gh_u4 GetZipItemA(int *, int, ZIPENTRY *);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 FindZipItemA(gh_u4 *param_1,char *param_2,gh_uchar param_3,int *param_4,void *param_5);
extern gh_u4 UnzipItem(gh_u4 *param_1,int param_2,void *param_3,gh_uint param_4,gh_uint param_5);
extern gh_u4 CloseZipU(gh_u4 *param_1);
extern void DrawSelectBar(int *param_1);
extern void mui_blockcopy(int *param_1,int *param_2);
extern void UnDrawSelectBar(int *param_1,void *param_2,int param_3);  /* R268：r2 是指针（定义已同步） */
extern void mui_DispBlock(void *, int, void *, int);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_UnDispBlock(void *, int, int *, int);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_Undisplay(int param_1,int param_2,int param_3,int param_4);
extern void mui_extract_basepath(char *param_1,char *param_2,int param_3);
extern void mui_extract_basename(char *param_1,char *param_2,int param_3);
extern void mui_DisplayThumbnail(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern long buttontoi(char *param_1);
extern int code_convert_constprop_22(gh_u4 in, gh_u4 in_len, void *out, size_t out_len); /* 4 参：第 4 参=输出缓冲长度（工厂 r3=0x100/0x80/0x80，R245 定案） */
extern gh_byte *strupr(gh_byte *);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 FilePreEmu(char *param_1); /* 工厂汇编铁证：SeletEmuCore/mui_run_game 均 mov rN,r0 后未覆盖 r0 ⇒ 1 参 */
extern gh_u1 * GetWorkPath(void); /* 对齐 Ghidra 定义 FUN_000171dc */
extern void mui_LoadSetting(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 mui_LoadUIResource(gh_u4 **param_1,char *param_2);
extern void shoucang(char *param_1);
extern gh_u4 IsShoucang(char *param_1);
extern int mui_do_file_list(int param_1,gh_byte *param_2);
extern int mui_type_file_list(int param_1,gh_byte *param_2);
extern int mui_search_file_list(int param_1,int param_2);
extern int GetTicks(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_DisplayThumbnailThread(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_WaitNMI(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
/* ★★ 2026-09-17：K&R 空参声明 -> 真原型。
 * 事故链（机器码级已核对）：
 *   原厂源码此处也是 3 参（Ghidra 渲染同为 3 参），但原厂用 GCC 6.2.0，
 *   构造 `r2=0` 时顺带 `mov r3,#0` ⇒ r3 **恰好为 0**，而函数体是
 *   `if (lineGap) *lineGap = ttSHORT(...)` ⇒ 条件不成立、不写。
 *   我们用 clang(zig) 直接 `mov r2,#0`，**r3 保持任意值** ⇒ 一旦非 0 就按指针写
 *   ⇒ 野写（`strne r0,[r3]`）。
 *   ⇒ 这不是"漏参"，而是**依赖寄存器副产物的脆弱性**：1:1 替代必须把它**显式化**。
 *   改为真原型后，调用点少传会直接在严格编译门禁报错。 */
extern void stbtt_GetFontVMetrics(void *info, int *ascent, int *descent, int *lineGap);
/* ★★ 2026-09-18（第 47 轮）：stb_truetype 原型**按上游真签名**补齐/改正。
 * 事故（机器码级已核对；工厂对照 golden/factory.rkgame.bin @0x1bc30 / @0x1bd20）：
 *   `stbtt_GetCodepointBitmapBoxSubpixel` / `stbtt_MakeCodepointBitmapSubpixel` /
 *   `stbtt_GetCodepointHMetrics` **没有原型** ⇒ C 的**隐式声明** ⇒ 调用点按**默认实参提升**传参：
 *     · `float` 实参被提升为 **double**（我们机器码可见 `vcvt.f64.f32`）⇒ 落进 d0/d1/d2；
 *     · 真函数按 `s0..s3` 读 float ⇒ **全部错位**；
 *     · 指针实参 `font` 被排到第 5 位 ⇒ **`r0` 从未被设置** ⇒ 被调者入口 r0 = 0；
 *     · 于是 `stbtt_FindGlyphIndex` 的 `ldr r4,[r0,#4]`（= `info->data`）
 *       **故障地址恰为 0x4**，pc = `stbtt_FindGlyphIndex+0x8`，
 *       lr = `stbtt_GetCodepointBitmapBoxSubpixel+0x2C` —— 与崩溃现场逐位吻合。
 *   旧声明 `stbtt_ScaleForPixelHeight(float, void *)` 还把**参数顺序**写反了
 *   （真签名 `(const stbtt_fontinfo *info, float height)`）。本例因"一浮点一指针"寄存器位置互补
 *   而侥幸无害，但同类声明一旦有两个同类型参数就会致命 ⇒ 一律按上游改。
 * 铁律：**调用点缺原型 = ABI 级错位，不是"一个警告而已"**。 */
extern float stbtt_ScaleForPixelHeight(void *info, float height);
extern void  stbtt_GetCodepointHMetrics(void *info, int codepoint, int *advanceWidth, int *leftSideBearing);
extern void  stbtt_GetCodepointBitmapBoxSubpixel(void *font, int codepoint, float scale_x, float scale_y,
            float shift_x, float shift_y, int *ix0, int *iy0, int *ix1, int *iy1);
extern void  stbtt_MakeCodepointBitmapSubpixel(void *info, unsigned char *output, int out_w, int out_h,
            int out_stride, float scale_x, float scale_y, float shift_x, float shift_y, int codepoint);
extern int mui_outputxy_length_isra_19(int param_1,int param_2,gh_byte *param_3);
extern int mui_outputxy_t(gh_u1 *param_1,int param_2,int param_3,int param_4,gh_uint param_5,gh_byte *param_6);
extern void mui_DisplayGameSum(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_DisplayLine_t(int param_1,int param_2,int param_3);
extern void mui_DisplayInputBuffer(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 stbtt_InitFont(void *param_1,void *param_2,gh_u4 param_3); /* font[124] 与 fontbuffer 均为缓冲指针 */
extern void mui_InitFont(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
/* ★ 2026-09-30 修（§0.45）：原注释"K&R：strtrim 内以 0 参尾调用"是**误读**。
   工厂 `strtrim` = `push{lr}; bl strtriml; pop{lr}; b strtrimr`，r0 全程透传 ⇒ 三者同参。 */
extern char * strtrimr(char *param_1);
extern gh_byte * strtriml(gh_byte *param_1);
extern char * strtrim(char *param_1);
extern char * get_item_from_line(char *param_1,char *param_2);
extern int get_items_from_file(char *param_1,char *param_2);
extern int get_items_from_zipfile(char *param_1,char *param_2); /* param_1 用于 %s；param_2 参与指针算术并传 get_item_from_line */
extern char * get_value_from_items(char *param_1,char *param_2,char *param_3,int param_4); /* 对齐 Ghidra 定义 FUN_0001f514 */
extern void mui_LoadConfig(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 gameType(void); /* 原厂返回位索引 uVar1；Ghidra 漏判返回值 */
extern void LoadMenuLog(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void SaveMenuLog(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_uint mui_ReadJoystick(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern int dir_serial_list(int, char *);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void outputblankxy(int, int, int, int);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void DisplayLine_list(gh_u4 param_1,int param_2,int param_3);
extern void DisplayPage_list(int param_1,gh_u4 param_2,int param_3);
extern char * myStrrstr(char *param_1,char *param_2); /* 对齐 Ghidra 定义 FUN_0002197c */
extern void EmuCore_Blank(int, int, int, int);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void EmuCore_Line(int param_1,int param_2,int param_3);
extern void EmuCore_list(int param_1,gh_u4 param_2,int param_3);
extern int SeletEmuCore(gh_byte *param_1); /* 调用点传 char[256]；体内作 mui_outputxy_t 的 gh_byte* 实参 */
extern gh_u4 GetFileCore(char *param_1);
extern gh_u4 ui_GetVolume(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void SoundClose(int param_1, ...);  /* R284：原 K&R → 变参原型。工厂调用点 1 参/2 参并存（语料：ui_deinit/filelist_run_game/mui_run_game 均 1 参，Mp3DecodeLoop 2 参）⇒ 非变参无法同时兼容；.text 实测与非变参一致（zig cc -Os ARM32 对拍） */
extern void ui_deinit(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void SoundPlay(int param_1,int *param_2);
extern gh_u4 filelist_run_game(char *param_1);
extern gh_u4 mui_run_game(char *param_1);
extern void mui_menu(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_type(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_search(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 Mp3DecodeLoop(int);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void AudioProcess(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_SoundplayThread(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void LoadDefaultState(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void SaveDefaultState(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void InitKeyMapping0fEmuType(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void SaveKeyMappingConfigFile(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void blockadaptive(int *param_1,int *param_2);
extern void popwindows(gh_u4 *param_1);
extern void popoffwindows(gh_u4 *param_1);
extern void mui_recent(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_shoucang(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void blockcopy(int *param_1,int *param_2);
extern void draw_state_select(int param_1,int param_2,int param_3);
extern void progress(double dProgress,char *pszText);  /* R342：第 1 参是 double(d0) 非 char*；bAbs(r1) 工厂未用 */
extern void spi_memcpy(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void InitScr(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 GetJoystickConfig(void *param_1,gh_u4 param_2,gh_u4 param_3,gh_u4 param_4);
extern void JoystickTest(int);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void mui_setting(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void main_Menu(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 mui_joystick_setting(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 mui_video_setting(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 mui_load_state(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 mui_save_state(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 mui_game_exit(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 PauseMenu(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void joystick_poll(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 PlayFrame(gh_u4 param_1,gh_u4 param_2);
extern gh_u4 gpsp_unzip(gh_u4 param_1,char *param_2); /* 体内 RARCH_LOG %s 使用 param_2 */
extern void log_dummy(gh_uint param_1, char *param_2, ...);
extern gh_bool joystick_input(gh_uint param_1,gh_u4 param_2,gh_u4 param_3,int param_4);
extern gh_u4 environment(int param_1,gh_uint *param_2);
extern void UIDebug(void *param_1,int param_2,gh_u4 param_3,gh_uint param_4);
extern void DrawFrame(gh_u2 *param_1,int param_2,int param_3,int param_4);
extern void rgb8888_to_rgb565(gh_ushort *param_1,int param_2,int param_3);
extern int GetCoreIndex(char *param_1);
extern char * GetFilenameExt(char *param_1); /* 工厂汇编铁证：4 处调用均 mov r0,... 后 bl ⇒ 恒 1 参 */
extern void extract_basepath(char *param_1,char *param_2,int param_3);
extern void init_user_joy_key_mask(void *param_1,gh_u4 param_2);
extern void TurboKeyProcess(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 run_process(char *param_1,gh_code *param_2);
extern void RetroInitSound(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_bool Load_Proc1(char *param_1);
extern void Load_Proc2(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 Snes_Load(char *param_1,int param_2);
extern gh_u4 TGB_Load(char *param_1,int param_2);
extern gh_u4 prosystem_Load(char *param_1,int param_2);
extern gh_u4 stella_Load(char *param_1,int param_2);
extern gh_u4 PCSX_Load(char *param_1);
extern gh_u4 FBA_Load(char *param_1, ...);  /* R284：原 K&R → 变参原型。工厂 run_game.c:35 传 1 参、:50 传 2 参（Filetype）⇒ 变参兼容 */
extern gh_u4 Core_Load(char *param_1,char *param_2); /* 体内 sprintf("%s/cores/%s",...,param_2) → char* */
extern gh_u4 Gpsp_Load(char *param_1,int param_2);
extern gh_u4 run_game(char *param_1, ...);  /* R284：原 K&R → 变参原型。工厂 mui_run_game.c:242 传 2 参（acStack_52c,0）⇒ 变参兼容 */
extern void autorun(char *param_1,char *param_2);
extern gh_u4 NES_Load(char *param_1,int param_2);
extern gh_u4 GBC_Load(char *param_1,int param_2);
extern gh_u4 VRT_Load(char *param_1,int param_2);
extern gh_u4 Pico_Load(char *param_1,int param_2);
extern gh_u4 retro_save_state(char *param_1);
extern gh_u4 retro_load_state(char *param_1);
/* 2026-09-18（第 47 轮）K&R -> 真原型：上游 src/upstream/mp3/pub/mp3dec.h 为
 *   `void MP3FreeDecoder(HMP3Decoder hMP3Decoder)`。空参声明在 C 里是"参数不可知"，
 *   会让"参数个数/类型"完全不受检查；本函数无 float 参数，故今天侥幸无害，
 *   但同类漏声明一旦涉及 float 就是 ABI 级错位（见同轮 stbtt_* 那组）。
 * 门禁：tools/scan_proto_vs_upstream.py（对拍上游真签名）。 */
extern void MP3FreeDecoder(void *hMP3Decoder);
extern int MP3FindSyncWord(gh_byte *param_1,int param_2);
extern void MP3GetLastFrameInfo(int param_1,gh_u4 *param_2);
extern gh_u4 MP3GetNextFrameInfo(int param_1,gh_u4 *param_2,gh_u4 param_3); /* param_2 透传 MP3GetLastFrameInfo(gh_u4*) */
extern gh_u4 MP3Decode(int param_1,int *param_2,int *param_3,int param_4,int param_5);
extern void Convert_Stereo(gh_u2 *param_1);
extern void Convert_Mono(gh_u2 *param_1);
extern gh_u4 xmp3_UnpackFrameHeader(int *param_1,char *param_2);
extern void ClearBuffer(gh_u1 *param_1,int param_2);
extern gh_u4 mxmlElementGetAttr(gh_u4 param_1,char *param_2);
extern void mxmlElementSetAttr(gh_u4 param_1,char *param_2,gh_u4 param_3); /* node 以整型句柄传递；name/value 为字符串 */
/* ★★ 2026-09-17 修正（真实缺陷，非风格问题）：这三个原来是 K&R 空参声明，
 *   ⇒ 调用点漏参**编译器不报错**，而 ARM 上被漏掉的那一/两个参数是**寄存器里的垃圾**
 *   ⇒ 表现为"同一二进制在不同场景下崩或不崩"的幽灵故障。
 *   实测：`mxmlLoadFile(0,fp)` 漏了第 3 个参数 `cb`（类型推断回调），
 *   `mxml_load_data` 里 `if (cb && parent) type = (*cb)(parent);` 之后仍会在别处
 *   `(*cb)`… 实际崩在 mxml 内部的间接调用（`blx r10`，r10=垃圾）：
 *   lr = mxml_load_data+0xdbc，pc = 0x3a / 0x00（随场景漂移）。
 *   工厂侧机器码为证（每处都是）：`mov r2,#0`（cb=NULL）→ `mov r1,fp` → `mov r0,#0`（top=NULL）→ `bl mxmlLoadFile`
 *   ⇒ 正确形态是 **3 参**：`mxmlLoadFile(NULL, fp, NULL)`；
 *     `mxmlSaveFile(node, fp, cb)` 亦为 3 参；`mxmlDelete(node)` 为 1 参。
 *   改成真原型后，任何漏参都会在**严格编译门禁**阶段直接报错。 */
extern gh_u4 mxmlLoadFile(gh_u4 top, void *fp, gh_u4 cb);
extern int mxmlSaveFile(gh_u4 node, void *fp, gh_u4 cb);
extern void mxmlDelete(gh_u4 node);
extern int mxmlFindElement(int param_1,int param_2,char *param_3,int param_4,char *param_5,int param_6);
extern gh_uint sfc_request(gh_uint *param_1,gh_uint param_2,gh_uint *param_3,gh_uint param_4);
extern int snor_wait_busy(int param_1);
extern void snor_write_en(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 spi_write(gh_u4, gh_u4, gh_u4);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 erase_sector(gh_u4);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 spi_read(gh_u4, void *, gh_u4);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void sflash_write_security_data(void *param_1,gh_u4 param_2);
extern void sflash_erase_security_data(gh_u4 param_1);
extern void sflash_read_security_data(void *param_1,gh_u4 param_2);
extern gh_u4 spi_driver_init(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 sfc_uninit(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_u4 sfc_init(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern gh_uint utf7_reset(int param_1,char *param_2,gh_uint param_3);
extern gh_bool normal_flushwc(int param_1,int *param_2);
extern gh_u4 hz_reset(int param_1,gh_u1 *param_2,gh_uint param_3);
extern void uc_to_mb_write_replacement(void *param_1,gh_uint param_2,int *param_3);
extern void wc_to_mb_write_replacement(void *param_1,gh_uint param_2,int *param_3);
extern gh_u4 libiconv_open(gh_byte *param_1,gh_byte *param_2);
extern gh_u4 libiconv_close(void *param_1);
extern int compare_by_index(int param_1,int param_2);
extern int compare_by_name(gh_u4 *param_1,gh_u4 *param_2);
extern char locale_charset(void);
extern gh_uint __aeabi_uidiv(gh_uint param_1,gh_uint param_2);
extern gh_uint __aeabi_idiv(gh_uint param_1,gh_uint param_2);
extern void __libc_csu_init(int, char **, char **);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */
extern void __libc_csu_fini(void);  /* R267：原 K&R 空参 → 精确原型（形参取自定义；编译器从此校验实参个数） */

/* ---- XUnzip(C++ XZip/TUnzip) → C 接口（mangled 符号 1:1，见 01-static/symtab）----
 * 原厂 XUnzip.cpp 为 C++ 类静态方法，Ghidra 渲染 TUnzip::X(...) 在 C 中非法。
 * 转写：TUnzip 实例指针作首参（this），其余参数与原厂签名逐项对齐。 */
extern gh_u4 _ZN6TUnzip4OpenEPvjj(TUnzip*, void*, gh_uint, gh_uint); /* TUnzip::Open(void*,uint,DWORD) */
extern gh_u4 _ZN6TUnzip3GetEiP8ZIPENTRY(TUnzip*, int, ZIPENTRY*);   /* TUnzip::Get(int,ZIPENTRY*) */
extern gh_u4 _ZN6TUnzip4FindEPKchPiP8ZIPENTRY(TUnzip*, char*, gh_uchar, int*, ZIPENTRY*); /* TUnzip::Find（ic=uchar，工厂指纹） */
extern gh_u4 _ZN6TUnzip5UnzipEiPvjj(TUnzip*, int, void*, gh_uint, gh_uint); /* TUnzip::Unzip */
extern gh_u4 _ZN6TUnzip5CloseEv(TUnzip*);                            /* TUnzip::Close */
/* C++ operator new/delete（libstdc++ 符号，NEEDED libstdc++） */
extern void * _Znwj(unsigned int size);  /* operator new(uint)：libstdc++ 供应 */
extern void   _ZdlPv(void *p);           /* operator delete(void*) */

#endif

/* ==== P3 链接期依赖：上游库 / libc 被调函数（原以隐式声明调用，现显式声明真实原型）==== */
extern int __isoc99_sscanf(char *param_1,char *param_2,...); /* glibc C99 sscanf */
extern gh_u4 libiconv(gh_u4 param_1,void *param_2,void *param_3,void *param_4,void *param_5); /* iconv 主函数；第1参为 libiconv_open 返回的句柄(32位) */
extern int compress(void *param_1,gh_u4 *param_2,void *param_3,gh_u4 param_4); /* zlib: (dest,destLen,src,srcLen) */
extern int uncompress(void *param_1,gh_u4 *param_2,void *param_3,gh_u4 param_4); /* zlib */
extern void * MP3InitDecoder(void); /* Helix: 返回解码器句柄 */
extern int shmget(gh_u4 param_1,gh_u4 param_2,gh_u4 param_3); /* SysV IPC */
extern int shmdt(void *param_1); /* SysV IPC */
/* ★ 2026-09-18（第 47 轮）补齐：原来只声明了 shmget/shmdt、**漏了 shmat**，
 *   调用点 `(gh_u4 *)shmat(shmid,(void*)0,0)` 走隐式声明 ⇒ 返回类型被假定为 int。
 *   本例因 ARM32 上 int/pointer 同为 32 位而侥幸无害，但同类漏声明一旦涉及 float 或 64 位
 *   返回值就是 ABI 级错误（见同轮 stbtt_* 那组）。门禁：tools/scan_implicit_decl.py。 */
extern void *shmat(int shmid, const void *shmaddr, int shmflg); /* SysV IPC */
extern int reboot(gh_u4 param_1); /* 不返回 */
