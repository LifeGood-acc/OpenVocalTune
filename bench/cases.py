"""Case list of the benchmark. `python3 cases.py <dir>` renders all stimuli, control frames, ideal outputs and their analysis (cached)."""
import os
import pickle
import sys
from multiprocessing import Pool

import numpy as np
import soundfile as sf
from scipy.signal import resample_poly

import analysis as an
import synth as sy

SR = sy.SR
HERE = os.path.dirname(os.path.abspath(__file__))
DATA = os.path.join(HERE, "..", "tests", "data")
VO = ["soprano", "alto", "tenor", "bass"]
REAL = {"song_female_high": 0, "song_female": 1, "song_male": 1, "song_male_low": 2}
SMALL, LARGE = [-2, -1, -.3, .3, 1, 2], [-12, -5, 5, 12]


def case_list():
    """id -> dict(group, voice, stim, st (semitones), fr, plus options). The group decides where a metric counts."""
    c = {}
    def add(group, voice, stim, st=0.0, fr=1.0, **o):
        i = "%s-%s-%s%s%s%s" % (group, voice, stim, "%+g" % st if isinstance(st, (int, float)) else "_" + st,
                                "" if fr == 1.0 else "_fr" + str(fr), "".join("_%s%s" % (k, v) for k, v in o.items()))
        c[i] = dict(id=i, group=group, voice=voice, stim=stim, st=st, fr=fr, **o)
    for v in VO:
        for s in SMALL:
            add("small", v, "steady", s)
            add("small", v, "natural", s)
        for s in LARGE:
            add("large", v, "steady", s)
            if abs(s) == 5:
                add("large", v, "natural", s)
        for k in (0, 20, 100):
            add("small", v, "phrase", "corr", retune=k)
        for s in ("steady", "natural", "phrase"):
            add("unity", v, s)
        for f in (0.8, 1.25):
            add("formant", v, "steady", 0, f)
        for s in (-5, -2, 2, 5):
            add("formant", v, "steady", s, "ratio")
        add("artefact", v, "phrase", "corr", retune=20, lag="real")
        add("artefact", v, "phrase", "corr", retune=0, lag="real")
        add("artefact", v, "phrase", "corr", retune=20, lag="real", corrupt=1)
        add("artefact", v, "steady", "jumps")
        add("artefact", v, "steady", "toggle")
        add("timing", v, "steady", "sine")
        # "extra" cases feed only the separate rankings of score.py, never the total
        for s in SMALL:
            if abs(s) >= 1:
                add("extra", v, "breathy", s)
                if v != "bass":
                    add("extra", v, "high", s)
        for s in (-12, 12):
            add("extra", v, "natural", s)
        add("extra", v, "steady", "jumps", lag="real")
    add("unity", "alto", "unvoiced")
    add("artefact", "alto", "unvoiced", 3)
    for v in ("alto", "tenor"):
        add("artefact", v, "phrase", "corr", retune=20, reverb=1)
        add("artefact", v, "phrase", "corr", retune=20, stereo=1)
        add("artefact", v, "natural", 2, stereo=1)
    for v in REAL:
        add("unity", v, "real")
        for s in (-2, -1, 1, 2):
            add("small", v, "real", s)
        add("small", v, "real", "corr", retune=20)
        add("artefact", v, "real", "corr", retune=0, lag="real")
    return c


def voice_type(c):
    return REAL[c["voice"]] if c["stim"] == "real" else sy.VOICES[c["voice"]]["vt"]


