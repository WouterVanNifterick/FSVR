# src/analysis: how a patch sounds, measured

**Ours.** No host and no Windows in it.

| File | What |
|---|---|
| `analysis.h` | what a performance or voice loads to be heard (`dumpsOf`, as the plug-in resolves its parts' voices and its Fseq), the probe (C4 at velocity 100, 2 s held and 2 s of release), the centroid and the attack as the FS1x editor measures its clips, and the `character:` tags at FSVR's fixed thresholds |
| `store.h` | the result as `meta.analysis`'s object (synp's `format.md`, section 4), and `analysis.json`, where the results go that no `.synp` of the user's can hold |

The plug-in's Analyse Sounds and `fsvr_console analyse` use them; [docs/patch_store.md](../../docs/patch_store.md) has the thresholds, the factory set's spread they come from, and where each result is kept.
