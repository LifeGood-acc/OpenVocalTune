"""Synthetic singing with exact ground truth, plus the ideal ("oracle") pitch-shifted rendering of the same take.

Voiced part: additive synthesis of an LF glottal source through a time-varying all-pole vocal tract. Because every harmonic is
rendered explicitly, there is no aliasing, f0(t) is exact, and the ideal result of "shift by ratio, move formants by
formantRatio" can be rendered from the same envelope: harmonic k sits at k*f0*ratio with amplitude E(k*f0*ratio/formantRatio),
where E is the spectral envelope of the unshifted voice. Aspiration, breath and consonants are filtered noise.
"""
import numpy as np
from scipy.optimize import brentq
from scipy.signal import butter, sosfilt, fftconvolve

SR = 48000
CTRL = 48  # control interval (1 ms) of the harmonic envelopes

VOWELS = {  # F1..F5 of a male tract, bandwidths follow
    "a": (700, 1150, 2500, 3400, 4400), "e": (430, 1900, 2550, 3450, 4400), "i": (290, 2150, 2900, 3500, 4450),
    "o": (440, 820, 2450, 3300, 4300), "u": (320, 740, 2250, 3250, 4300),
}
VOICES = {  # f0 of the steady vowels, tract scale, LF Rd, range type for setVoiceType
    "soprano": dict(f0=440.0, tract=1.18, Rd=1.5, vt=0, base=69), "alto": dict(f0=233.1, tract=1.12, Rd=1.3, vt=1, base=58),
    "tenor": dict(f0=146.8, tract=1.0, Rd=1.0, vt=1, base=50), "bass": dict(f0=82.4, tract=0.94, Rd=0.8, vt=2, base=41),
}
LOWEST = {0: 160.0, 1: 95.0, 2: 60.0, 3: 75.0, 4: 30.0}


def lf_harmonics(Rd, n=8192):
    """Complex Fourier coefficients of one period of the LF glottal flow derivative (index = harmonic number)."""
    Ra, Rk = (-1 + 4.8 * Rd) / 100, (22.4 + 11.8 * Rd) / 100
    Rg = Rk / (4 * (0.11 * Rd / (0.5 + 1.2 * Rk) - Ra))
    tp = 1 / (2 * Rg)
    te, ta = tp * (1 + Rk), Ra * 0.35        # shorter return phase: a sung, not spoken, HF level
    wg = np.pi / tp
    eps = brentq(lambda e: e * ta - 1 + np.exp(-e * (1 - te)), 1e-3 + 1 / ta * 0.2, 2 / ta)
    t = np.arange(n) / n

    def wave(a):
        e0 = -1 / (np.exp(a * te) * np.sin(wg * te))
        return np.where(t < te, e0 * np.exp(a * t) * np.sin(wg * t),
                        -(np.exp(-eps * (t - te)) - np.exp(-eps * (1 - te))) / (eps * ta))
    a = brentq(lambda a: wave(a).sum(), -50, 80)
    return np.fft.rfft(wave(a))[:2048] / n * 2


def tract(f, F, B):
    """f [..., K], F [..., 5] -> complex transfer function. Fixed poles above F5 keep the HF level realistic."""
    s = 1j * f[..., None]
    F = np.concatenate([F, np.broadcast_to(np.arange(5500., 22000., 1000.), F.shape[:-1] + (17,))], -1)[..., None, :]
    B = np.concatenate([B, 250 + 0.06 * np.arange(5500., 22000., 1000.)])
    # the missing poles above 22 kHz (spacing 1 kHz) contribute exp(f^2 / (22 kHz * 1 kHz)); without it 12 kHz would be 50 dB too low
    return np.prod(F ** 2 / (F ** 2 + s * B + s * s), -1) * np.exp(np.minimum(f, 19000.0) ** 2 / 22e6)


def lp_noise(rng, n, fc, sd):
    m = int(n * fc * 2 / SR) + 8
    x = np.interp(np.arange(n) * (fc * 2 / SR), np.arange(m), rng.standard_normal(m))
    return x * sd / 0.82


