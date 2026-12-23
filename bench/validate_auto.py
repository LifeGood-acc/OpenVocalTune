#!/usr/bin/env python3
"""AutoSetup against real solo singing (vocadito: annotated f0 and notes; origin and licence: tests/data/SOURCES.md).

    python3 bench/validate_auto.py <test_auto binary> <vocadito directory> [tune|held|all] [-v]

Every clip is measured from several start points (4 s apart, each until ready). The references come from the annotations of the whole
clip. Split by singer: odd singer numbers tune, even ones are held out.
"""
import csv, glob, os, subprocess, sys
from concurrent.futures import ThreadPoolExecutor
import numpy as np
import soundfile as sf

COLS = "start used ready progress low high vrate vcents drift nps breath secs key scale keyconf conf voice tracking retune humanize flex".split()
RANGES = {0: (160, 1400), 1: (95, 900), 2: (60, 550)}
midi = lambda hz: 69 + 12 * np.log2(np.asarray(hz, float) / 440)

# Three published major / minor profiles; a clip has a usable reference key only where all of them agree for both annotators.
PROFILES = [
    ([6.35, 2.23, 3.48, 2.33, 4.38, 4.09, 2.52, 5.19, 2.39, 3.66, 2.29, 2.88], [6.33, 2.68, 3.52, 5.38, 2.60, 3.53, 2.54, 4.75, 3.98, 2.69, 3.34, 3.17]),
    ([.748, .060, .488, .082, .670, .460, .096, .715, .104, .366, .057, .400], [.712, .084, .474, .618, .049, .460, .105, .747, .404, .067, .133, .330]),
    ([.238, .006, .111, .006, .137, .094, .016, .214, .009, .080, .008, .081], [.220, .006, .104, .123, .019, .103, .012, .214, .062, .022, .061, .052])]
MAJOR, MINOR = [0, 2, 4, 5, 7, 9, 11], [0, 2, 3, 5, 7, 8, 10]


def tuning(notes):
    z = np.sum(notes[:, 1] * np.exp(2j * np.pi * notes[:, 0]))
    return np.angle(z) / (2 * np.pi)


def reference_keys(notes):
    pc = np.zeros(12)
    for m, d in notes:
        pc[int(np.floor(m - tuning(notes) + 0.5)) % 12] += d
    out = []
    for maj, mnr in PROFILES:
        s = [np.corrcoef(np.roll(p, k), pc)[0, 1] for p in (maj, mnr) for k in range(12)]
        out.append(int(np.argmax(s)))
    return out


def in_scale(notes, key, minor):
    allowed = {(key + d) % 12 for d in (MINOR if minor else MAJOR)}
    ok = [int(np.floor(m - tuning(notes) + 0.5)) % 12 in allowed for m, _ in notes]
    return float(np.sum(notes[:, 1] * ok) / np.sum(notes[:, 1]))


