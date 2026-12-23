"""key_fit.py cv|final <name> [permissive]  --  fits the key model on the dev part (artists of the test part are never touched).

cv     five folds by artist: accuracy, labels to leave out, temperatures -> <name>_calibration.json
final  three models with different seeds on all of dev -> <name>_1.pt .. _3.pt for export_model.py
Needs torch (CPU is enough: about 10 minutes per model on one core) and the features of key_data.py.

Labels: about one in twenty FMAK labels is a semitone above the music (196 cases against 8 below, in the first cross-validation). They are left
out of the fitting: run cv once, then again with the list it has written. They stay in every reported figure."""
import json, os, sys
import numpy as np
import torch
import torch.nn as nn
import torch.nn.functional as F
from key_data import D, bucket

torch.set_num_threads(1)
MAXT = 96
EPOCHS = {False: 18, True: 40}


def tuning(x): return np.arctan2(x[:, 2].sum(dtype=np.float64), x[:, 1].sum(dtype=np.float64)) / (2 * np.pi)
def semitones(f, dev):
    pos = np.clip(np.arange(420) + dev * 5, 0, 418.999)
    k = pos.astype(int)
    frac = (pos - k).astype(np.float32)
    return (f[:, k] * (1 - frac) + f[:, k + 1] * frac).reshape(len(f), 84, 5).sum(2)


def mirex(p, t):
    if p == t: return 1.0
    d, pm, tm = (p - t) % 12, p // 12, t // 12
    if pm == tm: return 0.5 if d in (5, 7) else 0.0
    if d == (3 if tm else 9): return 0.3
    return 0.2 if d == 0 else 0.0


class Circulant(nn.Module):
    """Linear map of (inputs, 12 pitch classes) that treats all transpositions alike."""
    def __init__(s, i, o):
        super().__init__()
        s.w = nn.Parameter(torch.randn(o, i, 12) / np.sqrt(i * 12))
        s.b = nn.Parameter(torch.zeros(o))
        s.register_buffer("ix", (torch.arange(12)[None] - torch.arange(12)[:, None]) % 12, persistent=False)
    def forward(s, x):
        return F.linear(x.flatten(-2), s.w[:, :, s.ix].permute(0, 2, 1, 3).flatten(2).flatten(0, 1)).unflatten(-1, (-1, 12)) + s.b[:, None]