def make_take(c):
    v = c["voice"]
    s = 11 + VO.index(v)
    if c["stim"] == "phrase":
        tk = sy.phrase(v, s)
        if c.get("reverb"):
            tk.rir = sy.reverb_ir(5)
        return tk
    if c["stim"] == "unvoiced":
        n = int(2 * SR)
        tk = sy.Take(v, n, s)
        tk.vamp[:] = 0
        tk.is_voiced[:] = False
        t = np.arange(n) / SR
        br = sy.filtered_noise(tk.rng.standard_normal(n), tk.F, 1.0)
        sib = sy.band_noise(tk.rng, n, 4800, 11000)
        g = 0.5 + 0.5 * np.sin(2 * np.pi * 2 * t)
        tk.fixed = br / np.std(br) * 0.03 * g + sib * 0.08 * (1 - g)
        return tk
    if c["stim"] == "breathy":
        return sy.steady(v, s, natural=True, breathy=True)
    if c["stim"] == "high":                                    # top of the range: 880, 699, 440 Hz
        return sy.steady(v, s, natural=True, f0={"soprano": 880.0, "alto": 698.5, "tenor": 440.0}[v])
    return sy.steady(v, s, natural=c["stim"] == "natural")


def real_voice(name):
    x, sr = sf.read(os.path.join(DATA, name + ".flac"))
    x = resample_poly(x, 160, 147)
    x *= 0.5 / np.abs(x).max()
    ref = np.loadtxt(os.path.join(DATA, name + ".f0.csv"), delimiter=",")
    return x, *an.reference_f0(x, ref)


def smooth_steps(n, seed, values, every):
    rng = np.random.default_rng(seed)
    y = np.zeros(n)
    for a in range(int(.15 * SR), n, int(every * SR)):
        y[a:] = rng.choice([v for v in values if v != y[a]])
    return y