def formant_track(vowels, n, scale, xfade=0.12):
    """vowels: list of (start_s, name) -> [n_ctrl, 5]"""
    tc = np.arange(0, n + CTRL, CTRL) / SR
    F = np.tile(np.array(VOWELS[vowels[0][1]], float), (len(tc), 1))
    for st, v in vowels[1:]:
        w = np.clip((tc - st) / xfade + 0.5, 0, 1)[:, None]
        w = w * w * (3 - 2 * w)
        F = F * (1 - w) + np.array(VOWELS[v], float) * w
    return F * scale


BW = np.array([70., 90., 130., 180., 220.])


def voiced(f0, ratio, fratio, amp, Ftrack, coef):
    """Additive rendering; f0 (true, with jitter), ratio, fratio, amp per sample."""
    n = len(f0)
    ci = np.minimum(np.arange(0, n + CTRL, CTRL), n - 1)
    fo = (f0 * ratio)[ci]
    fr = np.broadcast_to(fratio, n)[ci]
    r = ratio[ci]
    ph = np.exp(1j * 2 * np.pi * np.cumsum(f0 * ratio) / SR)
    K = int(min(18000 / max(20.0, fo.min()), 420))
    logc = np.log(np.abs(coef[1:]) + 1e-12)
    pc = coef[1:] / np.abs(coef[1:])
    lk = np.log(np.arange(1, len(coef)))
    idx, w = np.divmod(np.arange(n), CTRL)
    w = w / CTRL
    out = np.zeros(n)
    rot = np.ones(n, complex)
    ks = np.arange(1, K + 1)
    fk = fo[:, None] * ks
    H = np.empty(fk.shape, complex)
    for a in range(0, len(fo), 512):
        H[a:a + 512] = tract(fk[a:a + 512] / fr[a:a + 512, None], Ftrack[:len(fo)][a:a + 512], BW)
    C = np.exp(np.interp(np.log(np.maximum(ks * (r / fr)[:, None], 1.0)), lk, logc)) * pc[:K]
    Z = C * H * np.clip((18000 - fk) / 2000, 0, 1)
    for k in range(K):
        rot = rot * ph
        z = Z[:, k]
        if np.abs(z).max() < 1e-7:
            continue
        zi = z[idx] * (1 - w) + z[idx + 1] * w
        out += zi.real * rot.real - zi.imag * rot.imag
    return out * amp


