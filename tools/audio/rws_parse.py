"""Extract one sub-stream's VAG data from a RenderWare Audio .RWS bank.

Follows vgmstream's src/meta/rws.c layout (PS2 variant, codec 0x9897EAD9).
Writes the raw block data for one subsong; used to check the SPU2 decoder
against vgmstream's WAV.
"""
import struct, sys, os
import numpy as np

def read32le(b, o): return struct.unpack_from('<I', b, o)[0]
def read32be(b, o): return struct.unpack_from('>I', b, o)[0]
def read8(b, o): return b[o]

def string_size(b, o):
    for i in range(0x800):
        if b[o+i] == 0:
            return i + (0x10 - (i % 0x10))
    return 0

def string(b, o):
    end = b.index(b'\0', o)
    return b[o:end].decode('latin1')

def parse(path):
    b = open(path, 'rb').read()
    assert read32le(b, 0) == 0x0000080d
    file_size = read32le(b, 4)
    assert file_size + 0x0c == len(b)
    assert read32le(b, 0x0c) == 0x0000080e
    header_size = read32le(b, 0x10)
    data_chunk = 0x0c + 0x0c + header_size
    assert read32le(b, data_chunk) == 0x0000080f
    data_size = read32le(b, data_chunk + 4)
    assert data_size + 0x0c + data_chunk == len(b)
    base = 0x0c + 0x0c
    read32 = read32be if read32le(b, base) > header_size else read32le
    total_segments = read32(b, base + 0x20)
    total_subsongs = read32(b, base + 0x28)
    off = base + 0x50
    off += string_size(b, off)
    seg_sizes = [read32(b, off + 0x20*i + 0x18) for i in range(total_segments)]
    seg_offsets = [read32(b, off + 0x20*i + 0x1c) for i in range(total_segments)]
    off += 0x20 * total_segments
    usable = [[read32(b, off + 4*i + 4*total_segments*s) for i in range(total_segments)]
              for s in range(total_subsongs)]
    off += 4 * total_segments * total_subsongs
    off += 0x10 * total_segments
    seg_names = []
    for i in range(total_segments):
        seg_names.append(string(b, off))
        off += string_size(b, off)
    blocks = []
    for i in range(total_subsongs):
        total_block = read32(b, off + 0x10 + 0x28*i)
        block_size = read32(b, off + 0x20 + 0x28*i)
        stream_offset = read32(b, off + 0x24 + 0x28*i)
        blocks.append((total_block, block_size, stream_offset))
    off += 0x28 * total_subsongs
    rates = []
    for i in range(total_subsongs):
        rate = read32(b, off)
        channels = read8(b, off + 0x0d)
        codec = read32be(b, off + 0x1c)
        rates.append((rate, channels, codec))
        off += 0x2c
        if codec == 0xF86215B0:
            off += 0x60
        off += 4
    off += 0x10 * total_subsongs
    names = []
    for i in range(total_subsongs):
        names.append(string(b, off))
        off += string_size(b, off)
    return dict(b=b, data_chunk=data_chunk, total_subsongs=total_subsongs,
                seg_sizes=seg_sizes, seg_offsets=seg_offsets, seg_names=seg_names,
                usable=usable, blocks=blocks, rates=rates, names=names,
                read32=read32)

def extract(info, subsong):
    """subsong is 1-based."""
    t = subsong - 1
    total_block, block_size, stream_offset = info['blocks'][t]
    stream_size = sum(info['usable'][t])
    start = info['data_chunk'] + 0x0c + stream_offset
    out = bytearray()
    pos = start
    remaining = stream_size
    b = info['b']
    while remaining > 0:
        n = min(remaining, block_size)
        out += b[pos:pos+n]
        remaining -= n
        pos += total_block
    return bytes(out), info['rates'][t], info['names'][t]

if __name__ == '__main__':
    path = sys.argv[1]
    info = parse(path)
    print('segments', len(info['seg_sizes']), 'subsongs', info['total_subsongs'])
    for i, name in enumerate(info['seg_names']):
        print(i+1, name, info['rates'][0], 'off', hex(info['seg_offsets'][i]),
              'size', info['seg_sizes'][i], 'usable', info['usable'][0][i])
