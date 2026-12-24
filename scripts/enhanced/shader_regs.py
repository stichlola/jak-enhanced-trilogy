"""Jak Enhanced Trilogy: what NVIDIA's driver made of the shaders, and so how many pixels run at a time.

    python scripts/enhanced/shader_regs.py <the driver's shader cache> [how many programs, 12]

The card's processors fill the waits for the textures by running several groups of 32 pixels at a
time. Two limits decide how many, and past either of them a big program loses a third of its speed
with the same picture, whatever its code does:
  registers: each pixel gets what the program's busiest line needs, used or not. 512 for all the
    groups: up to 168 a pixel three groups run, from 169 to 255 two;
  memory: what finds no register, and arrays read by a loop's index. Past 1024 bytes a pixel fewer
    groups run, however few the registers (measured on an RTX 5070 Laptop, driver 610.91).
Worth a look after a change to enh_composite.frag. Its programs are the only ones over 40,000
instructions: land (about 65,000) and water (49,000) are kept under both limits. The whole one
(enh_composite, over the first) is in the cache only if a test view was on.

The cache: start the game once with a folder of its own (the shaders are built again, a minute),
    & .../dev_launch.ps1 ... -Env @{ '__GL_SHADER_DISK_CACHE_PATH'='<an empty folder>' }
with water in sight (a program is built when it first draws), close it and give that folder here.
Python 3.14 or the zstandard package. Exit code 1 if a program that big is past a limit.
"""
import re
import struct
import sys
from pathlib import Path

try:
    from compression import zstd
    unpack = lambda data: zstd.ZstdDecompressor().decompress(data)
except ImportError:
    import zstandard
    unpack = lambda data: zstandard.ZstdDecompressor().decompressobj().decompress(data)

MOST_REGISTERS, MOST_MEMORY, BIG = 168, 1024, 40000


def sections(code):
    """{type: (offset, size)} of a machine code's parts, the first of each type."""
    out = {}
    for at in range(0x20, 0x20 + 32 * 40, 32):
        kind, size, offset = struct.unpack_from("<III", code, at)
        if kind == 0 or offset + size > len(code):
            break
        out.setdefault(kind, (offset, size))
    return out


def programs(path):
    """(instructions, registers, memory) of each fragment program in one file of the cache."""
    data = path.read_bytes()
    for m in re.finditer(re.escape(b"\x28\xb5\x2f\xfd"), data):
        try:
            code = unpack(data[m.start():])
        except Exception:
            continue  # (not the start of a packed block)
        if code[:4] != b"NVuc" or struct.unpack_from("<H", code, 0x10)[0] != 2:  # (2: a fragment program)
            continue
        part = sections(code)
        if 3 in part and 1 in part and 0x2D in part:
            yield (part[1][1] // 16, struct.unpack_from("<I", code, part[3][0])[0],
                   struct.unpack_from("<I", code, part[0x2D][0] + 4)[0] & 0xFFFFFF)


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    found = {p for f in Path(sys.argv[1]).rglob("*.bin") for p in programs(f)}
    if not found:
        sys.exit(f"no programs in {sys.argv[1]}")
    bad = 0
    print("instructions  registers  groups  memory")
    for count, regs, memory in sorted(found, reverse=True)[:int((sys.argv + ["12"])[2])]:
        over = count > BIG and (regs > MOST_REGISTERS or memory > MOST_MEMORY)
        bad += over
        print(f"{count:12d}  {regs:9d}  {512 // regs:6d}  {memory:6d}{'  <- past a limit' if over else ''}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
