#!/usr/bin/env python3
"""Pitch detector against real solo singing with annotated f0.

Default: the four vocadito excerpts in tests/data (origin and licence: tests/data/SOURCES.md) as a regression test, exit code 1 on a miss.
    python3 tests/real_voice_pitch.py [--dump path/to/pitchdump]        (compiles tools/pitchdump.cpp with $CXX or c++ if not given)
Full data set, not part of the repository:
    python3 tests/real_voice_pitch.py --vocadito DIR --split split.json --half tune
Needs numpy, scipy, soundfile.

Figures (estimates are compared at the instant given by lagSamples()):
  gross/ref   share of hops, voiced in both, that are > 50 cents off the refined reference; octave: > 500 cents off
  gross/ann   the same against the annotation itself
  recall      share of annotated voiced time that the detector calls voiced;  alarm: share of annotated unvoiced time called voiced
  med, p95    absolute deviation in cents from the refined reference, med/ann from the annotation
  onset       real delay (lag included) from an annotated onset to the first estimate within 80 cents, ms: median / 90th percentile
  tail        share of the last 60 ms before annotated note ends that is called voiced
  jumps       hop-to-hop steps > 80 cents while voiced where the annotation has none, per minute of voice;  glitch: out and back within 5 hops
The refined reference is an offline, zero-delay correlation at the full rate, searched within +-1.2 semitones of the annotation.
"""
import argparse, json, os, subprocess, sys, tempfile
import numpy as np
import scipy.signal as ss
import soundfile as sf

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
# excerpt: voice type
EXCERPTS = {
    "song_female_high": dict(voice="soprano"),
    "song_female":      dict(voice="soprano"),
    "song_male":        dict(voice="altoTenor"),
    "song_male_low":    dict(voice="lowMale"),
}
# Targets for every excerpt. A miss listed in KNOWN is printed as SHORTFALL and only fails if it gets worse than the bound given there.
LIMITS = dict(gross=1.0, octave=0.3, recall=90.0, alarm=15.0, med=6.0)
KNOWN = {("song_female_high", "alarm"): 40.0,     # mostly ringing after note ends, which is periodic but not annotated as voice
         ("song_male", "alarm"): 20.0}


def build_dump():
    exe = os.path.join(tempfile.mkdtemp(prefix="ovtpitch"), "pitchdump")
    subprocess.check_call([os.environ.get("CXX", "c++"), "-std=c++20", "-O2", os.path.join(ROOT, "tools/pitchdump.cpp"),
                           os.path.join(ROOT, "dsp/pitch/PitchDetector.cpp"), "-o", exe])
    return exe


def detect(exe, x, fs, voice, tracking):
    raw = subprocess.run([exe, str(fs), voice, str(tracking)], input=x.astype(np.float32).tobytes(), stdout=subprocess.PIPE, check=True).stdout
    a = np.frombuffer(raw, np.float32).reshape(-1, 3).astype(float)
    return dict(lag=int(a[0, 0]), hop=int(a[0, 1]), n=a[1:, 0], hz=a[1:, 1], conf=a[1:, 2])


def refine(x, fs, t, f):
    """Reference f0 and periodicity at the annotated times (nan where the search fails)."""
    y = ss.sosfiltfilt(ss.butter(2, [50, 4000], "bandpass", fs=fs, output="sos"), x)
    ref, per = np.full(len(t), np.nan), np.zeros(len(t))
    for i in np.flatnonzero(f > 0):
        T = fs / f[i]
        lags = np.arange(int(T * 0.933) - 2, int(T * 1.072) + 3)
        w = np.hanning(int(2 * T) | 1)
        mid = int(round(t[i] * fs))
        # window over n with the pair (n, n - lag) centred on `mid`: use the middle lag, the rest is half a lag step
        n = np.arange(len(w)) - len(w) // 2 + mid + int(round(T / 2))
        if n[0] - lags[-1] < 0 or n[-1] >= len(y):
            continue
        a = y[n]
        b = y[n[None, :] - lags[:, None]]
        c = (b * (a * w)).sum(1) / np.sqrt((w * a * a).sum() * (b * b * w).sum(1) + 1e-20)
        k = 1 + int(np.argmax(c[1:-1]))
        if k in (1, len(c) - 2):
            continue
        d = c[k - 1] - 2 * c[k] + c[k + 1]
        ref[i] = fs / (lags[k] + 0.5 * (c[k - 1] - c[k + 1]) / d)
        per[i] = c[k]
    return ref, per