class KeyNet(nn.Module):
    """dsp/key/KeyModel.h is the same thing in C++."""
    def __init__(s, C=8, K=25, H=24, W=5, drop=0.2):
        super().__init__()
        s.conv = nn.ModuleList([nn.Conv1d(1, C, K, padding=K // 2), nn.Conv1d(C, C, K, padding=K // 2)])
        s.c1, s.c2, s.c3 = Circulant(7 * (C + 1), H), Circulant(H, H), Circulant(H, 2)
        s.t = nn.Conv1d(H, H, W, padding=W // 2)
        s.d = nn.Dropout(drop)
    def forward(s, x, n):
        """x: songs x rows x 84 (rows of 5 hops); two rows make a segment."""
        B, T = x.shape[0], x.shape[1] // 2
        m = (torch.arange(2 * T)[None] < n[:, None]).float().reshape(B, T, 2)
        x = (x[:, :2 * T].reshape(B, T, 2, 84) * m[..., None]).sum(2) / (m.sum(2)[..., None] + 1e-6)
        mask = (m.sum(2) > 0).float() * (x.sum(-1) > 0).float()
        v = torch.sqrt(x / (x.mean(-1, keepdim=True) + 1e-4) + 1e-4).reshape(-1, 1, 84)
        z = F.elu(s.conv[0](v))
        z = z + F.elu(s.conv[1](z))
        h = F.elu(s.c1(s.d(torch.cat([v, z], 1).reshape(B, T, -1, 12)))) * mask[..., None, None]
        q = h.permute(0, 3, 2, 1).flatten(0, 1)
        h = (q + F.elu(s.t(q))).reshape(B, 12, -1, T).permute(0, 3, 2, 1)
        h = F.elu(s.c2(s.d(h)))
        w = mask[..., None, None] + 1e-6
        return s.c3(s.d((h * w).sum(1) / w.sum(1))).flatten(1)


def load():
    items, X, N = [], [], []
    for i in json.load(open(D + "dev.json")):
        p = D + f"features/{i['set']}_{i['id']}.npy"
        if not os.path.exists(p): continue
        x = np.load(p).astype(np.float32)
        z = np.zeros((MAXT, 84), np.float32)
        s = semitones(x[:, 3:423], tuning(x))[:MAXT]
        z[:len(s)] = s
        items.append(i); X.append(z); N.append(len(s))
    return items, torch.tensor(np.array(X)), torch.tensor(N), torch.tensor([i["y"] for i in items])


def fit(X, N, Y, epochs, seed, lr=3e-3, batch=64):
    torch.manual_seed(seed); np.random.seed(seed)
    model = KeyNet()
    steps = len(X) // batch
    opt = torch.optim.AdamW(model.parameters(), lr=lr, weight_decay=1e-3)
    schedule = torch.optim.lr_scheduler.OneCycleLR(opt, lr, total_steps=epochs * steps + 1)
    for _ in range(epochs):
        model.train()
        order = torch.randperm(len(X))
        for b in range(steps):
            i = order[b * batch:(b + 1) * batch]
            length = int(np.random.choice([8, 12, 16, 24, 32, 48, 64, 96]))        # excerpts of 7 to 90 s
            start = (torch.rand(len(i)) * (N[i] - length).clamp(min=0)).long()
            rows = (start[:, None] + torch.arange(length)[None]).clamp(max=MAXT - 1)
            x = torch.gather(X[i], 1, rows[..., None].expand(-1, -1, 84))
            n = torch.minimum(N[i] - start, torch.tensor(length)).clamp(min=1)
            k = np.random.randint(-3, 4)                                           # transpose
            x = F.pad(x, (k, -k)) if k else x
            y = torch.where(Y[i] < 0, Y[i], (Y[i] % 12 + k) % 12 + 12 * (Y[i] // 12))
            x = x * torch.exp(F.interpolate(torch.randn(len(i), 1, 7) * 0.3, size=84, mode="linear"))    # tone control
            t = F.one_hot(y.clamp(min=0), 24).float() * 0.95 + 0.05 / 24
            t = torch.where(y[:, None] < 0, torch.full_like(t, 1 / 24), t)         # drums, noise: no key more likely than another
            opt.zero_grad()
            F.cross_entropy(model(x, n), t).backward()
            nn.utils.clip_grad_norm_(model.parameters(), 1.0)
            opt.step(); schedule.step()
    return model.eval()


@torch.no_grad()
def logits(model, X, N, rows=MAXT): return torch.cat([model(X[i:i + 128, :rows], N[i:i + 128].clamp(max=rows)) for i in range(0, len(X), 128)])


def main():
    what, name, only_permissive = sys.argv[1], sys.argv[2], "permissive" in sys.argv[3:]
    items, X, N, Y = load()
    bad = set(json.load(open(D + "left_out.json"))) if os.path.exists(D + "left_out.json") else set()
    use = np.array([i["set"] + i["id"] not in bad and (i["permissive"] or not only_permissive) for i in items])
    if what == "final":
        a = np.where(use)[0]
        for seed in (1, 2, 3): torch.save(fit(X[a], N[a], Y[a], EPOCHS[only_permissive], seed).state_dict(), D + f"{name}_{seed}.pt")
        return
    fold = np.array([bucket("cv" + i["group"]) % 5 for i in items])
    lengths = (1, 2, 4, 8, 16, 32, 64)                                             # segments of 1.86 s
    L = {n: torch.zeros(len(items), 24) for n in lengths}
    for f in range(5):
        a, b = np.where((fold != f) & use)[0], np.where(fold == f)[0]
        model = fit(X[a], N[a], Y[a], EPOCHS[only_permissive], f)
        for n in lengths: L[n][b] = logits(model, X[b], N[b], min(2 * n, MAXT))
    song = torch.tensor([i["set"] == "fmak" for i in items])
    temperatures = []
    for n in lengths:
        temperatures.append(float(min(np.arange(0.6, 4, 0.05), key=lambda t: F.cross_entropy(L[n][song] / t, Y[song]).item())))
        print(n, "segments: temperature %.2f" % temperatures[-1], {g: round((L[n][s].argmax(1) == Y[s]).float().mean().item(), 3)
              for g in ("hiphop", "electronic", "pop", "other", "loop") for s in [torch.tensor([i["genre"] == g for i in items])]})
    P = L[64].argmax(1)
    slipped = [i["set"] + i["id"] for i, p, y in zip(items, P.tolist(), Y.tolist()) if i["set"] == "fmak" and p // 12 == y // 12 and (p - y) % 12 == 11]
    if not bad: json.dump(slipped, open(D + "left_out.json", "w"))
    json.dump({"temperature": temperatures, "note": name}, open(D + name + "_calibration.json", "w"))


if __name__ == "__main__":
    main()
