#!/usr/bin/env python3
"""生成 R587 中央目录缓存单测夹具（标准 PK 与 WQW 容器各一份）。

WQW 容器参数全部取自 trace 62 实测 `key2[0..27]`：
  key2[0..3]   = 50 4b 05 06  ("PK\\x05\\x06" 标准 EoCD)
  key2[4..7]   = 57 51 57 01  ("WQW\\x01" 厂商 EoCD)
  key2[8..11]  = 50 4b 01 02  ("PK\\x01\\x02" 标准 CD magic)
  key2[12..15] = 57 51 57 02  ("WQW\\x02" 厂商 CD magic)
  key2[16..19] = 50 4b 03 04  ("PK\\x03\\x04" 标准 LFH magic)
  key2[20..23] = 57 51 57 03  ("WQW\\x03" 厂商 LFH magic)
  key2[24]     = e5           (文件名 XOR 密钥)
"""
import struct
import sys
import zipfile
import zlib


def convert_pk_to_wqw(data: bytes) -> bytes:
    out = bytearray(data)
    n = len(out)
    i = 0
    while i + 4 <= n:
        sig = struct.unpack_from("<I", out, i)[0]
        if sig == 0x04034B50:  # LFH PK\x03\x04 -> WQW\x03
            fnlen, exlen = struct.unpack_from("<HH", out, i + 26)
            for k in range(i + 30, i + 30 + fnlen):
                out[k] ^= 0xE5
            struct.pack_into("<I", out, i, 0x03575157)
            exstart = i + 30 + fnlen
            i = exstart + exlen + struct.unpack_from("<I", out, i + 18)[0]
            continue
        if sig == 0x02014B50:  # CD PK\x01\x02 -> WQW\x02
            fnlen, exlen, cmlen = struct.unpack_from("<HHH", out, i + 28)
            for k in range(i + 46, i + 46 + fnlen):
                out[k] ^= 0xE5
            struct.pack_into("<I", out, i, 0x02575157)
            i += 46 + fnlen + exlen + cmlen
            continue
        if sig == 0x06054B50:  # EoCD PK\x05\x06 -> WQW\x01
            struct.pack_into("<I", out, i, 0x01575157)
            break
        i += 1
    return bytes(out)


def main():
    outdir = sys.argv[1]
    entries = []
    # 3906 项：模拟 `.dat` 缩略图包（其中 _001.raw 只放少量，模拟 62 号大多数 _001 不存在）
    for idx in range(3906):
        name = "Game_%04d_000.raw" % idx
        payload = ("PIXEL_" * 64 + str(idx)).encode() + bytes([idx & 0xff]) * (idx % 97)
        entries.append((name, payload))
        if idx < 50:
            entries.append(("Game_%04d_001.raw" % idx, b"ALT" + str(idx).encode()))
    # 混入需要大小写敏感测试的名字与特殊字符
    entries.append(("MixedCase_RAW.Bin", b"case-sensitive-payload"))
    entries.append(("zz_last_entry.dat", b"last-entry-payload"))
    entries.append(("zz_last_entry.dat.extra", b"last-entry-extra"))

    pk_path = outdir + "/test_pk.dat"
    with zipfile.ZipFile(pk_path, "w", compression=zipfile.ZIP_DEFLATED) as z:
        for name, payload in entries:
            z.writestr(name, payload)

    wqw_path = outdir + "/test_wqw.dat"
    raw_pk = open(pk_path, "rb").read()
    open(wqw_path, "wb").write(convert_pk_to_wqw(raw_pk))
    print("fixtures written:", pk_path, wqw_path, "entries=", len(entries))


if __name__ == "__main__":
    main()