def cents(a, b):
    return 1200 * np.log2(a / b)


def step_of(t):
    return (t[-1] - t[0]) / (len(t) - 1)     # over the whole clip: the times in tests/data are rounded to 0.1 ms


def pick(t, v, at):
    return v[np.clip(np.rint((at - t[0]) / step_of(t)).astype(int), 0, len(v) - 1)]


def measure(x, fs, t, ann, ref, d):
    at = (d["n"] - d["lag"]) / fs
    ok = (at >= t[0]) & (at <= t[-1])
    n, at, hz = d["n"][ok], at[ok], d["hz"][ok]
    a, r = pick(t, ann, at), pick(t, ref, at)
    vo, va = hz > 0, a > 0
    m = dict(hops=len(at), va=va.sum(), ua=(~va).sum(), hit=(vo & va).sum(), fa=(vo & ~va).sum())
    both = vo & va
    ea = np.abs(cents(hz[both], a[both]))
    has = both & np.isfinite(r)
    er = np.abs(cents(hz[has], r[has]))
    m.update(ea=ea, er=er)
    # onsets / ends of the annotation: at least 60 ms pause outside, 100 ms voice inside
    step = step_of(t)
    v = ann > 0
    edge = np.flatnonzero(np.diff(v.astype(int)))
    k60, k100 = int(0.06 / step), int(0.1 / step)
    on = [e + 1 for e in edge if v[e + 1] and e >= k60 and not v[e - k60:e + 1].any() and v[e + 1:e + 1 + k100].all()]
    off = [e for e in edge if v[e] and e + k60 < len(v) and not v[e + 1:e + 1 + k60].any() and v[max(0, e - k100):e + 1].all()]
    delay = []
    real = n / fs
    for o in on:
        s = np.flatnonzero((real >= t[o] - 0.02) & (real < t[o] + 0.15) & vo)
        # the annotation at the time of the estimate, but never before the onset
        good = [q for q in s if abs(cents(hz[q], pick(t, ann, np.array([max(at[q], t[o] + 0.003)]))[0] or 1e-3)) < 80]
        delay.append((real[good[0]] - t[o]) * 1000 if good else 150.0)
    m["delay"] = np.array(delay)
    tail = np.zeros(len(at), bool)
    for o in off:
        tail |= (at > t[o] - 0.06) & (at <= t[o])
    m["tail"], m["tailhit"] = tail.sum(), (tail & vo).sum()
    # jumps
    pair = vo[1:] & vo[:-1]
    c = np.zeros(len(hz) - 1)
    c[pair] = cents(hz[1:][pair], hz[:-1][pair])
    big = np.flatnonzero(np.abs(c) > 80)
    jumps = 0
    for b in big:
        w = ann[max(0, int((at[b] - 0.012 - t[0]) / step)):int((at[b] + 0.012 - t[0]) / step) + 2]
        w = w[w > 0]
        if not (len(w) > 1 and abs(cents(w.max(), w.min())) > 80):
            jumps += 1
    m["jumps"] = jumps
    m["glitch"] = sum(1 for i, b in enumerate(big[:-1]) if big[i + 1] - b <= 5 and abs(c[b:big[i + 1] + 1].sum()) < 40)
    m["voicedmin"] = vo.sum() * d["hop"] / fs / 60
    return m


