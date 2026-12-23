"""key_data.py fetch|features  --  data for fitting and testing the key model. Work folder: $KEYDATA (default ./keydata).

Sources, downloaded on demand and never committed:
  FMAK   5489 key labels, CC BY 4.0, doi 10.5281/zenodo.10719860; audio of the Free Music Archive under the artists' Creative Commons licences
  FSL10K Freesound Loop Dataset, CC BY 4.0, doi 10.5281/zenodo.3967852; loops under their own Creative Commons licences
  GS+    GiantSteps+ EDM key dataset, doi 10.5281/zenodo.4153506; shop previews, used for testing only, never for fitting
  FMA    metadata (artist, genre, licence), https://github.com/mdeff/fma
Only the first 3 MB of a song are fetched (HTTP ranges into the zip archives), six connections.
Tools expected in the work folder: keydump, keysynth, keyeval (compile the .cpp files next to this script). Needs ffmpeg, numpy."""
import collections, csv, glob, hashlib, io, json, os, re, struct, subprocess, sys, time, urllib.request, zipfile, zlib
from concurrent.futures import ThreadPoolExecutor
import numpy as np

D = os.path.abspath(os.environ.get("KEYDATA", "keydata")) + "/"
Z = "https://zenodo.org/api/records/%s/files/%s/content"
FMAK_ZIPS = "000-019 020-039 040-049 050-059 060-069 070-079 080-089 090-099 100-109 110-124".split()
PC = {"C": 0, "C#": 1, "Db": 1, "D": 2, "D#": 3, "Eb": 3, "E": 4, "F": 5, "F#": 6, "Gb": 6, "G": 7, "G#": 8, "Ab": 8, "A": 9, "A#": 10, "Bb": 10, "B": 11, "Cb": 11}


def bucket(s): return int(hashlib.sha1(s.encode()).hexdigest(), 16) % 100
def split(group):
    """By artist or uploader, fixed before any result was looked at: 35 % test, the rest for fitting and cross-validation."""
    return "test" if bucket(group) < 35 else "dev"
def permissive(licence): return not re.search(r"non-?commercial|music sharing|deriv|by-nc|by-nd|-nc|sampling", licence, re.I)


class Remote(io.RawIOBase):
    """Just enough of a file for zipfile, over HTTP ranges."""
    def __init__(s, url):
        h = urllib.request.urlopen(urllib.request.Request(url, headers={"Range": "bytes=0-0"}), timeout=60)
        s.n, s.url, s.p = int(h.headers["Content-Range"].split("/")[1]), h.geturl(), 0
    def seekable(s): return True
    def readable(s): return True
    def tell(s): return s.p
    def seek(s, o, w=0):
        s.p = o if w == 0 else s.p + o if w == 1 else s.n + o
        return s.p
    def readinto(s, b):
        n = min(len(b), s.n - s.p)
        if n <= 0: return 0
        d = urllib.request.urlopen(urllib.request.Request(s.url, headers={"Range": f"bytes={s.p}-{s.p + n - 1}"}), timeout=120).read()
        b[:len(d)] = d
        s.p += len(d)
        return len(d)


def remote_zip(url):
    r = Remote(url)
    return r, zipfile.ZipFile(io.BufferedReader(r, 1 << 20))


def member(url, info, out, cap):
    if os.path.exists(out): return
    for attempt in range(4):
        try:
            n = min(info.compress_size, cap) + 2000
            d = urllib.request.urlopen(urllib.request.Request(url, headers={"Range": f"bytes={info.header_offset}-{info.header_offset + n - 1}"}), timeout=180).read()
            a, b = struct.unpack("<HH", d[26:30])
            body = d[30 + a + b:][:info.compress_size]
            data = zlib.decompressobj(-15).decompress(body) if info.compress_type == 8 else body
            open(out + ".part", "wb").write(data[:cap])
            os.rename(out + ".part", out)
            return
        except Exception as e:
            print("retry", out, e, flush=True)
            time.sleep(5 * (attempt + 1))


