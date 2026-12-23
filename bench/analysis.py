"""Signal measurements. The central tool is phase warping: the output is resampled so that the *expected* pitch becomes exactly
P samples per period. A correct shifter then yields a stationary periodic signal, whatever the vibrato; pitch deviation, inharmonic
residue and harmonic amplitudes can be read off a pitch-synchronous DFT with far better resolution than a fixed-window f0 tracker."""
import numpy as np
from scipy.ndimage import map_coordinates, uniform_filter1d
from scipy.signal import resample_poly

SR = 48000
P = 256


def brickwall(y, lo, hi):
    n = len(y)
    m = 1 << int(np.ceil(np.log2(n + 4096)))
    Y = np.fft.rfft(y, m)
    f = np.fft.rfftfreq(m, 1 / SR)
    w = np.clip((f - lo) / max(50., .05 * lo) + .5, 0, 1) if lo > 0 else np.ones_like(f)
    w = w * np.clip((hi - f) / max(50., .05 * hi) + .5, 0, 1)
    return np.fft.irfft(Y * w, m)[:n]


def segments(mask, fe, periods=14, trim=0.02):
    e = np.flatnonzero(np.diff(np.concatenate([[0], mask.astype(int), [0]])))
    out = []
    for a, b in zip(e[::2], e[1::2]):
        a, b = a + int(trim * SR), b - int(trim * SR)
        if b - a > 200 and np.sum(fe[a:b]) / SR > periods:
            out.append((a, b))
    return out


def warp(y2, phase, a, b):
    """y2: 2x upsampled signal; phase: cycles per sample index. Returns samples at P per cycle and their input times."""
    ph = phase[a:b]
    m = int((ph[-1] - ph[0]) * P)
    t = np.interp(ph[0] + np.arange(m) / P, ph, np.arange(a, b, dtype=float))
    return t


