#!/usr/bin/env python3
"""Builds the effect preset menus' data.

    python tools/make_fx_presets.py            # writes plugin/generated/fs1r_fx_presets.json
    python tools/make_fx_presets.py --check    # fails if that file is not what a fresh run writes

Every insertion, variation and reverb type gets:

- used: the slots that are parameters of the type, a bit each from slot 1;
- init: the sixteen values the firmware loads when the type is chosen (src/fs1r/rom_tables.cpp);
- presets: the Montage's effect presets converted onto the type (presets/fx/montage_effect_presets.json,
  written by Montage's export-fs1r-fx-presets.ts), each with its Montage effect, each effect's
  together. A preset the type's Init already is, or one an earlier preset already is, is left out,
  and so is a near twin: one differing from an earlier preset in a single slot, by 5 % of that
  slot's range or less.

sections are the distinct effect sections of the factory and bonus performances: the 71 fx params,
types included, each named after the first performance that has it.

Values are raw words, as the sysex table addresses them. A slot the firmware leaves unrestricted
(0..16383) is no parameter of its type and is written as 0, so two settings differing only there
are one.
"""
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
ROM = ROOT / "src" / "fs1r" / "rom_tables.cpp"
FACTORY = ROOT / "plugin" / "generated" / "fs1r_performances.syx"
BONUS = [("Best of DX", "1_Best_of_DX.syx"), ("Popular", "2_Popular.syx"), ("Cyber", "3_Cyber.syx"), ("WX5", "4_WX5.syx")]
PARAMS = ROOT / "plugin" / "skin" / "params.json"
SYSEX = ROOT / "plugin" / "skin" / "data" / "fs1r_sysex.json"
MONTAGE = ROOT / "presets" / "fx" / "montage_effect_presets.json"
OUT = ROOT / "plugin" / "generated" / "fs1r_fx_presets.json"

BLOCKS = ("ins", "var", "rev")
UNUSED = (0, 16383)
NEAR = 20   # a near twin differs in one slot by at most 1/NEAR of that slot's range

# ---- the firmware's tables -----------------------------------------------------------------------

src = ROM.read_text(encoding="utf-8")


def numbers_of(name):
    m = re.search(rf"\b{name}\s*(\[[^\]]*\])+\s*=\s*\{{", src)
    if not m:
        raise SystemExit(f"{name} not found in {ROM}")
    i = src.index("{", m.start())
    depth, start = 0, i
    while True:
        if src[i] == "{":
            depth += 1
        elif src[i] == "}":
            depth -= 1
            if depth == 0:
                break
        i += 1
    return [int(t, 16) if "x" in t else int(t) for t in re.findall(r"0x[0-9a-fA-F]+|\d+", src[start:i + 1])]


def chunk(xs, n):
    return [xs[i:i + n] for i in range(0, len(xs), n)]


def group_defaults(group):
    m = re.search(rf"PresetGroup {group}(\[\d+\])?\s*=\s*(\{{.*?\}});", src, re.S)
    if not m:
        raise SystemExit(f"{group} not found in {ROM}")
    return [f"{x}_DEFAULTS" for x in re.findall(r"(\w+)_DEFAULTS\b", m.group(2))]


def rom_types(block):
    """Per type id: (ranges of slots 1..16, the sixteen defaults), as EffectHost::loadTypeDefaults picks them."""
    name = {"ins": "INSERTION", "var": "VARIATION", "rev": "REVERB"}[block]
    tmap = chunk(numbers_of(f"TYPE_MAP_{name}"), 2)
    rows = chunk(chunk(numbers_of(f"{name}_PARAMS"), 3), 24 if block == "rev" else 31)
    groups = {"rev": group_defaults("REVERB_PRESETS")[0:1], "var": group_defaults("VARIATION_PRESETS"),
              "ins": group_defaults("INSERTION_PRESETS")}[block]
    delay = group_defaults("REVERB_DELAY_PRESETS")
    out = []
    for tid, (msb, lsb) in enumerate(tmap):
        row = rows[tid]
        # reverb slots 1..8 are two bytes, 9..16 one; a slot's range is the entry at its first byte
        ranges = [tuple(row[(16 + k - 8) if block == "rev" and k >= 8 else 2 * k][:2]) for k in range(16)]
        if tid == 0:
            defaults = [0] * 16
        elif block == "rev":
            defaults = chunk(numbers_of(delay[8] if msb else groups[0]), 16)[lsb]
        else:
            defaults = chunk(numbers_of(groups[msb]), 16)[lsb]
        out.append((ranges, defaults))
    return out


