# src/selftest: the engine self check

| File | What |
|---|---|
| `selftest.cpp` | `selftest()`: the engine's invariants, the filter and effect hosts' pinned register streams, the display tables and EG plots, the effect paths. Run by `engine_selftest` (ctest) and `fsvr_console -selftest` |
| `patchfiles.cpp` | `selftest_patchfiles()`, which `selftest()` runs: `src/patchfiles/` driven with small files built in the test, one per format and container |
| `synp_conformance.cpp` | `synp_conformance <synp folder>`, a program of its own: `synp/` checked against its stamp, then the patch library's conformance vectors (`synp/conformance`, revision 2) run against `src/patchfiles`, a `.synp` read from a file or an exploded folder, its loads, its bytes written stored and its content; built with the plug-in (`FSVR_SYNP_CATALOG`), the catalog's vectors against `plugin/catalog.cpp` too. `build.bat test` runs it, and `ctest` as "synp" |

Add a check here for any engine behaviour a refactor could silently move.
