"""Turns two feature sets (output under test, ideal output) into the judged numbers of one case."""
import numpy as np
from scipy.ndimage import maximum_filter1d, uniform_filter1d

import analysis as an

SR = an.SR
CAP = dict(pitch=100.0, p95=200.0, jit=100.0, gross=1.0, resid=0.0, form=20.0, mel=20.0, clicks=400.0, rough=12.0, crest=12.0,
           hf=30.0, lvl=30.0, ild=20.0, icc=1.0, null=0.0)          # worst value; used when a metric cannot be measured any more


def rms_excess(a, b):
    return float(np.sqrt(max(0.0, np.mean(a ** 2) - np.mean(b ** 2)))) if len(a) and len(b) else np.nan


def clicks(o, r, x, sig_rms, thr, floor_db):
    """Bursts that stick out of the ideal output AND of the input within +-10 ms. Severity: summed dB per second."""
    n = min(len(o), len(r), len(x))
    ref = maximum_filter1d(np.maximum(r[:n], x[:n]), 41)
    ex = o[:n] - np.maximum(ref, 20 * np.log10(sig_rms) + floor_db)
    hit = np.flatnonzero(ex > thr)
    sev, last, cur, pos = 0.0, -99, 0.0, []
    for h in hit:
        if h - last > 10:
            sev += cur; cur = 0.0; pos.append(h * 24 / SR)
        cur = max(cur, ex[h] - thr + 3); last = h
    return (sev + cur) / (n * 24 / SR), pos


def compare(c, b, y, f, ref, fin, excess=0):
    """c case, b stimulus, y aligned output, f its features, ref features of the ideal output, fin features of the input."""
    m = {}
    real = c["stim"] == "real"
    x = b["x"]
    if c["group"] == "unity":
        g = slice(480, len(y) - 480)
        m["null"] = float(min(0.0, 10 * np.log10(np.sum((y[g] - x[g]) ** 2) / np.sum(x[g] ** 2) + 1e-14)))
    h, hr = f["hv"], ref["hv"]
    if h is not None:
        if len(h["dev"]) < 5 or len(hr["dev"]) < 5:
            m.update(pitch=CAP["pitch"], p95=CAP["p95"], jit=CAP["jit"], gross=1.0, resid=0.0, form=CAP["form"], rough=CAP["rough"])
        else:
            dr = np.interp(h["tdev"], hr["tdev"], hr["dev"])
            if real:            # the reference is the input itself, which is `ratio` away from the target
                r = b["ratio"][np.maximum(h["tdev"].astype(int) - max(0, excess), 0)]
                dr = np.interp(h["tdev"], fin["hv"]["tdev"], fin["hv"]["dev"])
            d = h["dev"] - dr
            m["pitch"] = float(abs(np.median(d)))
            m["p95"] = float(np.percentile(np.abs(d), 95))
            m["gross"] = float(np.mean(np.abs(d) > 50))
            hp = lambda v: v - uniform_filter1d(v, 15)
            m["jit"] = rms_excess(np.clip(hp(h["dev"]), -100, 100), np.clip(hp(fin["hv"]["dev"] if real else hr["dev"]), -100, 100))
            src = fin["hv"] if real else hr
            Rr = np.interp(h["tA"], src["tA"], src["R"])
            sel = Rr <= max(np.quantile(Rr, .6), 10 ** -3.5)
            m["resid"] = float(10 * np.log10(np.clip(np.mean(np.clip(h["R"][sel] - Rr[sel], 0, 1)), 1e-6, 1)))
            m["rough"] = rms_excess(np.clip(h["lev"], -12, 12), np.clip(src["lev"], -12, 12))
            if not real:
                m["form"] = formant_error(h, hr)
    # everything below: broadband
    n = min(len(f["mel"]), len(ref["mel"]))
    a, r = f["mel"][:n], ref["mel"][:n]
    fl = r.max() * 1e-6
    if real:                    # no ideal output exists: smooth out the harmonics, compare the time-averaged envelope
        a, r = [np.stack([uniform_filter1d(z[i:i + 24].mean(0), 5) for i in range(0, n - 23, 12)]) for z in (a, r)]
    act = np.maximum(a, r) > fl
    m["mel"] = float(np.mean(np.abs(10 * np.log10((a + fl) / (r + fl)))[act]))
    bands = [(37, 46), (46, 55), (55, 62)]                                      # about 5-8, 8-12, 12-16 kHz
    m["hf"] = float(np.mean([abs(10 * np.log10((a[:, i:j].sum() + fl) / (r[:, i:j].sum() + fl))) for i, j in bands]))
    rms = np.sqrt(np.mean(x ** 2))
    s1, p1 = clicks(f["b1"], ref["b1"], fin["b1"], rms, 8, -45)
    s2, p2 = clicks(f["b2"], ref["b2"], fin["b2"], rms, 10, -35)
    m["clicks"], m["_clicks_at"] = s1 + s2, [round(p, 3) for p in sorted(p1 + p2)][:12]
    n = min(len(f["lev"]), len(ref["lev"]))
    q = ref["lev"][:n] > ref["lev"].max() - 30
    d = (f["lev"][:n] - ref["lev"][:n])[q]
    m["gain"] = float(np.median(d))
    m["lvl"] = float(np.percentile(np.abs(d - np.median(d)), 95))
    n = min(len(f["crest"]), len(ref["crest"]))
    q = ref["frms"][:n] > .2 * ref["frms"].max()
    m["crest"] = float(np.median(np.abs(f["crest"][:n] - ref["crest"][:n])[q]))
    if "st" in f:
        l, rr, z = f["st"]; l0, r0, z0 = ref["st"]
        w = (l0 + r0) / np.sum(l0 + r0)
        e = 1e-7 * np.max(l0 + r0)
        m["ild"] = float(np.sum(w * np.minimum(20, np.abs(10 * np.log10((l + e) * (r0 + e) / ((rr + e) * (l0 + e)))))))
        coh = lambda l, r, z: z / np.sqrt(l * r + e * e)
        m["icc"] = float(np.sum(w * np.abs(coh(l, rr, z) - coh(l0, r0, z0))))
    for k, v in m.items():
        if k in CAP and not np.isfinite(v):
            m[k] = CAP[k]
    return m


def formant_error(h, hr):
    """RMS dB difference of the harmonic levels 0.1-5 kHz against the ideal output, level offset removed, ~100 ms averages."""
    idx = np.array([np.argmin(np.abs(h["tA"] - t)) for t in hr["tA"]])
    A, R, fc = h["A"][idx], hr["A"], hr["fA"]
    err, wt = [], []
    s = 4
    for i in range(0, len(R) - s + 1, s):
        a, r = A[i:i + s].mean(0), R[i:i + s].mean(0)
        k = np.arange(1, len(a) + 1) * fc[i:i + s].mean()
        q = (k > 100) & (k < 5000) & (r > r.max() * 1e-4)
        if q.sum() < 2:
            continue
        d = 10 * np.log10((a[q] + r.max() * 1e-6) / (r[q] + r.max() * 1e-6))
        w = (r[q] / r.max()) ** .2                                             # loud harmonics count more, weak ones still count
        d = np.clip(d - np.sum(w * d) / w.sum(), -20, 20)
        err.append(np.sum(w * d * d)); wt.append(w.sum())
    return float(np.sqrt(np.sum(err) / np.sum(wt))) if wt else CAP["form"]