ROMT = {b: rom_types(b) for b in BLOCKS}


def norm(block, t, values):
    return [0 if ROMT[block][t][0][k] == UNUSED else v for k, v in enumerate(values)]


# ---- the params ----------------------------------------------------------------------------------

params = json.loads(PARAMS.read_text(encoding="utf-8"))
params = params if isinstance(params, list) else params["params"]
LABELS = {b: next(p["labels"] for p in params if p["id"] == f"fx.{b}.type") for b in BLOCKS}
SYS = json.loads(SYSEX.read_text(encoding="utf-8"))
SECTION = [p["id"] for p in params if p["id"].startswith("fx.") and p["id"] in SYS]   # the performance's effect bytes


def word(perf, pid):
    f = SYS[pid]
    h, m, lo = f["a"]
    off = m * 128 + lo        # a performance common address: its byte in the 400-byte bulk
    v = perf[off] << 7 | perf[off + 1] if f.get("wide") else perf[off]
    return v >> f.get("s", 0) & ((1 << f["w"]) - 1) if f.get("w") else v


# ---- the performances ----------------------------------------------------------------------------

def bulks(blob):
    i = 0
    while i < len(blob):
        j = blob.index(0xF7, i)
        d = blob[i:j + 1]
        if len(d) == 411 and d[1] == 0x43 and d[3] == 0x5E and d[6] in (0x10, 0x11):
            yield d[9:409]
        i = j + 1


def performances():
    out = []
    for n, d in enumerate(bulks(FACTORY.read_bytes())):
        out.append((f"{'ABC'[n // 128]}{n % 128 + 1:03d}", d))
    for set_name, f in BONUS:
        for n, d in enumerate(bulks((ROOT / "presets" / "bonus" / f).read_bytes())):
            out.append((f"{set_name} {n + 1:03d}", d))
    return [(where, bytes(d[:12]).decode("latin1").rstrip(), d) for where, d in out]


PERFS = performances()


# ---- building ------------------------------------------------------------------------------------

def near(block, t, a, b):
    """The same setting, or one differing in a single slot by 1/NEAR of its range or less."""
    ranges = ROMT[block][t][0]
    d = [k for k in range(16) if a[k] != b[k]]
    return not d or len(d) == 1 and abs(a[d[0]] - b[d[0]]) * NEAR <= ranges[d[0]][1] - ranges[d[0]][0]


def montage_presets():
    out = {b: [[] for _ in LABELS[b]] for b in BLOCKS}
    short = {"insertion": "ins", "variation": "var", "reverb": "rev"}
    for p in json.loads(MONTAGE.read_text(encoding="utf-8"))["presets"]:
        b, t = short[p["block"]], p["type"]
        v = norm(b, t, p["values"])
        if v == norm(b, t, ROMT[b][t][1]) or any(near(b, t, e["values"], v) for e in out[b][t]):
            continue                 # Init, or what an earlier preset already is: the first keeps it
        out[b][t].append({"effect": p["effect"], "name": p["name"], "values": v})
    for ps in (ps for b in BLOCKS for ps in out[b]):   # each effect's together, the effects in the order they first come
        first = {}
        for p in ps:
            first.setdefault(p["effect"], len(first))
        ps.sort(key=lambda p: first[p["effect"]])
    return out


