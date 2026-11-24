"""Compare the raw SPU2 mix with what the host device played.

    python compare_host_audio.py raw.wav out.wav

`BDR_AUDIO_WAV` writes the frames pulled from the SPU2; `BDR_AUDIO_OUT_WAV` writes the
frames the device callback played. With the 1:1 playback path the second is a delayed
copy of the first: sample-identical at a fixed queue lag, apart from the queue trims that
absorb producer/device clock drift. This prints the identity at several moments and the
band levels of both, so a resampler or a low-pass would show.
"""
import sys, wave
import numpy as np

def load(path):
    with wave.open(path, 'rb') as w:
        n, ch, sr = w.getnframes(), w.getnchannels(), w.getframerate()
        a = np.frombuffer(w.readframes(n), dtype='<i2').reshape(-1, ch).astype(np.int32)
    return a, sr

def first_sustained(a, sr, after=30.0, threshold=0.02, win=0.2):
    n = int(win * sr)
    count = len(a) // n
    e = np.sqrt(np.mean(a[:count*n].reshape(count, n, -1).astype(np.float64) ** 2, axis=(1, 2)))
    for i in range(int(after / win), count):
        if e[i] > threshold:
            return i * win
    return after

def best_lag(raw, out, t, sr, lo, hi, win=0.2):
    i = int(t * sr)
    n = int(win * sr)
    x = raw[i:i+n, 0].astype(np.int64)
    xf = x - x.mean()
    best = (-2.0, lo)
    for lag in range(max(0, lo), hi):
        y = out[i+lag:i+lag+n, 0].astype(np.int64)
        if len(y) < n:
            break
        yf = y - y.mean()
        if np.std(yf) == 0.0 or np.std(xf) == 0.0:
            continue
        c = float(np.corrcoef(xf, yf)[0, 1])
        if c > best[0]:
            best = (c, lag)
    return best[1]

def main():
    raw, sr = load(sys.argv[1])
    out, _ = load(sys.argv[2])
    t = first_sustained(raw, sr)
    lag = best_lag(raw, out, t, sr, 0, 20000)
    print(f'first sustained audio at {t:.1f} s, queue lag {lag} frames')
    last_t = t
    for t in np.arange(t, min(len(raw) / sr, len(out) / sr) - 0.5, 10.0):
        lag = best_lag(raw, out, float(t), sr, max(0, lag - 9000), lag + 9001)
        last_t = float(t)
        i = int(t * sr); n = int(0.2 * sr)
        x = raw[i:i+n, 0].astype(np.int64)
        y = out[i+lag:i+lag+n, 0].astype(np.int64)
        if len(x) != len(y):
            continue
        d = np.abs(x - y)
        print(f'  {t:6.1f} s lag {lag:6d}  identical {(d == 0).mean() * 100:6.2f}%  max diff {d.max():5d}')
    # Band levels. With two extra arguments, compare the same wall-clock window of both
    # files (the queue lag is a fraction of a second and the band averages do not care);
    # otherwise use the aligned content after the last lag.
    if len(sys.argv) >= 5:
        start = int(float(sys.argv[3]) * sr)
        end = int(float(sys.argv[4]) * sr)
        a = raw[start:end, :].astype(np.float64).mean(axis=1)
        b = out[start:end, :].astype(np.float64).mean(axis=1)
    else:
        start = int(last_t * sr)
        n = min(len(raw) - start - lag, len(out) - start)
        a = raw[start+lag:start+lag+n, :].astype(np.float64).mean(axis=1)
        b = out[start:start+n, :].astype(np.float64).mean(axis=1)
    print('band levels (dB, raw then played then difference):')
    for lo, hi in [(100, 500), (500, 1000), (1000, 2000), (2000, 4000), (4000, 6000),
                   (6000, 8000), (8000, 12000), (12000, 20000)]:
        def band(x):
            X = np.abs(np.fft.rfft(x * np.hanning(len(x))))
            f = np.fft.rfftfreq(len(x), 1.0 / sr)
            return 10.0 * np.log10(np.sum(X[(f >= lo) & (f < hi)]) ** 2 + 1.0e-9)
        ra, rb = band(a), band(b)
        print(f'  {lo:5d}-{hi:5d}  {ra:8.2f} {rb:8.2f}  {rb - ra:+6.2f}')

if __name__ == '__main__':
    if len(sys.argv) not in (3, 5):
        raise SystemExit('usage: compare_host_audio.py raw.wav out.wav [band_start band_end]')
    main()
