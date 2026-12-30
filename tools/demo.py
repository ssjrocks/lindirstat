#!/usr/bin/env python3
"""Writes a made-up scan for screenshots and speed tests: demo.py out.csv [files]. Nothing in it comes from a real computer."""
import csv, random, sys
rnd = random.Random(11)
files = int(sys.argv[2]) if len(sys.argv) > 2 else 60000
MB = 1 << 20
kinds = {  # ending: (typical size, spread)
    "mkv": (900 * MB, 2.2), "mp4": (260 * MB, 3), "iso": (2600 * MB, 1.8), "jpg": (4 * MB, 1.6), "raw": (26 * MB, 1.2),
    "flac": (28 * MB, 1.5), "mp3": (7 * MB, 1.5), "ogg": (5 * MB, 2), "pdf": (2 * MB, 4), "odt": (120000, 3), "txt": (6000, 4), "ods": (60000, 3),
    "zip": (60 * MB, 5), "deb": (22 * MB, 4), "AppImage": (120 * MB, 1.5), "xz": (40 * MB, 4), "gz": (3 * MB, 5), "qcow2": (18000 * MB, 1.6),
    "cpp": (14000, 3), "h": (5000, 3), "py": (9000, 3), "js": (18000, 4), "json": (20000, 6), "o": (380000, 3), "so": (2 * MB, 4), "a": (5 * MB, 4),
    "png": (300000, 5), "svg": (9000, 3), "blend": (90 * MB, 3), "pak": (1400 * MB, 2.5), "bin": (30 * MB, 6), "db": (45 * MB, 4), "log": (900000, 6), "ttf": (400000, 3),
}
words = "north river maple harbor signal amber cedar copper delta ember falcon garden hollow island juniper kettle lantern meadow nickel orchid pebble quartz raven saffron timber umber violet willow yarrow zephyr".split()
def name(): return rnd.choice(words) + rnd.choice(["", "-", "_"]) + (rnd.choice(words) if rnd.random() < .5 else str(rnd.randint(1, 99)))
plan = [  # folder, endings with weights, share of all files, how deep it branches
    ("Videos/Films", {"mkv": 1}, 48, 0), ("Videos/Holidays", {"mp4": 9, "jpg": 1}, 130, 1), ("Videos/Screen recordings", {"mp4": 1}, 40, 0),
    ("Pictures/2024", {"jpg": 6, "raw": 3}, 1700, 1), ("Pictures/2025", {"jpg": 6, "raw": 4}, 2100, 1), ("Pictures/2026", {"jpg": 5, "raw": 5}, 2400, 1), ("Pictures/Wallpapers", {"png": 2, "jpg": 1}, 90, 0),
    ("Music/Lossless", {"flac": 1}, 1500, 2), ("Music/Podcasts", {"mp3": 5, "ogg": 1}, 420, 1),
    ("Games/Skyward", {"pak": 1, "bin": 4, "ogg": 5}, 160, 1), ("Games/Tidebreaker", {"pak": 1, "bin": 3, "so": 2, "ogg": 6}, 190, 1),
    ("Virtual machines", {"qcow2": 3, "iso": 2}, 6, 0), ("Downloads", {"zip": 6, "deb": 4, "iso": 1, "pdf": 9, "AppImage": 2, "xz": 3, "jpg": 4}, 170, 0),
    ("Documents/Household", {"pdf": 5, "ods": 2, "odt": 3}, 300, 1), ("Documents/Studies", {"pdf": 6, "odt": 3, "txt": 3}, 700, 2),
    ("Projects/orbit-engine", {"cpp": 5, "h": 5, "o": 5, "a": 1, "json": 1}, 9000, 3), ("Projects/website", {"js": 12, "json": 4, "svg": 1, "png": 1}, 16000, 4), ("Projects/models", {"blend": 3, "png": 6}, 160, 1),
    (".cache/thumbnails", {"png": 1}, 6000, 1), (".cache/browser", {"bin": 1, "db": 1, "gz": 6}, 700, 1), (".local/share", {"db": 1, "log": 3, "ttf": 3, "json": 6, "so": 2}, 2500, 3), (".var/app", {"so": 6, "bin": 1, "db": 1, "json": 8}, 3000, 3),
]
scale = files / sum(p[2] for p in plan)
root = {"d": {}, "f": []}
def into(path):
    n = root
    for p in path: n = n["d"].setdefault(p, {"d": {}, "f": []})
    return n
for folder, ends, count, deep in plan:
    base = folder.split("/")
    places = [base]
    for _ in range(deep):
        places += [p + [name()] for p in rnd.sample(places, min(len(places), 12)) for _ in range(rnd.randint(2, 6))]
    if deep: places = places[1:]
    for _ in range(max(1, round(count * (scale if count > 200 else 1)))):
        e = rnd.choices(list(ends), ends.values())[0]
        middle, spread = kinds[e]
        size = int(middle * spread ** rnd.gauss(0, 1))
        into(rnd.choice(places))["f"].append((name() + str(rnd.randint(0, 9999)) + "." + e, size))
def total(n):
    s = a = f = d = 0
    for _, x in n["f"]: s += x; a += -(-x // 4096) * 4096; f += 1
    for c in n["d"].values():
        t = total(c); s += t[0]; a += t[1]; f += t[2]; d += t[3] + 1
    n["t"] = (s, a + 4096, f, d)
    return n["t"]
total(root)
with open(sys.argv[1], "w", newline="") as f:
    w = csv.writer(f)
    w.writerow("Path,Kind,Size,Allocated,Files,Folders,Changed,Mode,Owner,Group,Links,Inode,Device,State".split(","))
    ino = 1000
    def date(): return "20%02d-%02d-%02dT%02d:%02d:00Z" % (rnd.choice([23, 24, 25, 25, 26, 26, 26]), rnd.randint(1, 12), rnd.randint(1, 28), rnd.randint(0, 23), rnd.randint(0, 59))
    def put(path, n, kind):
        global ino
        ino += 1
        s, a, k, d = n["t"]
        w.writerow([path, kind, s, a, k, d, date(), "0755", "sam", "sam", 2, ino, 2050, ""])
        for x, z in n["f"]:
            ino += 1
            w.writerow([path + "/" + x, "file", z, -(-z // 4096) * 4096, "", "", date(), "0644", "sam", "sam", 1, ino, 2050, ""])
        for x, c in n["d"].items(): put(path + "/" + x, c, "folder")
    put("/home/sam", root, "place")
