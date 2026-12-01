/* 自动生成 R336：工厂 zip 区字节镜像（tools/mk_fimg_zip.py）——请勿手改 */
/* 区外 bl 已改写为符号引用（重定位由链接器解析到重建/libc）；
 * 区内函数保持工厂原样；绝对数据引用由 .fimg_* VMA 复刻保证 */

	.section .fimg_zip,"ax",%progbits
	.globl __fzip_base
	.type __fzip_base, %function
__fzip_base:
	.incbin "src/data/zipimg/z0.bin"  @ 区内 +0x0
	bl _Znwj  @ 原工厂 bl @0x10a34
	.incbin "src/data/zipimg/z1.bin"  @ 区内 +0x3c
	bl fopen  @ 原工厂 bl @0x10a78
	.incbin "src/data/zipimg/z2.bin"  @ 区内 +0x80
	bl _Znwj  @ 原工厂 bl @0x10a94
	.incbin "src/data/zipimg/z3.bin"  @ 区内 +0x9c
	bl fseek  @ 原工厂 bl @0x10ac4
	.incbin "src/data/zipimg/z4.bin"  @ 区内 +0xcc
	bl _ZdlPv  @ 原工厂 bl @0x10aec
	.incbin "src/data/zipimg/z5.bin"  @ 区内 +0xf4
	bl fclose  @ 原工厂 bl @0x10afc
	.incbin "src/data/zipimg/z6.bin"  @ 区内 +0x104
	bl ftell  @ 原工厂 bl @0x10b64
	.incbin "src/data/zipimg/z7.bin"  @ 区内 +0x16c
	bl fseek  @ 原工厂 bl @0x10bec
	.incbin "src/data/zipimg/z8.bin"  @ 区内 +0x1f4
	bl fseek  @ 原工厂 bl @0x10c04
	.incbin "src/data/zipimg/z9.bin"  @ 区内 +0x20c
	bl memcpy  @ 原工厂 bl @0x10c80
	.incbin "src/data/zipimg/z10.bin"  @ 区内 +0x288
	bl __udivsi3  @ 原工厂 bl @0x10c98
	.incbin "src/data/zipimg/z11.bin"  @ 区内 +0x2a0
	bl spi_memcpy  @ 原工厂 bl @0x10ca0
	.incbin "src/data/zipimg/z12.bin"  @ 区内 +0x2a8
	bl fread  @ 原工厂 bl @0x10cac
	.incbin "src/data/zipimg/z13.bin"  @ 区内 +0x2b4
	bl malloc  @ 原工厂 bl @0x10f08
	.incbin "src/data/zipimg/z14.bin"  @ 区内 +0x510
	bl free  @ 原工厂 bl @0x10ffc
	.incbin "src/data/zipimg/z15.bin"  @ 区内 +0x604
	bl malloc  @ 原工厂 bl @0x1100c
	.incbin "src/data/zipimg/z16.bin"  @ 区内 +0x614
	bl memcpy  @ 原工厂 bl @0x11384
	.incbin "src/data/zipimg/z17.bin"  @ 区内 +0x98c
	bl malloc  @ 原工厂 bl @0x11838
	.incbin "src/data/zipimg/z18.bin"  @ 区内 +0xe40
	bl memcpy  @ 原工厂 bl @0x11848
	.incbin "src/data/zipimg/z19.bin"  @ 区内 +0xe50
	bl strlen  @ 原工厂 bl @0x11928
	.incbin "src/data/zipimg/z20.bin"  @ 区内 +0xf30
	bl memcpy  @ 原工厂 bl @0x11944
	.incbin "src/data/zipimg/z21.bin"  @ 区内 +0xf4c
	bl ucrc32  @ 原工厂 bl @0x11e04
	.incbin "src/data/zipimg/z22.bin"  @ 区内 +0x140c
	bl _Z7inflateP10z_stream_si  @ 原工厂 bl @0x11e80
	.incbin "src/data/zipimg/z23.bin"  @ 区内 +0x1488
	bl ucrc32  @ 原工厂 bl @0x11ea0
	.incbin "src/data/zipimg/z24.bin"  @ 区内 +0x14a8
	bl free  @ 原工厂 bl @0x1201c
	.incbin "src/data/zipimg/z25.bin"  @ 区内 +0x1624
	bl free  @ 原工厂 bl @0x12038
	.incbin "src/data/zipimg/z26.bin"  @ 区内 +0x1640
	bl _Z10inflateEndP10z_stream_s  @ 原工厂 bl @0x12068
	.incbin "src/data/zipimg/z27.bin"  @ 区内 +0x1670
	bl free  @ 原工厂 bl @0x120a0
	.incbin "src/data/zipimg/z28.bin"  @ 区内 +0x16a8
	bl malloc  @ 原工厂 bl @0x12100
	.incbin "src/data/zipimg/z29.bin"  @ 区内 +0x1708
	bl malloc  @ 原工厂 bl @0x12110
	.incbin "src/data/zipimg/z30.bin"  @ 区内 +0x1718
	bl _Z12inflateInit2P10z_stream_s  @ 原工厂 bl @0x121b4
	.incbin "src/data/zipimg/z31.bin"  @ 区内 +0x17bc
	bl free  @ 原工厂 bl @0x121e8
	.incbin "src/data/zipimg/z32.bin"  @ 区内 +0x17f0
	bl _Znaj  @ 原工厂 bl @0x12394
	.incbin "src/data/zipimg/z33.bin"  @ 区内 +0x199c
	bl _ZdaPv  @ 原工厂 bl @0x123c4
	.incbin "src/data/zipimg/z34.bin"  @ 区内 +0x19cc
	bl strcpy  @ 原工厂 bl @0x123e4
	.incbin "src/data/zipimg/z35.bin"  @ 区内 +0x19ec
	bl strcmp  @ 原工厂 bl @0x12510
	.incbin "src/data/zipimg/z36.bin"  @ 区内 +0x1b18
	bl _ZdaPv  @ 原工厂 bl @0x1256c
	.incbin "src/data/zipimg/z37.bin"  @ 区内 +0x1b74
	bl memcpy  @ 原工厂 bl @0x1257c
	.incbin "src/data/zipimg/z38.bin"  @ 区内 +0x1b84
	bl memcpy  @ 原工厂 bl @0x126e8
	.incbin "src/data/zipimg/z39.bin"  @ 区内 +0x1cf0
	bl fopen  @ 原工厂 bl @0x12798
	.incbin "src/data/zipimg/z40.bin"  @ 区内 +0x1da0
	bl fwrite  @ 原工厂 bl @0x127b8
	.incbin "src/data/zipimg/z41.bin"  @ 区内 +0x1dc0
	bl fclose  @ 原工厂 bl @0x127f0
	.incbin "src/data/zipimg/z42.bin"  @ 区内 +0x1df8
	bl fclose  @ 原工厂 bl @0x128bc
	.incbin "src/data/zipimg/z43.bin"  @ 区内 +0x1ec4
	bl memset  @ 原工厂 bl @0x12928
	.incbin "src/data/zipimg/z44.bin"  @ 区内 +0x1f30
	bl strncpy  @ 原工厂 bl @0x12b7c
	.incbin "src/data/zipimg/z45.bin"  @ 区内 +0x2184
	bl _Znwj  @ 原工厂 bl @0x12ce4
	.incbin "src/data/zipimg/z46.bin"  @ 区内 +0x22ec
	bl _Znwj  @ 原工厂 bl @0x12d2c
	.incbin "src/data/zipimg/z47.bin"  @ 区内 +0x2334
	bl _ZdlPv  @ 原工厂 bl @0x12d44
	.incbin "src/data/zipimg/z48.bin"  @ 区内 +0x234c
	bl strcpy  @ 原工厂 bl @0x12eac
	.incbin "src/data/zipimg/z49.bin"  @ 区内 +0x24b4
	bl strcpy  @ 原工厂 bl @0x13030
	.incbin "src/data/zipimg/z50.bin"  @ 区内 +0x2638
	bl _ZdlPv  @ 原工厂 bl @0x13134
	.incbin "src/data/zipimg/z51.bin"  @ 区内 +0x273c
	bl _ZdlPv  @ 原工厂 bl @0x1313c
	.incbin "src/data/zipimg/z52.bin"  @ 区内 +0x2744
	.size __fzip_base, 10096

	.globl CloseZipU
	.set CloseZipU, __fzip_base + 9928
	.globl FindZipItemA
	.set FindZipItemA, __fzip_base + 9408
	.globl GetZipItemA
	.set GetZipItemA, __fzip_base + 9052
	.globl OpenZipU
	.set OpenZipU, __fzip_base + 8916
	.globl UnzipItem
	.set UnzipItem, __fzip_base + 9796
	.globl _Z11GetZipItemWP6HZIP__iP9ZIPENTRYW
	.set _Z11GetZipItemWP6HZIP__iP9ZIPENTRYW, __fzip_base + 9164
	.globl _Z12FindZipItemWP6HZIP__PKchPiP9ZIPENTRYW
	.set _Z12FindZipItemWP6HZIP__PKchPiP9ZIPENTRYW, __fzip_base + 9540
	.globl _Z12IsZipHandleUP6HZIP__
	.set _Z12IsZipHandleUP6HZIP__, __fzip_base + 10068
	.globl _Z13unzLocateFileP5unz_sPKci
	.set _Z13unzLocateFileP5unz_sPKci, __fzip_base + 3856
	.globl _Z14timet2filetimel
	.set _Z14timet2filetimel, __fzip_base + 6280
	.globl _Z15unzGoToNextFileP5unz_s
	.set _Z15unzGoToNextFileP5unz_s, __fzip_base + 3692
	.globl _Z15unzOpenInternalP6LUFILE
	.set _Z15unzOpenInternalP6LUFILE, __fzip_base + 3216
	.globl _Z16unzGetGlobalInfoP5unz_sP17unz_global_info_s
	.set _Z16unzGetGlobalInfoP5unz_sP17unz_global_info_s, __fzip_base + 1656
	.globl _Z16unzGoToFirstFileP5unz_s
	.set _Z16unzGoToFirstFileP5unz_s, __fzip_base + 3120
	.globl _Z16unzlocal_getByteP6LUFILEPi
	.set _Z16unzlocal_getByteP6LUFILEPi, __fzip_base + 716
	.globl _Z16unzlocal_getLongP6LUFILEPm
	.set _Z16unzlocal_getLongP6LUFILEPm, __fzip_base + 904
	.globl _Z17FormatZipMessageUjPcj
	.set _Z17FormatZipMessageUjPcj, __fzip_base + 8180
	.globl _Z17unzlocal_getShortP6LUFILEPm
	.set _Z17unzlocal_getShortP6LUFILEPm, __fzip_base + 808
	.globl _Z18unzOpenCurrentFileP5unz_s
	.set _Z18unzOpenCurrentFileP5unz_s, __fzip_base + 5816
	.globl _Z18unzReadCurrentFileP5unz_sPvj
	.set _Z18unzReadCurrentFileP5unz_sPvj, __fzip_base + 4828
	.globl _Z19unzCloseCurrentFileP5unz_s
	.set _Z19unzCloseCurrentFileP5unz_s, __fzip_base + 5612
	.globl _Z19unzGetGlobalCommentP5unz_sPcm
	.set _Z19unzGetGlobalCommentP5unz_sPcm, __fzip_base + 6132
	.globl _Z21unzGetCurrentFileInfoP5unz_sP15unz_file_info_sPcmPvmS3_m
	.set _Z21unzGetCurrentFileInfoP5unz_sP15unz_file_info_sPcmPvmS3_m, __fzip_base + 3056
	.globl _Z21unzGetLocalExtrafieldP5unz_sPvj
	.set _Z21unzGetLocalExtrafieldP5unz_sPvj, __fzip_base + 5448
	.globl _Z24unzStringFileNameComparePKcS0_i
	.set _Z24unzStringFileNameComparePKcS0_i, __fzip_base + 1188
	.globl _Z25unzlocal_DosDateToTmuDatemP8tm_unz_s
	.set _Z25unzlocal_DosDateToTmuDatemP8tm_unz_s, __fzip_base + 1688
	.globl _Z25unzlocal_SearchCentralDirP6LUFILE
	.set _Z25unzlocal_SearchCentralDirP6LUFILE, __fzip_base + 1204
	.globl _Z30strcmpcasenosensitive_internalPKcS0_
	.set _Z30strcmpcasenosensitive_internalPKcS0_, __fzip_base + 1060
	.globl _Z35unzlocal_GetCurrentFileInfoInternalP5unz_sP15unz_file_info_sP24unz_file_info_internal_sPcmPvmS5_m
	.set _Z35unzlocal_GetCurrentFileInfoInternalP5unz_sP15unz_file_info_sP24unz_file_info_internal_sPcmPvmS5_m, __fzip_base + 1752
	.globl _Z40unzlocal_CheckCurrentFileCoherencyHeaderP5unz_sPjPmS1_
	.set _Z40unzlocal_CheckCurrentFileCoherencyHeaderP5unz_sPjPmS1_, __fzip_base + 4096
	.globl _Z6unzeofP5unz_s
	.set _Z6unzeofP5unz_s, __fzip_base + 5404
	.globl _Z7lufopenPvjjPj
	.set _Z7lufopenPvjjPj, __fzip_base + 0
	.globl _Z7lufreadPvjjP6LUFILE
	.set _Z7lufreadPvjjP6LUFILE, __fzip_base + 548
	.globl _Z7lufseekP6LUFILEli
	.set _Z7lufseekP6LUFILEli, __fzip_base + 376
	.globl _Z7luftellP6LUFILE
	.set _Z7luftellP6LUFILE, __fzip_base + 308
	.globl _Z7unztellP5unz_s
	.set _Z7unztellP5unz_s, __fzip_base + 5368
	.globl _Z8lufcloseP6LUFILE
	.set _Z8lufcloseP6LUFILE, __fzip_base + 212
	.globl _Z8luferrorP6LUFILE
	.set _Z8luferrorP6LUFILE, __fzip_base + 272
	.globl _Z8unzCloseP5unz_s
	.set _Z8unzCloseP5unz_s, __fzip_base + 5756
	.globl _ZN6TUnzip3GetEiP8ZIPENTRY
	.set _ZN6TUnzip3GetEiP8ZIPENTRY, __fzip_base + 7264
	.globl _ZN6TUnzip3GetEiP8ZIPENTRY.part.5
	.set _ZN6TUnzip3GetEiP8ZIPENTRY.part.5, __fzip_base + 6292
	.globl _ZN6TUnzip4FindEPKchPiP8ZIPENTRY
	.set _ZN6TUnzip4FindEPKchPiP8ZIPENTRY, __fzip_base + 7904
	.globl _ZN6TUnzip4OpenEPvjj
	.set _ZN6TUnzip4OpenEPvjj, __fzip_base + 7180
	.globl _ZN6TUnzip5CloseEv
	.set _ZN6TUnzip5CloseEv, __fzip_base + 8112
	.globl _ZN6TUnzip5UnzipEiPvjj
	.set _ZN6TUnzip5UnzipEiPvjj, __fzip_base + 8084
	.globl _ZN6TUnzip5UnzipEiPvjj.part.7
	.set _ZN6TUnzip5UnzipEiPvjj.part.7, __fzip_base + 7416