def nccf(w, step):
    """Deviation in cents per period by normalised cross-correlation at 64 samples/period; robust against gross errors."""
    q = P // 4
    s = w[:len(w) // 4 * 4].reshape(-1, 4).mean(1)
    W = 3 * q
    L = np.arange(int(.4 * q), int(2.3 * q))
    st = np.arange(0, len(s) - W - L[-1] - 1, step * q)
    if len(st) == 0:
        return np.zeros(0), np.zeros(0)
    n = W + L[-1]
    F = s[st[:, None] + np.arange(n)]
    m = 1 << int(np.ceil(np.log2(n + W)))
    c = np.fft.irfft(np.conj(np.fft.rfft(F[:, :W], m)) * np.fft.rfft(F, m), m)[:, L]
    cs = np.cumsum(np.pad(F ** 2, ((0, 0), (1, 0))), 1)
    e = cs[:, W + L] - cs[:, L]
    r = c / np.sqrt(np.maximum(e * cs[:, W][:, None], 1e-16))
    pk = r[:, 1:-1] * ((r[:, 1:-1] >= r[:, :-2]) & (r[:, 1:-1] >= r[:, 2:]))
    best = pk.max(1, keepdims=True)
    lg = L[1:-1]
    near = np.where(np.abs(np.log2(lg / q)) < .12, pk, 0)
    k = np.where(near.max(1) >= .97 * best[:, 0], near.argmax(1), np.argmax(pk >= .97 * best, 1)) + 1
    i = np.arange(len(k))
    y0, y1, y2 = r[i, k - 1], r[i, k], r[i, k + 1]
    d = .5 * (y0 - y2) / np.minimum(y0 - 2 * y1 + y2, -1e-9)
    return -1200 * np.log2((L[k] + np.clip(d, -1, 1)) / q), st * 4 + (W + L[k]) * 2


def fine_dev(w):
    """Deviation in cents from the phase advance of the harmonics over one period (4-period Hann frames, hop one period)."""
    N = 4 * P
    st = np.arange(0, len(w) - N, P)
    if len(st) < 3:
        return np.zeros(0), np.zeros(0)
    win = np.hanning(N + 1)[:N]
    K = np.arange(1, 9)
    B = np.exp(-2j * np.pi * np.outer(np.arange(N) % P, K) / P) * win[:, None]
    Z = w[st[:, None] + np.arange(N)] @ B
    c = Z[1:] * np.conj(Z[:-1])
    g = np.abs(c) * K                                 # weights: strong and high harmonics are the precise ones
    # first the low-order estimate, then unwrap the higher harmonics with it
    d0 = np.angle(c[:, 0] + .5 * c[:, 1] * np.exp(-1j * np.angle(c[:, 0]))) / (2 * np.pi)
    res = np.angle(c * np.exp(-2j * np.pi * d0[:, None] * K)) / (2 * np.pi * K)
    d = d0 + np.sum(res * g * K, 1) / np.maximum(np.sum(g * K, 1), 1e-20)
    return 1200 * np.log2(1 + np.clip(d, -.3, .3)), st[1:] + N // 2 - P // 2


def harmonic_view(y, fe, segs):
    """Pitch deviation, residue, harmonic levels and level per period of all segments. Times are input sample indices."""
    r = dict(dev=[], tdev=[], R=[], A=[], tA=[], fA=[], lev=[], tl=[], seg=[])
    for si, (a, b) in enumerate(segs):
        pad = 400
        a0, b0 = max(0, a - pad), min(len(y), b + pad)
        top = min(20000., .45 * P * np.min(fe[a:b]) * .95)
        y2 = resample_poly(brickwall(y[a0:b0], 0, top), 2, 1)
        phase = np.cumsum(fe) / SR
        def take(ph):
            t = warp(None, ph, a, b)
            return map_coordinates(y2, [(t - a0) * 2], order=3, mode="nearest"), t
        w, t = take(phase)
        g, tg = nccf(w, 1)
        d, td = fine_dev(w)
        if len(g) < 4 or len(d) < 4:
            continue
        gi = np.interp(td, tg, g)
        dev = np.where(np.abs(gi) > 70, gi, d)
        r["dev"].append(dev); r["tdev"].append(t[np.minimum(td, len(t) - 1).astype(int)])
        # second pass: follow the measured pitch, so that a small detuning is not mistaken for noise
        ds = np.clip(uniform_filter1d(dev, 5, mode="nearest"), -80, 80)
        corr = np.interp(np.arange(a, b), r["tdev"][-1], ds)
        f2 = fe.copy(); f2[a:b] *= 2 ** (corr / 1200)
        w, t = take(np.cumsum(f2) / SR)
        N = 8 * P
        st = np.arange(0, len(w) - N, 2 * P)
        if len(st) >= 2:
            S = np.abs(np.fft.rfft(w[st[:, None] + np.arange(N)] * np.hanning(N + 1)[:N], axis=1)) ** 2 / N ** 2
            tc = t[st + N // 2]
            fc = f2[tc.astype(int)]
            nk = P // 2 - 1
            E = S[:, 4:4 + 8 * nk].reshape(len(st), nk, 8)        # bins 8k-4 .. 8k+3 of harmonic k
            har = E[:, :, 2:7].sum(2)                             # 8k +- 2: Hann main lobe
            rest = (E[:, :, 0] + E[:, :, 1] + E[:, :, 7]) * 8 / 3
            inband = (np.arange(1, nk + 1) * fc[:, None] < 5000)
            r["R"].append(np.sum(rest * inband, 1) / np.maximum(np.sum(har * inband, 1), 1e-14))
            r["A"].append(har); r["tA"].append(tc); r["fA"].append(fc)
        c = np.cumsum(np.concatenate([[0], w ** 2]))
        hs = np.arange(0, len(w) - P, P // 4)
        l = 10 * np.log10(np.maximum((c[hs + P] - c[hs]) / P, 1e-10))
        k = max(5, int(0.06 * np.mean(fe[a:b]) * 4) | 1)
        r["lev"].append(l - uniform_filter1d(l, k, mode="nearest")); r["tl"].append(t[hs + P // 2]); r["seg"].append(si)
    for k in ("dev", "tdev", "R", "tA", "fA", "lev", "tl"):
        r[k] = np.concatenate(r[k]) if r[k] else np.zeros(0)
    r["A"] = np.concatenate(r["A"]) if r["A"] else np.zeros((0, P // 2 - 1))
    return r


MELF = None


def mel_spec(y):
    global MELF
    N, hop = 2048, 512
    y = np.pad(y, N // 2)
    st = np.arange(0, len(y) - N, hop)
    S = np.abs(np.fft.rfft(y[st[:, None] + np.arange(N)] * np.hanning(N), axis=1)) ** 2
    if MELF is None:
        f = np.fft.rfftfreq(N, 1 / SR)
        mel = lambda h: 2595 * np.log10(1 + h / 700)
        e = 700 * (10 ** (np.linspace(mel(60), mel(16000), 66) / 2595) - 1)
        MELF = np.maximum(0, np.minimum((f - e[:-2, None]) / (e[1:-1] - e[:-2])[:, None], (e[2:, None] - f) / (e[2:] - e[1:-1])[:, None]))
        MELF /= np.maximum(MELF.sum(1, keepdims=True), 1e-9)
    return S @ MELF.T / N


def burst(y, lo, hi):
    """Peak envelope in 0.5 ms bins (dB) of a high band: a discontinuity stands out there."""
    e = np.abs(brickwall(y, lo, hi))
    m = len(e) // 24
    return 20 * np.log10(e[:m * 24].reshape(m, 24).max(1) + 1e-7)


def level(y, ms=20):
    k = int(ms * SR / 1000)
    return 10 * np.log10(uniform_filter1d(y ** 2, k)[::240] + 1e-9)


def features(c, b, y, excess):
    """Everything measured on one signal (the shifter output, or the ideal output, or the input)."""
    r = b["ratio"][np.maximum(np.arange(len(b["ratio"])) - max(0, excess), 0)]
    ys = y if y.ndim == 2 else y[:, None]
    m = ys[:, 0]
    out = dict(hv=None)
    if b["measure"].any():
        fe = b["ftrue"] * r
        segs = segments(b["measure"], fe)
        out["hv"] = harmonic_view(m, fe, segs)
    out["mel"] = mel_spec(m)
    out["b1"], out["b2"] = burst(m, 5000, 20000), burst(m, 2000, 5000)
    out["lev"] = level(m)
    n = len(m) // 2400 * 2400
    F = m[:n].reshape(-1, 2400)
    out["crest"] = 20 * np.log10((np.abs(F).max(1) + 1e-9) / (np.sqrt(np.mean(F ** 2, 1)) + 1e-9))
    out["frms"] = np.sqrt(np.mean(F ** 2, 1))
    if ys.shape[1] == 2:
        N = 2048
        st = np.arange(0, len(m) - N, 1024)
        X = [np.fft.rfft(ys[st[:, None] + np.arange(N), i] * np.hanning(N), axis=1)[:, 4:340] for i in (0, 1)]
        g = lambda z: z.reshape(len(st), 42, 8).sum(2)
        l, rr, x = g(np.abs(X[0]) ** 2), g(np.abs(X[1]) ** 2), g(X[0] * np.conj(X[1]))
        out["st"] = (l, rr, x)
    return out


def reference_f0(x, ann):
    """f0 of a real recording: the annotation gives the octave and the voicing, the phase-warped tracker the precise value."""
    n = len(x)
    t = np.arange(n) / SR
    v = np.interp(t, ann[:, 0], (ann[:, 1] > 0).astype(float)) > .99
    ok = ann[:, 1] > 0
    f = np.interp(t, ann[ok, 0], ann[ok, 1])
    f = uniform_filter1d(f, 960)
    for _ in range(4):
        hv = harmonic_view(x, f, segments(v, f, 6, 0.0))
        if len(hv["dev"]) == 0:
            break
        d = np.interp(np.arange(n), hv["tdev"], np.clip(uniform_filter1d(hv["dev"], 3), -100, 100))
        f = f * 2 ** (np.where(v, d, 0) / 1200)
        f = uniform_filter1d(f, 240)
    return f, v
