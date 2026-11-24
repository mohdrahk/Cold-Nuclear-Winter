import wave, sys, os
import numpy as np

def load(path):
    with wave.open(path, 'rb') as w:
        n = w.getnframes(); ch = w.getnchannels(); sr = w.getframerate()
        raw = w.readframes(n)
    a = np.frombuffer(raw, dtype='<i2').reshape(-1, ch).astype(np.float64) / 32768.0
    return a.mean(axis=1), sr

def hf_fraction(x, sr, f0=6000.0):
    X = np.fft.rfft(x * np.hanning(len(x)))
    f = np.fft.rfftfreq(len(x), 1.0/sr)
    p = np.abs(X)**2
    return p[f > f0].sum() / p.sum()

def catmull(s, pos):
    """Cubic (Catmull-Rom) interpolation of sequence s at fractional positions pos."""
    n = len(s)
    pos = np.asarray(pos)
    i = np.floor(pos).astype(np.int64)
    t = pos - i
    # clamp indices
    im1 = np.clip(i-1, 0, n-1); i0 = np.clip(i, 0, n-1); i1 = np.clip(i+1, 0, n-1); i2 = np.clip(i+2, 0, n-1)
    p0, p1, p2, p3 = s[im1], s[i0], s[i1], s[i2]
    # Catmull-Rom in the same form as the runtime
    out = p1 + 0.5*t*(p2-p0 + t*(2*p0-5*p1+4*p2-p3 + t*(3*(p1-p2)+p3-p0)))
    return out

def linear(s, pos):
    n = len(s); pos=np.asarray(pos)
    i = np.floor(pos).astype(np.int64); t = pos-i
    i0=np.clip(i,0,n-1); i1=np.clip(i+1,0,n-1)
    return s[i0]*(1-t)+s[i1]*t

if len(sys.argv) < 2:
    raise SystemExit('usage: interp_test.py reference.wav')
name = os.path.basename(sys.argv[1])
x, sr = load(sys.argv[1])
print(f'{name}: sr={sr} dur={len(x)/sr:.2f}s rms={np.sqrt(np.mean(x*x)):.4f} hf>6k={hf_fraction(x,sr)*100:.2f}%')
# ideal resample to 48k by FFT (band-limited)
def fft_resample(x, sr, osr):
    X = np.fft.rfft(x)
    n_out = int(len(x)*osr/sr)
    # zero-pad/truncate spectrum to new nyquist
    n_bins = n_out//2+1
    Y = np.zeros(n_bins, dtype=complex)
    m = min(len(X), n_bins)
    Y[:m] = X[:m] * (n_out/len(x))
    return np.fft.irfft(Y, n_out)
ideal = fft_resample(x, sr, 48000)
print(f'  ideal 48k: hf>6k={hf_fraction(ideal,48000)*100:.2f}%')
step = 0xEB2/4096.0
n_out = int(len(x)/step)
pos = np.arange(n_out)*step - 2.0
cr = catmull(x, pos)
lr = linear(x, pos)
print(f'  catmull pitch EB2: hf>6k={hf_fraction(cr,48000)*100:.2f}%')
print(f'  linear  pitch EB2: hf>6k={hf_fraction(lr,48000)*100:.2f}%')
# also compute per-band attenuation catmull vs ideal at same time
L = min(len(ideal), len(cr))
X = np.fft.rfft(ideal[:L]*np.hanning(L)); Y = np.fft.rfft(cr[:L]*np.hanning(L))
f = np.fft.rfftfreq(L, 1/48000)
for lo,hi in [(1000,2000),(2000,4000),(4000,6000),(6000,8000),(8000,10000),(10000,12000)]:
    m=(f>=lo)&(f<hi)
    print(f'   {lo}-{hi} Hz: gain {20*np.log10(np.sqrt(np.sum(abs(Y[m])**2)/np.sum(abs(X[m])**2)) ):+.2f} dB')
