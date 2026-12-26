#!/usr/bin/env python3
"""書き込み直しで消えてはいけない内蔵フラッシュの領域 (NVS、以前のファームウェアの設定がある littlefs) を守る検査。

使い方: check_flash_layout.py [build フォルダ]
  1. partitions.csv の nvs / factory / littlefs の位置が、これまでに書き込んだ機器と同じであること。
     動かすと、書き込み直した機器でパスワードと連携情報が読めなくなる。
  2. build フォルダを渡した時は、`idf.py flash` が書く範囲 (flasher_args.json) がこれらの領域に重ならないこと。
"""
import json
import os
import re
import sys

ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..")
SECTOR = 0x1000  # 消去の単位
EXPECTED = {"nvs": (0x9000, 0x6000), "factory": (0x10000, 0x300000), "littlefs": (0x310000, 0x400000),
            "nvs_keep": (0xff8000, 0x8000)}
KEEP = ("nvs", "littlefs", "nvs_keep")


def number(text):
    m = re.fullmatch(r"(0x[0-9a-fA-F]+|\d+)([KMkm]?)", text)
    if not m:
        raise ValueError(f"数値として読めません: {text!r}")
    return int(m[1], 0) * {"": 1, "K": 1024, "M": 1024 * 1024}[m[2].upper()]


def partitions(path):
    """名前 -> (位置, 大きさ)。位置が空なら前の領域の直後 (app は 64KB、ほかは 4KB の境界)。"""
    out, end = {}, 0x9000
    with open(path, encoding="utf-8") as f:
        for line in f:
            line = line.split("#")[0].strip()
            if not line:
                continue
            name, kind, _sub, offset, size = [c.strip() for c in line.split(",")][:5]
            align = 0x10000 if kind == "app" else SECTOR
            start = number(offset) if offset else (end + align - 1) // align * align
            out[name] = (start, number(size))
            end = start + number(size)
    return out


def main():
    bad = []
    parts = partitions(os.path.join(ROOT, "partitions.csv"))
    for name, want in EXPECTED.items():
        if parts.get(name) != want:
            bad.append(f"partitions.csv の {name} が動いています: {parts.get(name)}、これまでは {want}")
    if len(sys.argv) > 1:
        build = sys.argv[1]
        with open(os.path.join(build, "flasher_args.json"), encoding="utf-8") as f:
            args = json.load(f)
        files = args["flash_files"]
        if any(a == "-e" or "erase" in a for a in args.get("write_flash_args", [])):
            bad.append(f"idf.py flash が全体を消去します: {args['write_flash_args']}")
        if not files:
            bad.append("flasher_args.json に書き込むファイルがありません")
        for offset, name in files.items():
            start = int(offset, 0)
            end = start + os.path.getsize(os.path.join(build, name))
            end = (end + SECTOR - 1) // SECTOR * SECTOR
            print(f"idf.py flash: {name} -> 0x{start:x}..0x{end:x}")
            for keep in KEEP:
                k, size = EXPECTED[keep]
                if start < k + size and k < end:
                    bad.append(f"idf.py flash が {name} で {keep} (0x{k:x}..0x{k + size:x}) を上書きします")
    for b in bad:
        print(f"::error::{b}")
    if not bad:
        print("flash layout check: ok")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
