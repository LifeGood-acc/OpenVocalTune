"""Checks the measurements themselves: known damage of growing size is applied to the ideal output, every metric has to
answer to its own kind of damage monotonically, and the ideal output with other breath noise gives the noise floors."""
import sys

import numpy as np

import analysis as an
import cases as ca
import metrics as me
import synth as sy

SR = sy.SR


def damage(kind, k, y, c, b):
    n = len(y); t = np.arange(n) / SR
    rng = np.random.default_rng(1)
    if kind == "detune":                      # cents
        return b["take"].render(b["ratio"] * 2 ** ([2, 6, 20][k] / 1200), b["fr"])
    if kind == "jitter":                      # cents rms
        return b["take"].render(b["ratio"] * 2 ** (sy.lp_noise(rng, n, 60, [3, 8, 20][k]) / 1200), b["fr"])
    if kind == "formant":                     # formants moved by st
        return b["take"].render(b["ratio"], b["fr"] * 2 ** ([.3, 1, 3][k] / 12))
    if kind == "subharm":                     # amplitude alternation at a rate unrelated to f0 (dB)
        return y * (1 + 10 ** ([-40, -30, -20][k] / 20) * np.sin(2 * np.pi * 61 * t))
    if kind == "clicks":                      # one-sample steps relative to rms, 5/s
        z = y.copy(); a = [.1, .3, 1.0][k] * y.std()
        for p in range(4000, n - 200, SR // 5):
            z[p:p + 48] += a * np.exp(-np.arange(48) / 8.0)
        return z
    if kind == "hfcut":
        return an.brickwall(y, 0, [14000, 9000, 5500][k])
    if kind == "delay":                       # samples
        s = [1, 4, 16][k]
        return np.concatenate([np.zeros(s), y[:-s]])


EXPECT = {"detune": "pitch", "jitter": "jit", "formant": "form", "subharm": "resid", "clicks": "clicks", "hfcut": "hf", "delay": "null"}

if __name__ == "__main__":
    cs = ca.case_list()
    ids = sys.argv[1:] or ["small-alto-steady+1", "small-tenor-natural+2", "small-bass-steady-2", "small-soprano-natural-1",
                           "small-tenor-phrase_corr_retune20", "unity-tenor-phrase+0"]
    keys = ["pitch", "p95", "jit", "resid", "form", "mel", "clicks", "rough", "crest", "hf", "lvl", "null"]
    print("%-36s %-10s" % ("case", "damage") + "".join("%8s" % k for k in keys))
    fails = 0
    for i in ids:
        c = cs[i]; b = ca.build(c); y = ca.oracle(c, b)
        ref = an.features(c, b, y, 0)
        fin = an.features(c, {**b, "ratio": np.ones(len(y))}, b["x"], 0)
        def show(tag, z):
            m = me.compare(c, b, z, an.features(c, b, z, 0), ref, fin)
            print("%-36s %-10s" % (i, tag) + "".join("%8s" % ("%.2f" % m[k] if k in m else "-") for k in keys), flush=True)
            return m
        base = show("floor", ca.oracle(c, b, noise_seed=4242))
        show("input", b["x"])
        for kind, key in EXPECT.items():
            if key == "null" and c["group"] != "unity":
                continue
            v = [show(kind + str(k), damage(kind, k, y, c, b))[key] for k in range(3)]
            if not (v[0] < v[1] < v[2]):
                fails += 1; print("   NOT MONOTONIC:", kind, key, v)
    print("monotonicity failures:", fails)
    sys.exit(1 if fails else 0)
