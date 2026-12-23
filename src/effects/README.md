# src/effects: the effects

The FS1R's effect section: reverb, variation, insertion and the mixer, as plain DSP functions over one shared state, plus the effect host that programs them. **Matches the FS1R**: it computes exactly what the FS1R's effect programs compute, so a difference is a bug, and `dsp_check` says so.

| File | What |
|---|---|
| `effects.h`, `.cpp` | `Effects`: the section. Runs the host, its LFOs and the five loaded programs once per sample, and starts the section over on a performance load. Ours: `runDry`, a section loaded with No Effects as `dry.cpp`'s steps alone, and `noEffects`, a performance's common bytes with No Effects, for the bypass |
| `programs.h` | `State` (registers, cells, delay memory) and the program list. Start here |
| `base.cpp` | the base program: mixer, sends and returns, master EQ, the reverb |
| `aux_window.cpp` | the send-level smoothers. Hand-written, the style the rest should move towards |
| `dly_mNN.cpp` | the reverb delay window's programs |
| `var_mNN.cpp` | the variation window's programs (`var_m07.cpp` the 3-band EQ, hand-written) |
| `ins_mNN.cpp` | the insertion window's programs |
| `dry.cpp` | `dry_base` and `dry_windows`: what a section loaded with No Effects still computes on the way to the DAC, sliced from `base.cpp`, `aux_window.cpp`, `dly_m00`, `var_m00` and `ins_m00` with the words No Effects leaves at zero folded away. Bit for bit the full section's output (selftest 6c). **Ours**, for the bypass (`docs/Differences.md`) |
| `click.cpp` | `clickResponse`: one block's program on a click, for the editor's delay plots and the reverbs' Early plots; `reflectionsLast`: when an early reflection type's last one sounds; `tailResponse`: how much of a reverb is still to come, tone by tone, for its Decay plot. A reverb shares delay lines and cells with other blocks' programs, so its click runs through all of them. **Ours**; the section does not use it |
| `sweep.cpp` | `sweepResponse`: the same at moments along a modulation effect's LFO or a pitch changer's sliding delays, and `touchResponse` along a tone that comes into a touch wah and stops, for the editor's plots of them. **Ours**; the section does not use it |
| `drive.cpp` | `driveResponse` and `dynamicsResponse`: how loud a tone comes out of a compressor, gate, distortion, amp simulator, Lo-Fi or a wah's distortion at each level, its wave, and how fast the gain follows, from the block's own program, for the editor's drive plots. **Ours**; the section does not use it |
| `filter.cpp` | `filterResponse`: how loud one filter of an effect or the master EQ leaves each tone, from the words the host designs, or a wah's or the Harmonic Enhancer's own program, for the editor's EQ plots, and `wahAlone`, the bytes that leave a wah by itself. **Ours**; the section does not use it |
| `host/` | the effect host (**Matches the FS1R**): performance bytes into parameters, LFOs and coefficients. `effect_host.h` is its interface, `fx_*.cpp` one file per effect family. `designWords` (`fx_design.cpp`) is a filter's words alone, which `designFilter` stores and `filter.cpp` reads (`EffectHost::designs` lists the designs a load makes) |

Each program file's header names the effect types that load it. `NN` is the FS1R's program number in its window; the `*_m11`/`*_m14` programs are the clear programs that silence a window. A clear program's body is a run of writes that zero its window's registers, and the host loads it to silence a window while it reprograms it; the FS1R's chip runs it for as long as the upload takes, so `Effects::load` runs it once, an upload costing no samples here.

## Rules
- Bit-exact: built without FMA contraction. `dsp_check` pins the output; ctest runs it. A readability rewrite of a program must leave `dsp_check` and the bench hash unchanged.
- The host talks to the section only through `dsp/sink.h`.
- A new type inherits nothing. Registers, cells and delay memory are each one program's state and the next program's something else, so a window reload clears what the clear program cannot reach and a performance load clears the lot, with a fade over the mixer words that land with it. The reasoning, and what the FS1R can and cannot do, are in `docs/Differences.md`; the invariants are checks 5b and 5c of `src/selftest/selftest.cpp`.
