#!/usr/bin/env python3
"""ELF32 の symtab に、指定した部分文字列を名前に含む関数が残っていることを確かめる。

使い方: check_elf_symbols.py <elf> <部分文字列>...  (1 つでも無ければ失敗)
"""
import struct
import sys


def function_names(data):
    assert data[:6] == b"\x7fELF\x01\x01", "ELF32 LE ではない"
    shoff = struct.unpack_from("<I", data, 0x20)[0]
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    sections = [struct.unpack_from("<10I", data, shoff + i * shentsize) for i in range(shnum)]
    for section in sections:
        _, kind, _, _, offset, size, link, _, _, entsize = section
        if kind != 2:  # SHT_SYMTAB
            continue
        strings = sections[link][4]
        for at in range(offset, offset + size, entsize):
            name, value, _, info, _, shndx = struct.unpack_from("<IIIBBH", data, at)
            if info & 0xF == 2 and shndx != 0:  # STT_FUNC、定義済み
                end = data.index(b"\0", strings + name)
                yield data[strings + name:end].decode()


def main(argv):
    with open(argv[1], "rb") as f:
        names = list(function_names(f.read()))
    missing = [want for want in argv[2:] if not any(want in name for name in names)]
    for want in missing:
        print(f"{argv[1]}: 関数 {want} が像に残っていない", file=sys.stderr)
    return 1 if missing else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
