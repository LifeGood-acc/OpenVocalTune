"""key_eval.py run|report <results.json>  --  held-out test through the C++ analyzer (keyeval), as a host would feed it.

Test material: FMAK songs of the artists and Freesound loops of the uploaders that key_data.split() puts aside, all of GiantSteps+,
generated pieces with seeds from 100000. None of it was used for fitting, for the temperatures or for choosing the model."""
import json, sys, subprocess
import numpy as np
from concurrent.futures import ThreadPoolExecutor
from key_data import D, audio, split, synthetic
from key_fit import mirex

MARKS = (4, 8, 15, 30, 60)
NAMES = {1.0: "exact", 0.3: "same notes", 0.5: "fifth", 0.2: "parallel", 0.0: "other"}


def run(path):
    items = [i for i in json.load(open(D + "items.json")) if i["set"] == "gsp" or split(i["group"]) == "test"] + synthetic(100000, 300)
    def one(i):
        raw = audio(i, 125)
        if len(raw) < 44100 * 8 * 3: return None
        out = subprocess.run([D + "keyeval", "44100", *map(str, MARKS)], input=raw, capture_output=True).stdout.decode()
        return dict(i, r=[[float(v) for v in line.split()] for line in out.splitlines()])
    with ThreadPoolExecutor(3) as ex: results = [r for r in ex.map(one, items) if r]
    json.dump(results, open(path, "w"))
    print(len(items), "items,", len(results), "decoded")


def line(name, S, at=-1):
    if not S: return
    pairs = [(int(s["r"][at][1]), s["y"]) for s in S]
    kinds = [NAMES[mirex(*q)] for q in pairs]
    slip = np.mean([p // 12 == t // 12 and (p - t) % 12 == 11 for p, t in pairs])
    top3 = np.mean([s["y"] in (int(s["r"][at][1]), int(s["r"][at][4]), int(s["r"][at][5])) for s in S])
    print(f"{name:24s} n={len(S):4d} " + " ".join(f"{k} {100 * kinds.count(k) / len(S):.1f}" for k in NAMES.values())
          + f" (label a semitone above: {100 * slip:.1f}) | MIREX {100 * np.mean([mirex(*q) for q in pairs]):.1f} | in first three {100 * top3:.1f}")


def report(path):
    R = json.load(open(path))
    pick = lambda f: [s for s in R if f(s)]
    modern = pick(lambda s: s["genre"] in ("hiphop", "electronic"))
    for g in ("hiphop", "electronic", "pop", "other", "loop"): line(g, pick(lambda s: s["genre"] == g))
    line("hiphop + electronic", modern)
    line("  of these instrumental", [s for s in modern if s["instrumental"]])
    line("GiantSteps+ clear", pick(lambda s: s["set"] == "gsp" and s["clear"]))
    line("GiantSteps+ all", pick(lambda s: s["set"] == "gsp"))
    line("generated", pick(lambda s: s["set"] == "syn"))
    long = [s for s in modern if len(s["r"]) == len(MARKS) + 1]
    for i, t in enumerate(MARKS):
        line(f"modern after {t} s", long, i)
        print("    same as the final answer: %.1f %%" % (100 * np.mean([s["r"][i][1] == s["r"][-1][1] for s in long])))
    for name, S in (("FMAK", pick(lambda s: s["set"] == "fmak")), ("modern", modern), ("GiantSteps+", pick(lambda s: s["set"] == "gsp"))):
        c, ok = np.array([s["r"][-1][2] for s in S]), np.array([int(s["r"][-1][1]) == s["y"] for s in S])
        print(name, "confidence -> share right:", ", ".join(f"{a:.1f}-{b:.1f}: {c[m].mean():.2f} -> {ok[m].mean():.2f} (n={m.sum()})"
              for a, b in ((0, 0.4), (0.4, 0.6), (0.6, 0.8), (0.8, 0.9), (0.9, 1.01)) for m in [(c >= a) & (c < b)] if m.any()))
    drums = [s["r"][-1][2] for s in R if s["set"] == "neg"]
    print("drum loops, confidence: median %.2f, 90 %% below %.2f, above 0.5: %d of %d" % (np.median(drums), np.percentile(drums, 90), sum(d > 0.5 for d in drums), len(drums)))


if __name__ == "__main__":
    {"run": run, "report": report}[sys.argv[1]](sys.argv[2])