def build(c):
    """All arrays of one case. f0: smooth control f0; ftrue: with jitter; ratio on the input time axis."""
    tk = None
    if c["stim"] == "real":
        x, f0, voiced = real_voice(c["voice"])
        n, ftrue = len(x), f0
    else:
        tk = make_take(c)
        n, f0, ftrue, voiced = tk.n, tk.f0, tk.f0 * tk.jit, tk.is_voiced.copy()
    fctl = np.where(voiced, f0, 0.0)
    st = c["st"]
    if st == "corr":
        if tk is not None:
            ratio = sy.corrected_ratio(tk, c["retune"])
        else:
            class T: pass
            t = T(); t.n, t.f0, t.is_voiced = n, f0, voiced
            m = 69 + 12 * np.log2(f0 / 440)
            t.target = np.round(np.convolve(np.pad(m, 1800, "edge"), np.ones(3601) / 3601, "valid"))
            ratio = sy.corrected_ratio(t, c["retune"])
    elif st == "jumps":
        ratio = 2 ** (smooth_steps(n, 3, [-5, -2, -1, 0, 1, 2, 5], 0.2) / 12)
    elif st == "toggle":
        rng = np.random.default_rng(4)
        on = np.ones(n, bool)
        p = int(.2 * SR)
        while p < n:
            q = p + int(rng.uniform(.02, .12) * SR)
            on[p:q] = False
            p = q + int(rng.uniform(.05, .15) * SR)
        g = np.empty(n); y = 0.0
        k = 1 - np.exp(-1000 / (15.0 * SR))
        for i in range(n):
            y += ((2.0 if on[i] else 0.0) - y) * k
            g[i] = y
        ratio = 2 ** (g / 12)
        fctl = np.where(on, fctl, 0)
        voiced = voiced & on
    elif st == "sine":
        ratio = 2 ** (1.5 * np.sin(2 * np.pi * 4 * np.arange(n) / SR) / 12)
    else:
        ratio = np.full(n, 2 ** (st / 12))
    fr = ratio.copy() if c["fr"] == "ratio" else np.full(n, float(c["fr"]))
    lag = 0
    measure = voiced.copy()
    if c.get("lag"):
        lag = int(1.2 / sy.LOWEST[voice_type(c)] * SR)
        rng = np.random.default_rng(8)
        fctl = fctl * 2 ** (sy.lp_noise(rng, n, 40, 3) / 1200)
        hop = 64
        fctl = fctl[(np.arange(n) // hop) * hop]
    if c.get("corrupt"):
        rng = np.random.default_rng(9)
        p = int(.25 * SR)
        rlog = np.log2(ratio)
        while p < n:
            q = min(n, p + int(rng.uniform(.012, .05) * SR))
            m = rng.choice([2, .5, 1.5, 0, 0])
            fctl[p:q] *= m
            measure[max(0, p - 1200):q + 1800] = False
            if m == 0:                                      # a corrector lets the ratio fall back while it sees no pitch
                d = np.exp(-np.arange(q - p) / (.015 * SR))
                rlog[p:q] *= d
                tail = min(n - q, 2400)
                rlog[q:q + tail] *= 1 - (1 - d[-1]) * np.exp(-np.arange(tail) / (.01 * SR))
            p = q + int(rng.uniform(.12, .25) * SR)
        ratio = 2 ** rlog
    if tk is not None:
        x = tk.render()
    if c.get("stereo"):
        x = stereo(x)
    return dict(x=x, take=tk, f0=f0, ftrue=ftrue, fctl=fctl, ratio=ratio, fr=fr, voiced=voiced, measure=measure, lag=lag)


def stereo(y):
    """Panned voice with an inter-channel delay and a quieter, slightly different double on the other side."""
    n = len(y)
    pos = np.arange(n) - 0.018 * SR - 0.004 * SR * np.sin(2 * np.pi * 0.6 * np.arange(n) / SR)
    dbl = np.interp(pos, np.arange(n), y, left=0.0)
    d = 14
    L = y + 0.15 * dbl
    R = 0.6 * np.concatenate([np.zeros(d), y[:-d]]) + 0.4 * dbl
    return np.stack([L, R], 1) * 0.8


def expected(b, excess):
    """Ratio that the contract demands per input sample when the control lag exceeds the latency by `excess` samples."""
    if excess <= 0:
        return b["ratio"], b["fr"]
    i = np.maximum(np.arange(len(b["ratio"])) - excess, 0)
    return b["ratio"][i], b["fr"][i]


def oracle(c, b, excess=0, noise_seed=None):
    if b["take"] is None:
        return b["x"]
    r, f = expected(b, excess)
    y = b["take"].render(r, f, noise_seed)
    return stereo(y) if c.get("stereo") else y


def save(args):
    d, c = args
    p = os.path.join(d, c["id"])
    if os.path.exists(p + ".pkl"):
        return
    b = build(c)
    x = b["x"]
    np.asarray(x, np.float32).tofile(p + ".in.f32")
    i = np.maximum(np.arange(len(x)) - b["lag"], 0)
    np.stack([b["fctl"], b["ratio"], b["fr"]], 1)[i].astype(np.float32).tofile(p + ".fr.f32")
    y = oracle(c, b)
    keep = {k: b[k] for k in ("x", "ftrue", "ratio", "fr", "voiced", "measure", "lag")}
    keep["oracle"] = {0: y}
    keep["ref"] = {0: an.features(c, keep, y, 0)}
    with open(p + ".tmp", "wb") as f:
        pickle.dump(keep, f)
    os.replace(p + ".tmp", p + ".pkl")


if __name__ == "__main__":
    d = sys.argv[1]
    os.makedirs(d, exist_ok=True)
    cs = case_list()
    with Pool(int(os.environ.get("JOBS", "4"))) as p:
        for _ in p.imap_unordered(save, [(d, c) for c in cs.values()], chunksize=1):
            pass
    for q, name in enumerate(("ll", "hq")):
        with open(os.path.join(d, "jobs_%s.txt" % name), "w") as f:
            for c in cs.values():
                nch = 2 if c.get("stereo") else 1
                lag = int(1.2 / sy.LOWEST[voice_type(c)] * SR) if c.get("lag") else 0
                f.write("%s %s/%s.in.f32 %s/%s.fr.f32 @OUT@/%s.%s.f32 %d %d %d %d %d\n" %
                        (c["id"], d, c["id"], d, c["id"], name, c["id"], nch, SR, voice_type(c), q, lag))
    print(len(cs), "cases per mode")
