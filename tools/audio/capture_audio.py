"""Records the default speaker's loopback to a 16-bit WAV.

    python capture_audio.py OUT.wav SECONDS [WARMUP]

WARMUP seconds are skipped before recording (the game may still be loading). Run it while the
game plays; the loopback captures whatever the system is rendering, PCSX2 or the recomp.
"""
import sys
import time
import wave

import numpy as np
import soundcard as sc

out, seconds = sys.argv[1], float(sys.argv[2])
warmup = float(sys.argv[3]) if len(sys.argv) > 3 else 0.0
speaker = sc.default_speaker()
mic = sc.get_microphone(id=str(speaker.name), include_loopback=True)
rate = 48000
if warmup:
    time.sleep(warmup)
with mic.recorder(samplerate=rate, channels=2) as rec:
    data = rec.record(numframes=int(rate * seconds))
pcm = np.clip(data, -1.0, 1.0)
pcm = (pcm * 32767.0).astype(np.int16)
with wave.open(out, "wb") as w:
    w.setnchannels(2)
    w.setsampwidth(2)
    w.setframerate(rate)
    w.writeframes(pcm.tobytes())
rms = float(np.sqrt(np.mean(np.square(data.astype(np.float64)))))
print(f"{out}: {seconds:g} s at {rate} Hz, rms {rms:.5f} ({20 * np.log10(max(rms, 1e-9)):.1f} dBFS)")
