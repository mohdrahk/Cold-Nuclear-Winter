#!/usr/bin/env python3
"""tools/audio/psadpcm.py test: PS2 SPU ADPCM decoding against values worked out by hand, plain asserts, run directly."""
import os
import sys

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "tools", "audio"))
import psadpcm


def block(shift, predictor, flags, nibbles):
    """One 16 byte frame. Each data byte holds the earlier sample in its low nibble."""
    data = bytearray(14)
    for i, n in enumerate(nibbles):
        data[i // 2] |= (n & 15) << (4 if i & 1 else 0)
    return bytes([(predictor << 4) | shift, flags]) + bytes(data)


# Predictor 0: each sample is (signed nibble << 12) >> shift.
out = psadpcm.decode(block(12, 0, 0, [1, 7, 8, 15] + [0] * 24))
assert out[:4] == [1, 7, -8, -1], out[:4]
assert len(out) == 28
out = psadpcm.decode(block(8, 0, 0, [1, 15] + [0] * 26))
assert out[:2] == [16, -16], out[:2]

# Predictor 1: adds (previous * 60 + 32) >> 6. 64 -> 60 + 32 >> 6 from 64: (3840 + 32) >> 6 = 60; then (3600 + 32) >> 6 = 56.
out = psadpcm.decode(block(6, 1, 0, [1, 0, 0] + [0] * 25))
assert out[:3] == [64, 60, 56], out[:3]

# Predictor 2: (previous * 115 - before * 52 + 32) >> 6. 64, then (7360 + 32) >> 6 = 115, then (13225 - 3328 + 32) >> 6 = 155.
out = psadpcm.decode(block(6, 2, 0, [1, 0, 0] + [0] * 25))
assert out[:3] == [64, 115, 155], out[:3]

# History carries over from one frame to the next.
two = block(6, 1, 0, [1] + [0] * 27) + block(12, 1, 0, [0] * 28)
out = psadpcm.decode(two)
assert len(out) == 56 and out[27] == out[28] + (out[27] - out[28]) and out[28] <= out[27] and out[27] != 0

# Output saturates to 16 bits.
out = psadpcm.decode(block(0, 0, 0, [7] + [0] * 27) + block(0, 4, 0, [7, 7, 7, 7] + [0] * 24))
assert max(out) <= 32767 and min(out) >= -32768

# A shift over 12 acts as 9, and a predictor over 4 acts as 0.
assert psadpcm.decode(block(13, 0, 0, [1] + [0] * 27))[0] == 8
assert psadpcm.decode(block(12, 5, 0, [1, 0] + [0] * 26))[:2] == [1, 0]

# A trailing partial frame is ignored, empty input gives no samples, flags don't change the data.
assert psadpcm.decode(b"") == []
assert psadpcm.decode(block(12, 0, 0, [1] * 28) + b"\0\0\0") == [1] * 28
assert psadpcm.decode(block(12, 0, 7, [1] * 28)) == [1] * 28

# peak_report: what fraction of samples reach the limit, for measuring clipping.
r = psadpcm.peak_report([0, 32700, -32700, 100], limit=32700)
assert r == {"samples": 4, "peak": 32700, "at_limit": 2, "fraction": 0.5}, r
assert psadpcm.peak_report([]) == {"samples": 0, "peak": 0, "at_limit": 0, "fraction": 0.0}
print("ok")
