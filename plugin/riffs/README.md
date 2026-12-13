# Category riffs

What the Browser's Play button (and Space) plays for a patch that holds no riff of its own: the riff of its FS1R category, as the FS1x editor's packs pick the riff a preview clip plays (Montage's `CATEGORY_PHRASE`). `plugin/CMakeLists.txt` embeds them, and `kCategoryRiffs` in `plugin.cpp` maps each category to one.

They are ours (licence `own`), copied unchanged from Montage's `src/library/riffs/own` at 42987505f, where their `.riff.json` sidecars say what each is. Each is a Standard MIDI File, format 1, 960 ticks a quarter note, its notes on channel 1, as the on-screen keyboard plays. FSVR reads them with synp's `readRiff` (synp's format.md 3.6) and plays one in whole passes until it has lasted 5 s, at most four.

| Riff | Categories | One pass |
| --- | --- | --- |
| `keys.mid` | Pf, Gt, Sc, Co, and a patch with no category | 4.0 s |
| `bells.mid` | Cp, Et | 4.5 s |
| `organ.mid` | Or | 4.0 s |
| `bass.mid` | Ba | 2.6 s |
| `strings.mid` | St, En | 4.4 s |
| `brass.mid` | Br | 4.0 s |
| `slow-lead.mid` | Rd, Pi | 6.4 s |
| `lead.mid` | Ld | 3.8 s |
| `pad.mid` | Pd, Vo | 6.0 s |
| `held.mid` | Fx, Se, Wv, Sq | 6.0 s |
| `hit.mid` | Pc, Dr | 4.0 s |
