"""Scores rendered jobs. usage: score.py <build dir> <arm> [<arm> ...]   (arms with results in <build dir>/out/<arm>)"""
import json
import os
import pickle
import re
import sys
from multiprocessing import Pool

import numpy as np

import analysis as an
import cases as ca
import metrics as me
import synth as sy

SR = sy.SR
HERE = os.path.dirname(os.path.abspath(__file__))
MODES = ("ll", "hq")


def tables():
    t = {}
    for block in re.split(r"^## ", open(os.path.join(HERE, "SCORING.md")).read(), flags=re.M):
        rows = [[c.strip() for c in l.strip("|\n").split("|")] for l in block.splitlines() if l.startswith("|")]
        if rows:
            t[block.splitlines()[0]] = rows[2:]
    cat = {r[0]: float(r[1]) for r in t["Category weights"]}
    grp = {(r[0], r[1]): float(r[2]) for r in t["Case groups inside the categories"]}
    met = {k: {r[0]: float(r[i + 1]) for r in t["Metric weights per kind of case"]} for i, k in enumerate(("shift", "artefact", "formant", "unity"))}
    anc = {r[0]: (float(r[1]), float(r[2])) for r in t["Anchors"]}
    return cat, grp, met, anc


CAT, GRP, MET, ANC = tables()


def group_of(c):
    g, s = c["group"], c["stim"]
    if g == "small":
        return "natural", "small_real" if s == "real" else ("small_phrase" if s == "phrase" else "small_const"), "shift"
    if g == "unity":
        return "natural", "unity", "unity"
    if g == "artefact":
        return "artefact", "real_stress" if s == "real" else ("space" if c.get("stereo") or c.get("reverb") else "stress"), "artefact"
    if g == "timing":
        return None, None, None
    if g == "extra":
        return None, "extra", "artefact" if c.get("lag") else "shift"
    return (g, g, "formant" if g == "formant" else "shift")


def mark(k, v):
    a, b = ANC[k]
    if k == "clicks":
        return float(np.clip(1 - np.log(max(v, a) / a) / np.log(b / a), 0, 1))
    return float(np.clip((v - b) / (a - b), 0, 1))


def case_score(r, mw):
    """Weighted mean of the marks of one case; 0 for a crash or a wrong note."""
    if "marks" not in r or r["m"].get("pitch", 0) > 50:
        return 0.0
    ks = [k for k in r["marks"] if mw[k] > 0]
    return sum(mw[k] * r["marks"][k] for k in ks) / sum(mw[k] for k in ks)


def cached(path, make):
    if os.path.exists(path):
        with open(path, "rb") as f:
            return pickle.load(f)
    v = make()
    with open(path + ".%d" % os.getpid(), "wb") as f:
        pickle.dump(v, f)
    os.replace(path + ".%d" % os.getpid(), path)
    return v


