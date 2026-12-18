"""The wahs' centre frequency for each Cutoff value, for the Effects page's plots (plugin/skin/data/fx_wah_hz.json).

A wah is a state-variable filter whose frequency word is c^4 + bias, with c the host's cutoff word (wahCutoff,
src/effects/host/fx_common.h) and bias the program's constant (src/effects/var_m04.cpp, ins_m04.cpp, ins_m12.cpp),
and such a filter sits at 2 sin(pi f / rate) = that word. Measured on the programs' impulse responses at Q 12, the
peak is within 2.5 % of it over the whole range.

    python tools/make_wah_hz.py
"""
import json
import math
import os

RATE = 48000
ROWS = [(7837, 1 / 256),   # 0: Auto Wah, and the insertion's wah + distortion and overdrive
        (7837, 0),         # 1: Touch Wah (variation)
        (7483, 1 / 256)]   # 2: wah + distortion or overdrive + delay


def hz(v, base, bias):
    c = ((3052 * v >> 4) + base) / 32768
    return RATE / math.pi * math.asin((c ** 4 + bias) / 2)


path = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "plugin", "skin", "data", "fx_wah_hz.json")
with open(path, "w", encoding="utf-8", newline="\n") as f:
    rows = [json.dumps(["%.0f" % hz(v, base, bias) for v in range(128)]) for base, bias in ROWS]
    f.write("[\n " + ",\n ".join(rows) + "\n]\n")