def fetch():
    for d in ("fmak", "fsl", "neg", "gsp"): os.makedirs(D + d, exist_ok=True)
    keys = {r["track_id"]: r["key_and_mode"] for r in csv.DictReader(io.TextIOWrapper(urllib.request.urlopen(Z % (10719860, "fma_keys_metadata.csv"))))}
    csv.field_size_limit(10 ** 9)
    _, z = remote_zip("https://os.unil.cloud.switch.ch/fma/fma_metadata.zip")
    rows = csv.reader(io.TextIOWrapper(z.open("fma_metadata/tracks.csv"), encoding="utf-8"))
    head = [a + "." + b for a, b in zip(next(rows), next(rows))]
    items = []
    for r in rows:
        if r[0] not in keys: continue
        v = dict(zip(head, r))
        k, mode = keys[r[0]].split()
        g = json.loads(v["track.genres_all"] or "[]")
        items.append(dict(set="fmak", id=r[0], y=PC[k] + 12 * (mode.lower() == "minor"), group="fma" + v["artist.id"], permissive=permissive(v["track.license"]),
                          genre="hiphop" if 21 in g else "electronic" if 15 in g else "pop" if 10 in g else "other", instrumental=1235 in g))
    jobs = []
    for name in FMAK_ZIPS:
        r, z = remote_zip(Z % (10719860, name + ".zip"))
        jobs += [(r.url, i, D + f"fmak/{int(os.path.basename(i.filename)[:-4])}.mp3", 3000000) for i in z.infolist() if i.filename.endswith(".mp3")]

    notes = collections.defaultdict(list)
    _, z = remote_zip(Z % (3967852, "annotations.zip"))
    for n in sorted(z.namelist()):
        if n.endswith(".json") and "MACOSX" not in n: notes[os.path.basename(n)[6:-5]].append(json.loads(z.read(n)))
    r, z = remote_zip(Z % (3967852, "FSL10K.zip"))
    meta = json.loads(z.read("metadata.json"))
    wav = {re.match(r"\d+", os.path.basename(i.filename)).group(0): i for i in z.infolist() if i.filename.endswith(".wav") and re.match(r"\d", os.path.basename(i.filename))}
    drums = []
    for sid, a in notes.items():
        base = dict(id=sid, group="fs" + meta[sid]["username"], permissive=permissive(meta[sid]["license"]))
        labels = {(x.get("key"), x.get("mode")) for x in a}
        played = {tuple(k for k, v in x["instrumentation"].items() if v) for x in a}
        if any(x.get("discard") for x in a) or sid not in wav or len(labels) != 1: continue
        k, mode = labels.pop()
        if mode in ("maj", "min") and k not in ("none", "unknown", None):
            items.append(dict(base, set="fsl", y=PC[k.upper()] + 12 * (mode == "min"), genre="loop", instrumental=True))
            jobs.append((r.url, wav[sid], D + f"fsl/{sid}.wav", 10 ** 7))
        elif k == "none" and played == {("percussion",)}:
            drums.append(dict(base, set="neg", y=-1, genre="drums", instrumental=True))
    drums.sort(key=lambda i: bucket(i["id"]))
    drums = [i for i in drums if split(i["group"]) == "dev" and i["permissive"]][:260] + [i for i in drums if split(i["group"]) == "test"][:150]
    items += drums
    jobs += [(r.url, wav[i["id"]], D + f"neg/{i['id']}.wav", 10 ** 7) for i in drums]

    _, z = remote_zip(Z % (4153506, "annotations.zip"))
    for n in z.namelist():
        if not re.search(r"new_annotations/\d+\.json$", n) or "MACOSX" in n: continue
        a = json.loads(z.read(n))
        w = a["key"][0].split()
        if len(a["key"]) == 1 and "|" not in a["key"][0] and len(w) > 1 and w[0] in PC and w[1] in ("major", "minor"):
            items.append(dict(set="gsp", id=os.path.basename(n)[:-5], y=PC[w[0]] + 12 * (w[1] == "minor"), group="gsp", permissive=False, genre="edm", instrumental=False, clear=a["confidence"] == 2))
    r, z = remote_zip(Z % (4153506, "audio.zip"))
    jobs += [(r.url, i, D + "gsp/" + os.path.basename(i.filename).split(" ")[0] + ".mp3", 10 ** 8) for i in z.infolist() if i.filename.endswith(".mp3") and "MACOSX" not in i.filename]
    json.dump(items, open(D + "items.json", "w"))
    with ThreadPoolExecutor(6) as ex: list(ex.map(lambda j: member(*j), jobs))


def decode(path, loop, seconds):
    a = ["-stream_loop", "-1"] if loop else []
    try:
        return subprocess.run(["ffmpeg", "-v", "quiet", "-nostdin", *a, "-i", path, "-t", str(seconds), "-f", "f32le", "-ac", "2", "-ar", "44100", "-"], capture_output=True, timeout=60).stdout
    except subprocess.TimeoutExpired:
        return b""


def audio(item, seconds=75):
    if item["genre"] == "generated drums":
        return subprocess.run([D + "keysynth", "drums", item["id"]], capture_output=True).stdout
    if item["set"] == "syn":
        d = D + "tmp_" + item["id"]
        os.makedirs(d, exist_ok=True)
        subprocess.run([D + "keysynth", item["id"], "1", str(min(seconds, 60)), d], capture_output=True)
        raw = open(f"{d}/{item['id']}.raw", "rb").read()
        os.remove(f"{d}/{item['id']}.raw")
        os.rmdir(d)
        return raw
    loop = item["set"] in ("fsl", "neg")                                       # loops run for 30 s, as in a sampler
    return decode(D + f"{item['set']}/{item['id']}." + ("wav" if loop else "mp3"), loop, 30 if loop else seconds)


def synthetic(first, count):
    out = []
    os.makedirs(D + "tmp", exist_ok=True)
    for s in range(first, first + count):                                       # one second of audio is enough to learn the key
        style, key, mode, _ = subprocess.run([D + "keysynth", str(s), "1", "1", D + "tmp"], capture_output=True, text=True).stdout.split()[1:]
        os.remove(D + f"tmp/{s}.raw")
        out.append(dict(set="syn", id=str(s), y=int(key) + 12 * (mode == "minor"), group="syn" + str(s), permissive=True, genre=style, instrumental=True))
    return out


def features():
    """keydump features of everything that may be used for fitting."""
    items = [i for i in json.load(open(D + "items.json")) if i["set"] != "gsp" and split(i["group"]) == "dev"] + synthetic(1, 1400)
    items += [dict(set="neg", id=str(s), y=-1, group=f"drums{s}", permissive=True, genre="generated drums", instrumental=True) for s in (0, 1, *range(1000, 1140))]
    os.makedirs(D + "features", exist_ok=True)
    def one(i):
        out = D + f"features/{i['set']}_{i['id']}.npy"
        if os.path.exists(out): return
        raw = audio(i, 32 if i["set"] == "syn" else 75)
        subprocess.run([D + "keydump", "44100", out + ".f32"], input=raw)
        x = np.fromfile(out + ".f32", np.float32)
        os.remove(out + ".f32")
        if x.size >= 3 * 423: np.save(out, x.reshape(-1, 423).astype(np.float16))
    with ThreadPoolExecutor(3) as ex: list(ex.map(one, items))
    json.dump(items, open(D + "dev.json", "w"))


if __name__ == "__main__":
    {"fetch": fetch, "features": features}[sys.argv[1]]()
