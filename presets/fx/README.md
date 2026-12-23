# Effect presets

`effect_presets.json` is the source of the Effects page's Preset menus: by block (`ins`, `var`, `rev`) and effect type, each preset's name and its sixteen raw values, a slot the type has not got as 0. The values were converted from another Yamaha synthesizer's effect presets, with delay times at 120 BPM; the converter is not in this repository.

- A name is there once per type, has at most 18 characters, and says what the setting does. Those that would share one are numbered: Basic 1, Basic 2.
- `group` puts a preset in a submenu, for the types with too many for one column.

Run `python tools/make_fx_presets.py` after changing it, which writes `plugin/generated/fs1r_fx_presets.json`; `tests/check_presets.py` fails when that file is stale.