def measure(job):
    d, arm, mode, c, info = job
    r = dict(id=c["id"], arm=arm, mode=mode, status=info.get("status", "missing"), info=info)
    if r["status"] != "ok":
        return r
    try:
        p = os.path.join(d, "cases", c["id"] + ".pkl")
        with open(p, "rb") as f:
            b = pickle.load(f)
        y = np.fromfile(os.path.join(d, "out", arm, "%s.%s.f32" % (mode, c["id"])), np.float32).astype(float)
        if b["x"].ndim == 2:
            y = y.reshape(-1, 2)
        L = info["latency"]
        n = len(b["x"])
        y = y[L:L + n]
        if len(y) < n:
            y = np.concatenate([y, np.zeros((n - len(y),) + y.shape[1:])])
        ex = max(0, b["lag"] - L)
        if ex == 0:
            ref = b["ref"][0]
        else:
            ref = cached(os.path.join(d, "cases", "%s.ref%d.pkl" % (c["id"], ex)), lambda: an.features(c, b, ca.oracle(c, ca.build(c), ex), ex))
        fin = cached(os.path.join(d, "cases", c["id"] + ".fin.pkl"), lambda: an.features(c, {**b, "ratio": np.ones(n), "fr": np.ones(n)}, b["x"], 0))
        f = an.features(c, b, y, ex)
        r["m"] = me.compare(c, b, y, f, ref, fin, ex)
        if c["group"] == "unity" and c["stim"] != "unvoiced":
            x = b["x"]; N = 1 << 18
            X = np.fft.irfft(np.fft.rfft(y, N) * np.conj(np.fft.rfft(x, N)), N)
            s = np.r_[0:600, N - 600:N]
            r["unity_shift"] = int((lambda k: k if k < N // 2 else k - N)(s[np.argmax(X[s])]))
        if c["group"] == "timing" and f["hv"] is not None and len(f["hv"]["dev"]) > 20:
            # deviation = trajectory(t - delay) - trajectory(t)  ->  least-squares search for the delay
            t, dv = f["hv"]["tdev"], f["hv"]["dev"]
            tr = 1200 * np.log2(b["ratio"])
            k = np.arange(-1440, 1441, 12)
            e = [np.mean(np.minimum(60, np.abs(np.interp(t - s, np.arange(n), tr) - np.interp(t, np.arange(n), tr) - dv))) for s in k]
            r["align_ms"] = float(k[int(np.argmin(e))] / SR * 1000)
            r["align_err"] = float(min(e))
    except Exception as e:                      # a broken output must cost its author points, not stop the referee
        r["status"] = "unscorable: %r" % e
    return r


# Separate rankings, asked for by the lead after the rules were frozen and before any candidate was measured. They do not enter the total.
SLICES = {
    "|shift| <= 2 st (vowels, phrases, real)": lambda c: c["group"] == "small",
    "breathy voices, +-1/+-2 st": lambda c: c["stim"] == "breathy",
    "high voices, f0 > 400 Hz, |shift| <= 2 st": lambda c: c["stim"] == "high" or (c["voice"] == "soprano" and c["stim"] in ("steady", "natural") and c["group"] == "small"),
    "ratio steps, retune 0, realistic lag": lambda c: bool(c.get("lag")) and not c.get("corrupt") and (c.get("retune") == 0 or c["st"] == "jumps"),
    "-12/+12 st": lambda c: c["st"] in (-12, 12),
}


def slices(live, data, cs, q):
    o = ["\nSeparate rankings (mean case score 0..100, not part of the total; share of 1000 bootstrap draws over the cases won)\n",
         "| condition | cases | ranking |", "|---|---|---|"]
    rng = np.random.default_rng(2)
    det = []
    for lab, f in SLICES.items():
        ids = [i for i, c in cs.items() if f(c)]
        by = {a: {r["id"]: r for r in data[a, q]} for a in live}
        S = np.array([[100 * case_score(by[a][i], MET[by[a][i]["g"][2]]) for i in ids] for a in live])
        w = np.bincount([S[:, rng.integers(0, len(ids), len(ids))].mean(1).argmax() for _ in range(1000)], minlength=len(live)) / 10
        o.append("| %s | %d | %s |" % (lab, len(ids), ", ".join("%s %.1f (%.0f %%)" % (live[k], S[k].mean(), w[k]) for k in np.argsort(-S.mean(1)))))
        for m in ("pitch", "p95", "jit", "resid", "form", "mel", "clicks", "rough", "lvl", "hf"):
            det.append("| %s | %s | " % (lab, m) + " | ".join("%.3g (%.3g)" % (np.median(v), max(v)) if (v := [by[a][i]["m"][m] for i in ids if m in by[a][i].get("m", {})]) else "-" for a in live) + " |")
    return o + ["\n| condition, median (worst) | metric | " + " | ".join(live) + " |", "|---|---|" + "---|" * len(live)] + det


def total(rows, contract, mode, cat=CAT, grp=GRP, met=MET, pick=None):
    acc = {}
    for i, r in enumerate(rows):
        if r["g"][0] is None:
            continue
        w = pick[i] if pick is not None else 1
        if w == 0:
            continue
        s = case_score(r, met[r["g"][2]])
        a = acc.setdefault(r["g"][:2], [0, 0]); a[0] += s * w; a[1] += w
    sub = {k: a[0] / a[1] for k, a in acc.items()}
    out = {}
    for c in cat:
        ks = [k for k in sub if k[0] == c]
        if ks:
            out[c] = sum(grp[k] * sub[k] for k in ks) / sum(grp[k] for k in ks)
    out["latency"], out["cpu"] = latency_mark(contract, mode), cpu_mark(contract, mode)
    return 100 * sum(cat[c] * out[c] for c in cat) / sum(cat.values()), out, sub


def lat_limits(mode):
    if mode == "hq":
        return [(20, 40, 70)] * 3
    return [(.6 * g, g, 1500 / f + 3) for g, f in ((10 * 95 / 160, 160), (10, 95), (10 * 95 / 60, 60))]


def latency_mark(k, mode):
    if k.get("status") != "ok":
        return 0.0
    s = [np.interp(k["%s_lat_ms_v%d_48000" % (mode, v)], [g, o, l], [1, .7, 0]) for v, (g, o, l) in enumerate(lat_limits(mode))]
    return float(np.mean(s))


def cpu_mark(k, mode):
    if k.get("status") != "ok":
        return 0.0
    return float(np.mean([.6 * np.interp(k["%s_cpu_mean_v%d" % (mode, v)], [1, 10], [1, 0]) +
                          .4 * np.interp(k["%s_cpu_p999_v%d" % (mode, v)], [5, 50], [1, 0]) for v in range(3)]))


def verdict(rows, k, mode):
    ko, ded = [], []
    bad = [r for r in rows if r["info"].get("status") != "ok"]
    if k.get("status") != "ok": ko.append("contract run: %s" % k.get("status"))
    if bad: ko.append("%d jobs crashed (%s: %s)" % (len(bad), bad[0]["id"], bad[0]["info"].get("status")))
    nan = sum(r["info"].get("nan", 0) for r in rows) + k.get("nan", 0)
    al = sum(r["info"].get("allocs", 0) for r in rows) + k.get("allocs", 0)
    if nan: ko.append("%d NaN/Inf samples" % nan)
    if al: ko.append("%d heap calls in process()" % al)
    if any(r["info"].get("latency_moved") for r in rows): ko.append("latency changes while running")
    us = [r["unity_shift"] for r in rows if "unity_shift" in r]
    if us and max(map(abs, us)) > SR * .0005: ko.append("output at unity is %+d samples off the announced latency" % max(us, key=abs))
    am = [r["align_ms"] for r in rows if "align_ms" in r and r["align_err"] < 40]
    if am and max(map(abs, am)) > 8: ko.append("pitch trajectory %+.1f ms off" % max(am, key=abs))
    if k.get("block_invariance_db", 0) > -40: ko.append("depends on the block size (%.0f dB)" % k.get("block_invariance_db", 0))
    w = max(k.get(x, 0) for x in ("block_invariance_db", "alias_db", "reset_db"))
    if w > -100: ded.append((2, "block/alias/reset difference %.0f dB" % w))
    if k.get("status") == "ok":
        L = [k["%s_lat_ms_v%d_48000" % (mode, v)] for v in range(3)]
        if (mode == "ll" and any(a > l[2] + .01 for a, l in zip(L, lat_limits("ll")))) or (mode == "hq" and L[1] > 40): ded.append((2, "latency above the limit"))
        if k["stress_peak"] > 4: ded.append((1, "peak %.1f under stress" % k["stress_peak"]))
    return ko, ded, us, am


def main():
    d, arms = sys.argv[1], sys.argv[2:]
    cs = ca.case_list()
    jobs, con = [], {}
    for a in arms:
        con[a] = json.loads(open(os.path.join(d, "out", a, "contract.json")).readline())
        for q in MODES:
            info = {}
            for l in open(os.path.join(d, "out", a, q + ".jsonl")):
                j = json.loads(l); info[j["id"]] = j
            jobs += [(d, a, q, c, info.get(c["id"], {})) for c in cs.values()]
    with Pool(int(os.environ.get("JOBS", "4"))) as p:
        res = list(p.imap_unordered(measure, jobs, chunksize=4))
    data = {(a, q): [] for a in arms for q in MODES}
    order = {i: n for n, i in enumerate(cs)}
    for r in sorted(res, key=lambda r: order[r["id"]]):
        r["g"] = group_of(cs[r["id"]])
        if "m" in r:
            r["marks"] = {k: mark(k, v) for k, v in r["m"].items() if k in ANC}
        data[r["arm"], r["mode"]].append(r)
    with open(os.path.join(d, "results.json"), "w") as f:
        json.dump(dict(contract=con, rows=res), f)
    o = []
    for q in MODES:
        o.append("\n## Mode %s\n\n| rank | arm | total | %s | deductions | knock-out |\n|---|---|---|%s---|---|" % (
            {"ll": "lowLatency", "hq": "highQuality"}[q], " | ".join("%s (%g)" % kv for kv in CAT.items()), "---|" * len(CAT)))
        fin = {}
        for a in arms:
            ko, ded, us, am = verdict(data[a, q], con[a], q)
            t, parts, sub = total(data[a, q], con[a], q)
            fin[a] = dict(raw=t, net=0 if ko else t - sum(x[0] for x in ded), parts=parts, sub=sub, ko=ko, ded=ded, us=us, am=am)
        rank = sorted(arms, key=lambda a: (-fin[a]["net"], -fin[a]["raw"]))
        for i, a in enumerate(rank):
            v = fin[a]
            o.append("| %d | %s | **%.1f** (raw %.1f) | %s | %s | %s |" % (i + 1, a, v["net"], v["raw"], " | ".join("%.3f" % v["parts"][c] for c in CAT),
                     "; ".join("-%g %s" % x for x in v["ded"]) or "none", "; ".join(v["ko"]) or "no"))
        subs = sorted({k for a in arms for k in fin[a]["sub"]}, key=lambda k: (list(CAT).index(k[0]), k[1]))
        o.append("\n| group score | " + " | ".join(rank) + " |\n|---|" + "---|" * len(rank))
        o += ["| %s/%s | " % k + " | ".join("%.3f" % fin[a]["sub"][k] for a in rank) + " |" for k in subs]
        o.append("\nMedian over the cases of a kind (worst case in brackets)\n\n| metric | kind | " + " | ".join(rank) + " |\n|---|---|" + "---|" * len(rank))
        for k in ANC:
            for kind in ("small_const", "small_phrase", "small_real", "unity", "stress", "space", "real_stress", "formant", "large"):
                vs = [[r["m"][k] for r in data[a, q] if r["g"][1] == kind and k in r.get("m", {})] for a in rank]
                if any(vs) and MET[[r["g"][2] for r in data[rank[0], q] if r["g"][1] == kind][0]][k] > 0:
                    o.append("| %s | %s | " % (k, kind) + " | ".join("%.3g (%.3g)" % (np.median(v), max(v)) if v else "-" for v in vs) + " |")
        o.append("\n| contract | " + " | ".join(rank) + " |\n|---|" + "---|" * len(rank))
        for lab, key in (("latency ms soprano/alto/low", "%s_lat_ms_v%d_48000"), ("CPU mean % sop/alto/low", "%s_cpu_mean_v%d"), ("CPU p99.9 % block", "%s_cpu_p999_v%d"), ("CPU max % block", "%s_cpu_max_v%d")):
            o.append("| %s | " % lab + " | ".join(" / ".join("%.3g" % con[a].get(key % (q, v), -1) for v in range(3)) for a in rank) + " |")
        for lab, key in (("block invariance dB", "block_invariance_db"), ("aliasing dB", "alias_db"), ("reset dB", "reset_db"), ("stress peak", "stress_peak"), ("silence peak", "silence_peak"), ("mutex locks inside process()", "locks")):
            o.append("| %s | " % lab + " | ".join("%.3g" % con[a].get(key, 9) for a in rank) + " |")
        o.append("| offset at unity, samples | " + " | ".join("%s..%s" % (min(fin[a]["us"], default="?"), max(fin[a]["us"], default="?")) for a in rank) + " |")
        o.append("| ratio trajectory offset, ms | " + " | ".join(", ".join("%+.1f" % x for x in fin[a]["am"]) or "not measurable" for a in rank) + " |")
        o += slices(rank, data, cs, q)
        live = [a for a in rank if not fin[a]["ko"] and a not in ("delay", "naive", "faulty")]
        if len(live) > 1:
            o += robustness(live, data, con, q, fin)
        o.append("\nWorst cases per arm (lowest case score, category weights ignored)\n")
        for a in rank:
            rs = []
            for r in data[a, q]:
                if r["g"][0]:
                    mw = MET[r["g"][2]]
                    s = case_score(r, mw)
                    if "marks" in r:
                        ks = [k for k in r["marks"] if mw[k] > 0]
                        lost = sorted(ks, key=lambda k: -mw[k] * (1 - r["marks"][k]))[:3]
                        rs.append((s, r["id"], ", ".join("%s %.3g" % (k, r["m"][k]) for k in lost)))
                    else:
                        rs.append((0, r["id"], r["status"]))
            for s, i, t in sorted(rs)[:5]:
                o.append("- %s: `%s` %.2f (%s)" % (a, i, s, t))
    text = "\n".join(o) + "\n"
    print(text)
    with open(os.path.join(d, "results.md"), "w") as f:
        f.write(text)


def robustness(live, data, con, q, fin):
    rng = np.random.default_rng(1)
    ded = {a: sum(x[0] for x in fin[a]["ded"]) for a in live}
    def best(**k):
        t = {a: total(data[a, q], con[a], q, **k)[0] - ded[a] for a in live}
        return max(t, key=t.get), t
    f = lambda t: {k: v * np.exp(rng.normal(0, .5)) for k, v in t.items()}
    o = ["\nRobustness of the ranking (%s)\n" % ", ".join(live)]
    for lab, n, gen in (("random weights", 5000, lambda: dict(cat=f(CAT), grp=f(GRP), met={k: f(v) for k, v in MET.items()})),
                        ("bootstrap over cases", 2000, None)):
        w = dict.fromkeys(live, 0)
        m = len(data[live[0], q])
        kinds = {}
        for i, r in enumerate(data[live[0], q]):
            kinds.setdefault(r["g"][1], []).append(i)
        for _ in range(n // (5 if n > 2000 else 4)):
            if gen:
                w[best(**gen())[0]] += 1
            else:
                pick = np.zeros(m, int)
                for ix in kinds.values():
                    np.add.at(pick, rng.choice(ix, len(ix)), 1)
                w[best(pick=pick)[0]] += 1
        s = sum(w.values())
        o.append("- %s, %d draws: " % (lab, s) + ", ".join("%s wins %.1f %%" % (a, 100 * w[a] / s) for a in live))
    for c in CAT:
        b, t = best(cat={**CAT, c: 0})
        o.append("- without %s: %s (%s)" % (c, b, ", ".join("%s %.1f" % kv for kv in t.items())))
    b, t = best(cat=dict.fromkeys(CAT, 1))
    o.append("- equal category weights: %s (%s)" % (b, ", ".join("%s %.1f" % kv for kv in t.items())))
    return o


if __name__ == "__main__":
    main()
