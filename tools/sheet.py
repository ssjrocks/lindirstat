#!/usr/bin/env python3
"""Puts several pictures on one sheet: sheet.py out.png columns width picture..."""
import sys
from PIL import Image
out, cols, w = sys.argv[1], int(sys.argv[2]), int(sys.argv[3])
ims = [Image.open(p).convert("RGB") for p in sys.argv[4:]]
ims = [i.resize((w, max(1, i.height * w // i.width)), Image.LANCZOS) if i.width > w else i for i in ims]
rows = [ims[i:i + cols] for i in range(0, len(ims), cols)]
sheet = Image.new("RGB", (cols * (w + 8), sum(max(i.height for i in r) + 8 for r in rows)), "#888")
y = 0
for r in rows:
    for k, i in enumerate(r):
        sheet.paste(i, (k * (w + 8), y))
    y += max(i.height for i in r) + 8
sheet.save(out)