def filtered_noise(noise, Ftrack, fratio, tilt_hz=500.0):
    """Noise through the vocal tract (weighted overlap-add, 1 ms formant grid sampled every 4 ms)."""
    N, hop = 768, 192
    win = np.sqrt(np.hanning(N + 1)[:N])
    n = len(noise)
    x = np.pad(noise, (N, 2 * N))
    f = np.fft.rfftfreq(N, 1 / SR)
    st = np.arange(0, n + N, hop)
    fr = np.broadcast_to(fratio, n)
    ctr = np.clip(st - N // 2, 0, n - 1)
    H = np.abs(tract(f[None] / fr[ctr][:, None], Ftrack[np.minimum(ctr // CTRL, len(Ftrack) - 1)], BW * 1.5))
    H = np.minimum(H, 30) * (f / (f + tilt_hz)) * (1 + (f / 3500) ** 1.6) * np.clip((19000 - f) / 2000, 0, 1)
    X = np.fft.rfft(x[st[:, None] + np.arange(N)] * win) * H
    y = np.fft.irfft(X, N) * win
    out = np.zeros(len(x))
    for i, s in enumerate(st):
        out[s:s + N] += y[i]
    return out[N:N + n] / 2


def band_noise(rng, n, lo, hi):
    return sosfilt(butter(3, [lo, hi], "bandpass", fs=SR, output="sos"), rng.standard_normal(n))


class Take:
    """A performance: everything needed to render the voice at any ratio / formantRatio trajectory."""

    def __init__(self, voice, n, seed, jitter=0.0, shimmer=0.0, asp_db=-120.0):
        v = VOICES[voice]
        self.voice, self.n, self.v = voice, n, v
        self.rng = np.random.default_rng(seed)
        self.coef = lf_harmonics(v["Rd"])
        self.f0 = np.full(n, v["f0"])        # smooth f0: what an ideal detector reports
        self.vamp = np.ones(n)               # voiced amplitude
        self.is_voiced = np.ones(n, bool)
        self.F = formant_track([(0, "a")], n, v["tract"])
        self.jit = 1 + lp_noise(self.rng, n, v["f0"] / 2, jitter)
        self.shim = 1 + lp_noise(self.rng, n, v["f0"] / 2, shimmer)
        self.asp_db = asp_db
        self.fixed = np.zeros(n)             # consonants and breath: identical in input and oracle
        self.noise_seed = seed + 7919
        self.target = None
        self.rir = None
        self.gain = None

    def render(self, ratio=1.0, fratio=1.0, noise_seed=None):
        n = self.n
        ratio = np.broadcast_to(np.asarray(ratio, float), n)
        fratio = np.broadcast_to(np.asarray(fratio, float), n)
        ft = self.f0 * self.jit
        x = voiced(ft, ratio, fratio, self.vamp * self.shim, self.F, self.coef)
        if self.asp_db > -100:
            rng = np.random.default_rng(self.noise_seed if noise_seed is None else noise_seed)
            nz = filtered_noise(rng.standard_normal(n), self.F, fratio)
            p = 2 * np.pi * np.cumsum(ft * ratio) / SR
            nz *= self.vamp * (0.55 + 0.45 * np.cos(p + 0.6))
            if self.gain is None:            # fix levels once, from the unshifted voice
                ref = voiced(ft, np.ones(n), np.ones(n), self.vamp * self.shim, self.F, self.coef)
                self.nzg = np.sqrt(np.mean(ref ** 2) / np.mean(nz ** 2)) * 10 ** (self.asp_db / 20)
            x = x + nz * self.nzg
        if self.gain is None:
            if np.any(self.vamp > 0):
                xr = voiced(ft, np.ones(n), np.ones(n), self.vamp * self.shim, self.F, self.coef)
                self.gain = min(0.12 / np.sqrt(np.mean(xr[self.vamp > 0.3] ** 2)), 0.8 / np.abs(xr).max())
            else:
                self.gain = 1.0
        y = x * self.gain + self.fixed
        if self.rir is not None:
            y = fftconvolve(y, self.rir)[:n]
        return y


def steady(voice, seed, dur=2.0, natural=False, breathy=False, f0=None):
    n = int(dur * SR)
    t = np.arange(n) / SR
    tk = Take(voice, n, seed, *((0.004, 0.03, -27.0) if natural else (0.0, 0.0, -120.0)))
    if breathy:                              # lax glottis and aspiration 12 dB below the voiced part
        tk.coef, tk.asp_db = lf_harmonics(2.3), -12.0
    tk.F = formant_track([(0, "a"), (dur * .22, "e"), (dur * .42, "i"), (dur * .62, "o"), (dur * .82, "u")], n, tk.v["tract"])
    if natural:
        ph = seed * 1.7
        cents = 45 * np.sin(2 * np.pi * 5.6 * t + ph) * np.clip(t / 0.4, 0, 1) + 15 * np.sin(2 * np.pi * 0.7 * t + ph)
        tk.vamp = 1 + 0.12 * np.sin(2 * np.pi * 5.6 * t + ph + 1)
    else:
        cents = 6 * np.sin(2 * np.pi * 1.1 * t)
    tk.f0 = (f0 or tk.v["f0"]) * 2 ** (cents / 1200)
    fade = np.clip(np.minimum(t, t[::-1]) / 0.03, 0, 1)
    tk.vamp = tk.vamp * fade * fade * (3 - 2 * fade)
    return tk


# (note offset in st, seconds, vowel, consonant before it: s=sibilant, t=plosive, h=breath, ''=legato)
PHRASE = [(0, .42, "a", "h"), (2, .30, "e", ""), (4, .55, "i", "s"), (7, .30, "o", ""), (5, .22, "a", "t"), (4, .20, "e", ""),
          (2, .25, "i", ""), (12, .50, "a", "s"), (0, .75, "o", "h")]


def phrase(voice, seed):
    v = VOICES[voice]
    rng = np.random.default_rng(seed)
    gaps = {"h": .20, "s": .13, "t": .09, "": 0.0}
    dur = 0.1 + sum(d + gaps[c] for _, d, _, c in PHRASE) + 0.1
    n = int(dur * SR)
    tk = Take(voice, n, seed, 0.004, 0.03, -27.0)
    midi, tgt, amp, vow = np.zeros(n), np.zeros(n), np.zeros(n), []
    fixed = np.zeros(n)
    pos, prev = 0.1, None
    for off, d, vw, c in PHRASE:
        note = v["base"] + off
        g = gaps[c]
        if g:
            a, b = int(pos * SR), int((pos + g) * SR)
            m = b - a
            e = np.sin(np.pi * np.clip(np.arange(m) / m, 0, 1)) ** 0.7
            if c == "s":
                fixed[a:b] += band_noise(rng, m, 4800, 11000) * e * 0.05
            elif c == "h":
                br = filtered_noise(rng.standard_normal(m), formant_track([(0, "a")], m, v["tract"]), 1.0)
                fixed[a:b] += br / np.std(br) * e * 0.012
            else:
                k = np.exp(-np.clip(np.arange(m) - int(.05 * SR), 0, None) / 300.0) * (np.arange(m) >= int(.05 * SR))
                fixed[a:b] += band_noise(rng, m, 1500, 7000) * k * 0.09
        pos += g
        a, b = int(pos * SR), int((pos + d) * SR)
        tt = np.arange(b - a) / SR
        err = rng.uniform(-45, 45) / 100
        drift = rng.uniform(-.25, .25) * tt / d
        line = note + err + drift + 0.35 * np.sin(2 * np.pi * 5.5 * tt) * np.clip((tt - .2) / .15, 0, 1)
        if g:                                                  # scoop into the note
            line -= rng.uniform(.6, 1.8) * np.exp(-tt / 0.035)
        else:                                                  # legato note jump within ~35 ms
            line += (prev - line[0]) * np.exp(-(tt / 0.018) ** 1.5)
        midi[a:b], tgt[a:b], prev = line, note, line[-1]
        e = np.ones(b - a)
        if g:
            e *= np.clip(tt / .015, 0, 1)
        nxt = PHRASE.index((off, d, vw, c)) + 1
        if nxt == len(PHRASE) or gaps[PHRASE[nxt][3]]:
            e *= np.clip((d - tt) / .035, 0, 1)
        amp[a:b] = e * e * (3 - 2 * e) * rng.uniform(.75, 1.0)
        vow.append((pos, vw))
        pos += d
    voicedm = midi > 0
    amp = np.where(voicedm, np.maximum(amp, 0), 0)
    # hold pitch through gaps so that the phase stays defined
    i = np.where(voicedm, np.arange(n), 0)
    np.maximum.accumulate(i, out=i)
    midi = np.where(midi[i] > 0, midi[i], v["base"])
    sm = np.ones(97) / 97                                      # 2 ms, removes corners in amplitude
    amp = np.convolve(amp, sm, "same")
    tk.f0 = 440 * 2 ** ((midi - 69) / 12)
    tk.vamp, tk.fixed, tk.target = amp, fixed, np.where(voicedm, tgt, 0)
    tk.is_voiced = voicedm & (amp > 0.03)
    tk.F = formant_track(vow, n, v["tract"], 0.06)
    return tk


def corrected_ratio(tk, retune_ms):
    """What a pitch corrector would ask for: the correction glides to the target with time constant retune_ms (0 = instant)."""
    midi = 69 + 12 * np.log2(tk.f0 / 440)
    want = np.where(tk.is_voiced, tk.target - midi, 0.0)
    if retune_ms <= 0:
        a_v = 1.0
    else:
        a_v = 1 - np.exp(-1000 / (retune_ms * SR))
    a_u = 1 - np.exp(-1000 / (15.0 * SR))
    c, y = 0.0, np.empty(tk.n)
    vo = tk.is_voiced
    for i in range(tk.n):
        c += (want[i] - c) * (a_v if vo[i] else a_u)
        y[i] = c
    return 2 ** (y / 12)


def reverb_ir(seed, rt=0.45, wet_db=-13.0):
    rng = np.random.default_rng(seed)
    n = int(rt * SR)
    h = rng.standard_normal(n) * 10 ** (-3 * np.arange(n) / n)
    h[:int(.008 * SR)] = 0
    h = sosfilt(butter(2, [200, 6000], "bandpass", fs=SR, output="sos"), h)
    h *= 10 ** (wet_db / 20) / np.sqrt(np.sum(h ** 2))
    h[0] = 1.0
    return h