def vibrato(t, f):
    """Independent of the C++ code: strongest spectral line at 4..8 Hz in 0.6 s windows of the band-passed annotation."""
    dt = np.median(np.diff(t)); n = int(0.6 / dt); amps, rates, total = [], [], 0
    m = np.where(f > 0, midi(np.maximum(f, 1)), np.nan)
    for a in range(0, len(m) - n, max(1, n // 5)):
        y = m[a:a + n]
        if np.isnan(y).any() or np.ptp(np.convolve(y, np.ones(n // 3) / (n // 3), "valid")) > 0.6: continue
        total += 1
        x = np.linspace(-1, 1, n); y = y - np.polyval(np.polyfit(x, y, 2), x)
        w = np.hanning(n); spec = np.abs(np.fft.rfft(y * w, 4096)) * 2 / w.sum(); fr = np.fft.rfftfreq(4096, dt)
        band = (fr > 3.5) & (fr < 8.5); k = np.argmax(np.where(band, spec, 0))
        if spec[k] ** 2 / 2 > 0.5 * np.average(y ** 2, weights=w) and spec[k] > 0.1: amps.append(spec[k]); rates.append(fr[k])
    share = len(amps) / max(total, 1)
    return (100 * np.median(amps), np.median(rates), share, total) if amps else (0, 0, 0, total)


def load(root, i):
    a = np.loadtxt(f"{root}/Annotations/F0/vocadito_{i}_f0.csv", delimiter=",")
    notes = []
    for who in "12":
        n = np.loadtxt(f"{root}/Annotations/Notes/vocadito_{i}_notesA{who}.csv", delimiter=",", ndmin=2)
        notes.append(np.c_[midi(n[:, 1]), n[:, 2]])
    v = midi(a[a[:, 1] > 0, 1])
    return dict(t=a[:, 0], f=a[:, 1], notes=notes, p5=np.percentile(v, 5), p95=np.percentile(v, 95), p1=np.percentile(v, 1), p99=np.percentile(v, 99),
                keys=reference_keys(notes[0]) + reference_keys(notes[1]), vib=vibrato(a[:, 0], a[:, 1]),
                nps=np.mean([len(n) for n in notes]) / (np.sum(a[:, 1] > 0) * np.median(np.diff(a[:, 0]))))


def main():
    exe, root = sys.argv[1:3]
    split = next((a for a in sys.argv[3:] if a in ("tune", "held", "all")), "all"); verbose = "-v" in sys.argv
    singers = {int(r["track_id"]): int(r["singer_id"][1:]) for r in csv.DictReader(open(f"{root}/vocadito_metadata.csv"))}
    ids = [i for i in sorted(singers) if split == "all" or (singers[i] % 2 == 1) == (split == "tune")]

    def run(i):
        x, sr = sf.read(f"{root}/Audio/vocadito_{i}.wav", dtype="float32")
        out = subprocess.run([exe, "--measure", str(sr), "8", "4"], input=x.tobytes(), capture_output=True, check=True).stdout.decode()
        return [dict(zip(COLS, map(float, l.split()))) for l in out.splitlines()]
    with ThreadPoolExecutor(2) as pool:
        results = dict(zip(ids, pool.map(run, ids)))

    rows, clips_same_voice, multi, spread = [], 0, 0, []
    for i in ids:
        ref = load(root, i); rs = [r for r in results[i] if r["ready"]]
        agree = len(set(ref["keys"])) == 1
        for r in rs:
            lo, hi = midi(RANGES[int(r["voice"])])
            est = int(r["key"]) + (12 if r["scale"] == 1 else 0)
            n = np.vstack(ref["notes"])
            rows.append(dict(r, clip=i, fits=ref["p1"] >= lo and ref["p99"] <= hi, narrow=int(r["voice"]), dlow=r["low"] - ref["p5"], dhigh=r["high"] - ref["p95"],
                             agree=agree, right=est == ref["keys"][0], inscale=in_scale(n, est % 12, est >= 12), best=max(in_scale(n, k % 12, k >= 12) for k in range(24)), refscale=in_scale(n, ref["keys"][0] % 12, ref["keys"][0] >= 12),
                             rnps=ref["nps"], rvib=ref["vib"][0], rshare=ref["vib"][2], rrate=ref["vib"][1]))
        if len(rs) > 1:
            multi += 1; clips_same_voice += len({r["voice"] for r in rs}) == 1
            spread.append([np.ptp([r[c] for r in rs]) for c in ("retune", "humanize", "flex", "tracking")])
        if verbose:
            print(f"clip {i:2d} S{singers[i]:<2d} ref {ref['p1']:.0f} {ref['p5']:.0f}..{ref['p95']:.0f} {ref['p99']:.0f} nps {ref['nps']:.1f} vib {ref['vib'][0]:.0f}c {ref['vib'][1]:.1f}Hz {ref['vib'][2]:.2f}/{ref['vib'][3]} keys {ref['keys']} tun {100*tuning(np.vstack(ref['notes'])):.0f}")
            for r in results[i]:
                print("      " + " ".join(f"{k}={r[k]:g}" for k in ("start", "used", "low", "high", "vrate", "vcents", "drift", "nps", "breath", "key", "scale", "keyconf", "conf", "voice", "tracking", "retune", "humanize", "flex")))
    g = lambda k, sel=lambda r: True: np.array([r[k] for r in rows if sel(r)], float)
    started = sum(len(results[i]) for i in ids)
    print(f"{split}: {len(ids)} clips, {started} excerpts, {len(rows)} ready before the clip ended")
    print(f"  time until ready [s]: median {np.median(g('used')):.1f}, 90 % {np.percentile(g('used'), 90):.1f}, max {g('used').max():.1f}")
    print(f"  range error [st]: 5th percentile median {np.median(abs(g('dlow'))):.2f} max {abs(g('dlow')).max():.1f}; 95th median {np.median(abs(g('dhigh'))):.2f} max {abs(g('dhigh')).max():.1f}")
    print(f"  voice type covers 1..99 % of the whole clip: {g('fits').mean():.3f}; same choice in all excerpts: {clips_same_voice}/{multi} clips; bad clips {sorted({r['clip'] for r in rows if not r['fits']})}")
    print(f"  notes/s: ratio to annotation median {np.median(g('nps') / g('rnps')):.2f}, 10..90 % {np.percentile(g('nps') / g('rnps'), 10):.2f}..{np.percentile(g('nps') / g('rnps'), 90):.2f}, correlation {np.corrcoef(g('nps'), g('rnps'))[0, 1]:.2f}")
    has = lambda r: r["rshare"] >= 0.25; no = lambda r: r["rshare"] < 0.1
    print(f"  vibrato: clips with (ref share >= 0.25) detected {np.mean(g('vcents', has) > 0) if g('vcents', has).size else 0:.2f} of {g('vcents', has).size}; without (< 0.1) false {np.mean(g('vcents', no) > 0) if g('vcents', no).size else 0:.2f} of {g('vcents', no).size}")
    both = lambda r: has(r) and r["vcents"] > 0
    if g("vcents", both).size: print(f"     depth error median {np.median(abs(g('vcents', both) - g('rvib', both))):.0f} cent, rate error median {np.median(abs(g('vrate', both) - g('rrate', both))):.2f} Hz")
    a = lambda r: r["agree"]
    print(f"  key, all excerpts with a clear reference ({g('right', a).size}): right {g('right', a).mean():.2f}; share of sung time inside the scale {g('inscale').mean():.3f} (reference key: {g('refscale').mean():.3f})")
    for lo, hi in ((0, .2), (.2, .5), (.5, .7), (.7, 1.01)):
        s = lambda r: lo <= r["keyconf"] < hi
        if g("inscale", s).size: print(f"     confidence {lo:.1f}..{min(hi, 1):.1f}: {g('inscale', s).size:3d} excerpts, scale suits as well as the best one (within 5 % of the sung time) {np.mean(g('inscale', s) >= g('best', s) - .05):.2f}, exact key {np.mean(g('right', lambda r: s(r) and a(r))) if g('right', lambda r: s(r) and a(r)).size else float('nan'):.2f} of {g('right', lambda r: s(r) and a(r)).size}")
    print("  spread between excerpts of a clip, median / max: " + ", ".join(f"{n} {np.median(c):.2f} / {max(c):.2f}" for n, c in zip(("retune ms", "humanize", "flex", "tracking"), zip(*spread))))


main()
