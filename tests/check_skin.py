#!/usr/bin/env python3
"""The skin's views take every colour from the palette, skin.json's "colours" (docs/editor.md, Look).

    python tests/check_skin.py

Fails on a colour written out in a view ("#25292cff"), and on a name the palette lacks, which the editor
would draw in the widget's own default without a word. "@op{op}_line" has to match a name for some value.
"""
import json
import pathlib
import re
import sys

SKIN = pathlib.Path(__file__).resolve().parent.parent / "plugin" / "skin"


def strings(node):
    """Every string value under a JSON node."""
    if isinstance(node, str):
        yield node
    elif isinstance(node, (dict, list)):
        for child in node.values() if isinstance(node, dict) else node:
            yield from strings(child)


def fault(text, palette):
    """What is wrong with a string as a colour, or None."""
    if re.fullmatch(r"#([0-9a-fA-F]{6}|[0-9a-fA-F]{8})", text):
        return "is not from the palette"
    ref = re.fullmatch(r"@([\w{}]+)(/.*)?", text)
    if not ref:
        return None
    name = re.sub(r"\{\w+\}", r"\\w+", ref[1])
    if not any(re.fullmatch(name, colour) for colour in palette):
        return "names no palette colour"
    if ref[2] and not re.fullmatch(r"/[0-9a-fA-F]{2}", ref[2]):
        return "has an alpha that is not two hex digits"
    return None


def main():
    palette = json.loads((SKIN / "skin.json").read_text(encoding="utf-8"))["colours"]
    views = sorted((SKIN / "views").glob("*.json"))
    faults = 0
    for view in views:
        for text in sorted(set(strings(json.loads(view.read_text(encoding="utf-8"))))):
            if why := fault(text, palette):
                print(f"{view.name}: {text} {why}")
                faults += 1
    print(f"check_skin: {len(views)} views, {len(palette)} colours, {faults} faults")
    return 1 if faults or not views else 0


if __name__ == "__main__":
    sys.exit(main())
