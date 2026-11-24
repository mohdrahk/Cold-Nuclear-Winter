"""Read memory out of a PCSX2 savestate (.p2s).

    python read_pcsx2_state.py STATE.p2s iopMemory.bin 0x86ac0 32

PCSX2 2.x savestates are ZIP archives whose members use Zstandard (method 93), which Python's
zipfile does not decompress. This reads the local header, decompresses the member with zstandard,
and prints the bytes at an offset.
"""
import struct
import sys
import zipfile

import zstandard


def read_member(path, name):
    archive = zipfile.ZipFile(path)
    info = archive.getinfo(name)
    with open(path, "rb") as f:
        f.seek(info.header_offset)
        header = f.read(30)
        name_length, extra_length = struct.unpack("<HH", header[26:30])
        f.seek(info.header_offset + 30 + name_length + extra_length)
        raw = f.read(info.compress_size)
    return zstandard.ZstdDecompressor().decompress(raw, max_output_size=info.file_size)


def main():
    path, member = sys.argv[1], sys.argv[2]
    offset = int(sys.argv[3], 0) if len(sys.argv) > 3 else 0
    length = int(sys.argv[4]) if len(sys.argv) > 4 else 64
    data = read_member(path, member)
    chunk = data[offset:offset + length]
    print(f"{member}: {len(data)} bytes, {offset:#x} + {length} -> {chunk.hex()}")
    print(f"non-zero bytes: {sum(1 for b in chunk if b)}")


if __name__ == "__main__":
    main()