def entry_name(users):
    names = list(dict.fromkeys(n for _, n in users))
    return names[0] + (f" (+{len(names) - 1})" if len(names) > 1 else "")


def build():
    presets = montage_presets()
    blocks = {}
    for b in BLOCKS:
        types = []
        for t, tname in enumerate(LABELS[b]):
            if t == 0:
                types.append({"type": 0, "name": tname})
                continue
            used = sum(1 << k for k in range(16) if ROMT[b][t][0][k] != UNUSED)
            types.append({"type": t, "name": tname, "used": used, "init": norm(b, t, ROMT[b][t][1]), "presets": presets[b][t]})
        blocks[b] = types
    sections = {}
    for where, name, d in PERFS:
        values = []
        for pid in SECTION:
            values.append(word(d, pid))
        for b in BLOCKS:   # unused slots as 0, as the per-type lists have them
            t = values[SECTION.index(f"fx.{b}.type")]
            for k in range(16):
                i = SECTION.index(f"fx.{b}.p{k + 1}")
                if ROMT[b][t][0][k] == UNUSED:
                    values[i] = 0
        sections.setdefault(tuple(values), []).append((where, name))
    chain = lambda v: " / ".join(LABELS[b][v[SECTION.index(f'fx.{b}.type')]] for b in BLOCKS)
    secs = [{"name": entry_name(u), "chain": chain(v), "values": list(v)} for v, u in sections.items()]
    secs.sort(key=lambda s: (s["chain"], s["name"].lower()))
    return {"_generated": "by tools/make_fx_presets.py from presets/fx/montage_effect_presets.json, src/fs1r/rom_tables.cpp and the factory and "
                          "bonus performances. Do not hand-edit.",
            "sectionParams": SECTION, "blocks": blocks, "sections": secs}


def dump(data):
    """One entry per line, so a diff of the file reads entry by entry."""
    lines = ["{", f' "_generated": {json.dumps(data["_generated"])},', f' "sectionParams": {json.dumps(data["sectionParams"])},', ' "blocks": {']
    for bi, b in enumerate(BLOCKS):
        lines.append(f'  "{b}": [')
        types = data["blocks"][b]
        for ti, t in enumerate(types):
            if t["type"] == 0:
                lines.append(f'   {json.dumps(t)}' + ("," if ti + 1 < len(types) else ""))
                continue
            lines.append(f'   {{"type": {t["type"]}, "name": {json.dumps(t["name"])}, "used": {t["used"]}, "init": {json.dumps(t["init"])},')
            items = t["presets"]
            lines.append('    "presets": [' + ("" if items else "]"))
            for i, e in enumerate(items):
                lines.append("     " + json.dumps(e, ensure_ascii=False) + ("," if i + 1 < len(items) else ""))
            if items:
                lines.append("    ]")
            lines.append("   }" + ("," if ti + 1 < len(types) else ""))
        lines.append("  ]" + ("," if bi + 1 < len(BLOCKS) else ""))
    lines.append(" },")
    lines.append(' "sections": [')
    for i, s in enumerate(data["sections"]):
        lines.append("  " + json.dumps(s, ensure_ascii=False) + ("," if i + 1 < len(data["sections"]) else ""))
    lines.append(" ]")
    lines.append("}")
    return "\n".join(lines) + "\n"


def main():
    text = dump(build())
    if "--check" in sys.argv:
        if not OUT.exists() or OUT.read_text(encoding="utf-8") != text:
            print(f"{OUT.relative_to(ROOT)} is not what tools/make_fx_presets.py writes: run it", file=sys.stderr)
            return 1
        return 0
    OUT.write_text(text, encoding="utf-8", newline="\n")
    d = json.loads(text)
    counts = {b: sum(len(t.get("presets", [])) for t in d["blocks"][b]) for b in BLOCKS}
    print(f"wrote {OUT.relative_to(ROOT)}: {counts} Montage effect presets, {len(d['sections'])} sections of {len(PERFS)} performances")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
