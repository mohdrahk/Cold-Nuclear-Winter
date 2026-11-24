#!/usr/bin/env python3
"""PS2 SPU ADPCM: decode() turns 16 byte frames into 16-bit samples; peak_report() measures clipping.

For checking the game's sound against the disc (docs/RUNTIME.md). Standard library only. Disc data is untrusted, so
callers run this with `python -I`.
"""

_COEFFICIENTS = ((0, 0), (60, 0), (115, -52), (98, -55), (122, -60))


def decode(data):
    samples = []
    h1 = h2 = 0
    for offset in range(0, len(data) - 15, 16):
        shift = data[offset] & 15
        predictor = data[offset] >> 4
        if shift > 12:
            shift = 9
        if predictor > 4:
            predictor = 0
        f0, f1 = _COEFFICIENTS[predictor]
        for i in range(28):
            byte = data[offset + 2 + i // 2]
            nibble = (byte >> 4) if i & 1 else (byte & 15)
            if nibble >= 8:
                nibble -= 16
            value = ((nibble << 12) >> shift) + ((h1 * f0 + h2 * f1 + 32) >> 6)
            value = max(-32768, min(32767, value))
            samples.append(value)
            h2, h1 = h1, value
    return samples


def peak_report(samples, limit=32700):
    if not samples:
        return {"samples": 0, "peak": 0, "at_limit": 0, "fraction": 0.0}
    at_limit = sum(1 for s in samples if abs(s) >= limit)
    return {"samples": len(samples), "peak": max(abs(s) for s in samples), "at_limit": at_limit,
            "fraction": at_limit / len(samples)}
