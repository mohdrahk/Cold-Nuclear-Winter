import os, sys, wave
import numpy as np
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import rws_parse

COEF = [(0,0),(60,0),(115,-52),(98,-55),(122,-60)]

def decode_psx(data, rounding=32):
    """The runtime's Spu2::decodeAdpcm. rounding=32 is PCSX2/the hardware; 0 is vgmstream."""
    n = len(data)//16
    out = np.zeros(n*28, dtype=np.int32)
    h1 = h2 = 0
    for bi in range(n):
        blk = data[bi*16:(bi+1)*16]
        header = blk[0]
        shift = header & 0xF
        if shift > 12: shift = 9
        pred = (header >> 4) & 0xF
        c0, c1 = COEF[min(pred,4)]
        for i in range(28):
            byte = blk[2 + i//2]
            nib = (byte >> 4) if (i & 1) else (byte & 0xF)
            s = (nib << 12)
            s = s - 0x10000 if s >= 0x8000 else s
            s >>= shift
            s += (h1*c0 + h2*c1 + rounding) >> 6
            if s > 32767: s = 32767
            elif s < -32768: s = -32768
            out[bi*28+i] = s
            h2 = h1
            h1 = s
    return out

def load_wav(path):
    w = wave.open(path, 'rb')
    sr = w.getframerate(); ch = w.getnchannels()
    a = np.frombuffer(w.readframes(w.getnframes()), dtype='<i2')
    if ch > 1: a = a.reshape(-1, ch)[:,0]
    return a.astype(np.int32), sr

if len(sys.argv) < 4:
    raise SystemExit('usage: vagdec.py PRBR_S.RWS STREAM_NAME stream.wav')
info = rws_parse.parse(sys.argv[1])
name = sys.argv[2]
idx = info['seg_names'].index(name)
off = info['seg_offsets'][idx]
size = info['usable'][0][idx]
data_start = info['data_chunk'] + 0xC
data = info['b'][data_start+off:data_start+off+size]
ref, sr = load_wav(sys.argv[3])
rounding = int(sys.argv[4]) if len(sys.argv) > 4 else 32
dec = decode_psx(data, rounding)
print(f'{name}: vag {size} bytes -> {len(dec)} samples; wav {len(ref)} samples at {sr}')
n = min(len(dec), len(ref))
d = dec[:n].astype(np.int64) - ref[:n].astype(np.int64)
print('max abs diff', np.abs(d).max(), 'mean abs', np.abs(d).mean())
# alignment check: find best lag in +-10
best = None
for lag in range(-10, 11):
    if lag >= 0:
        a = dec[:n-lag]; b = ref[lag:n]
    else:
        a = dec[-lag:n]; b = ref[:n+lag]
    m = min(len(a), len(b))
    err = np.abs(a[:m].astype(np.int64)-b[:m].astype(np.int64)).mean()
    if best is None or err < best[1]: best = (lag, err)
print('best lag', best)
if np.abs(d).max() <= 2:
    print('MATCH: decoder equals vgmstream within 2 LSB')
else:
    print('DIFFERENT: first 20 dec', dec[:20].tolist())
    print('              ref', ref[:20].tolist())