def total(ms):
    s = lambda k: sum(m[k] for m in ms)
    er, ea, de = (np.concatenate([m[k] for m in ms]) for k in ("er", "ea", "delay"))
    q = lambda v, p: float(np.percentile(v, p)) if len(v) else 0.0
    return dict(gross=100 * np.mean(er > 50), octave=100 * np.mean(er > 500), gross_ann=100 * np.mean(ea > 50), recall=100 * s("hit") / s("va"),
                alarm=100 * s("fa") / max(1, s("ua")), med=q(er, 50), p95=q(er, 95), med_ann=q(ea, 50), on50=q(de, 50), on90=q(de, 90),
                tail=100 * s("tailhit") / max(1, s("tail")), jumps=s("jumps") / s("voicedmin"), glitch=s("glitch") / s("voicedmin"))


HEAD = f"{'':28s} {'gross/ref':>9s} {'octave':>7s} {'gross/ann':>9s} {'recall':>7s} {'alarm':>6s} {'med':>5s} {'p95':>5s} {'med/ann':>7s} {'onset 50/90':>12s} {'tail':>5s} {'jumps':>6s} {'glitch':>6s}"


def line(name, r):
    return (f"{name:28s} {r['gross']:9.2f} {r['octave']:7.2f} {r['gross_ann']:9.2f} {r['recall']:7.1f} {r['alarm']:6.1f} {r['med']:5.1f} {r['p95']:5.1f} "
            f"{r['med_ann']:7.1f} {r['on50']:6.1f}/{r['on90']:5.1f} {r['tail']:5.1f} {r['jumps']:6.1f} {r['glitch']:6.1f}")


def main():
    p = argparse.ArgumentParser()
    p.add_argument("--dump"); p.add_argument("--tracking", type=float, default=0.5)
    p.add_argument("--vocadito"); p.add_argument("--split"); p.add_argument("--half", default="tune")
    p.add_argument("--voice", help="use this voice type for every clip"); p.add_argument("--clips", action="store_true"); p.add_argument("--cache")
    a = p.parse_args()
    exe = a.dump or build_dump()
    clips = []
    if a.vocadito:
        for k, c in json.load(open(a.split)).items():
            if c["half"] == a.half:
                clips.append((k, c["voice"], f"{a.vocadito}/Audio/vocadito_{k}.wav", f"{a.vocadito}/Annotations/F0/vocadito_{k}_f0.csv"))
    else:
        for k, c in EXCERPTS.items():
            clips.append((k, c["voice"], f"{ROOT}/tests/data/{k}.flac", f"{ROOT}/tests/data/{k}.f0.csv"))
    groups, failed = {}, 0
    print(HEAD)
    for name, voice, wav, csv in clips:
        voice = a.voice or voice
        x, fs = sf.read(wav)
        tf = np.loadtxt(csv, delimiter=",")
        t, ann = tf[:, 0], tf[:, 1]
        c = f"{a.cache}/{name}.npy" if a.cache else None
        if c and os.path.exists(c):
            ref = np.load(c)
        else:
            ref, _ = refine(x, fs, t, ann)
            if c:
                np.save(c, ref)
        d = detect(exe, x, fs, voice, a.tracking)
        m = measure(x, fs, t, ann, ref, d)
        groups.setdefault(voice, []).append(m)
        r = total([m])
        if a.clips or not a.vocadito:
            print(line(f"{name} ({voice})", r))
        if not a.vocadito:
            for k, lim in LIMITS.items():
                if (r[k] < lim) if k == "recall" else (r[k] > lim):
                    known = r[k] <= KNOWN.get((name, k), -1)
                    failed += not known
                    print(f"  {'SHORTFALL' if known else 'FAIL'}: {name}: {k} {r[k]:.2f}, target {lim}")
    for v, ms in groups.items():
        print(line(f"{v} [{len(ms)} clips]", total(ms)))
    print(line("all", total([m for ms in groups.values() for m in ms])))
    if not a.vocadito:
        print("FAILED" if failed else "PASSED")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
