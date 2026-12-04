#!/usr/bin/env python3
"""Synthesised baby-seal calls: a pulsed voice source with jitter, through formant filters.
usage: sealsnd.py outdir"""
import sys, os, wave
import numpy as np
SR = 22050
rng = np.random.default_rng(7)

def resonator(x, f, bw):
    r = np.exp(-np.pi * bw / SR); c = 2 * r * np.cos(2 * np.pi * f / SR)
    y = np.zeros_like(x); y1 = y2 = 0.0
    g = 1 - r
    for i in range(len(x)):
        y0 = g * x[i] + c * y1 - r * r * y2
        y[i] = y0; y2 = y1; y1 = y0
    return y

def call(dur, f0_curve, formants, rough=0.0, breath=0.08, vib=(6.0, 0.03)):
    n = int(dur * SR); t = np.arange(n) / SR
    f0 = np.interp(t / dur, np.linspace(0, 1, len(f0_curve)), f0_curve)
    f0 = f0 * (1 + vib[1] * np.sin(2 * np.pi * vib[0] * t)) * (1 + 0.012 * rng.standard_normal(n).cumsum() / np.sqrt(np.arange(1, n + 1)))
    ph = np.cumsum(f0 / SR)
    src = 2 * (ph % 1.0) - 1                       # sawtooth: rich in harmonics
    src = src - 0.6 * np.roll(src, 1)              # brighter
    if rough:                                       # subharmonic growl
        src *= 1 + rough * np.sign(np.sin(np.pi * ph))
    src += breath * rng.standard_normal(n)
    out = sum(a * resonator(src, f, bw) for f, bw, a in formants)
    env = np.minimum(1, t / 0.03) * np.minimum(1, (dur - t) / 0.12)
    env *= np.interp(t / dur, [0, 0.15, 0.6, 1], [0.6, 1, 0.85, 0.4])
    out = out * env
    return out / (np.abs(out).max() + 1e-9)

def save(path, x, gain=0.85):
    x = np.concatenate([x, np.zeros(int(0.05 * SR))])
    d = (np.clip(x * gain, -1, 1) * 32767).astype('<i2')
    with wave.open(path, 'wb') as w:
        w.setnchannels(1); w.setsampwidth(2); w.setframerate(SR); w.writeframes(d.tobytes())

out = sys.argv[1]
A = [(850, 120, 1.0), (1350, 160, 0.7), (2700, 260, 0.25)]   # "aa"
E2 = [(600, 110, 1.0), (1800, 200, 0.6), (2900, 260, 0.25)]  # "eh"
save(os.path.join(out, 'seal_bark1.wav'), call(0.55, [430, 560, 520, 380], A))                   # pup bleat "maaa"
save(os.path.join(out, 'seal_bark2.wav'), np.concatenate([call(0.18, [330, 300, 240], E2, rough=0.4), np.zeros(int(0.07 * SR)),
                                                          call(0.2, [350, 310, 230], E2, rough=0.4)]))  # double "arf arf"
save(os.path.join(out, 'seal_bark3.wav'), call(0.8, [480, 640, 600, 520, 420], A, vib=(9.0, 0.05)))  # wavering cry
save(os.path.join(out, 'seal_squeal.wav'), call(0.6, [520, 800, 1100, 1050], [(1000, 150, 1.0), (1700, 200, 0.6), (3000, 300, 0.3)],
                                                vib=(12.0, 0.04)), gain=0.8)                  # excited squeal as it fires
print('ok')
