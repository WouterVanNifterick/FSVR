# synp: one patch library for synths and plug-ins

`synp` is a file format and a library for synth patches: a patch file (`.synp`), a pack of patches (`.synpack`), and
a SQLite catalog that lists every patch and every voice inside one, across all packs.

It began in the FS1x editor (Montage repository) and in FSVR. Both apps use it, and any plug-in, editor or console
tool can.

## What is in this repository

| Folder | What it holds |
| --- | --- |
| `spec/` | The format, normative: [format.md](spec/format.md) (patches, packs, metadata, tags, keys) and [catalog.md](spec/catalog.md) (the SQLite catalog and its queries); [library.md](spec/library.md), the interface an app opens the library through (a draft) |
| `sql/` | The catalog's SQL, which every implementation runs verbatim: [schema.sql](sql/schema.sql) and the named statements of [catalog.sql](sql/catalog.sql) |
| `conformance/` | Language-neutral test vectors: inputs and the outputs every implementation must give ([README](conformance/README.md)) |
| `ts/` | The TypeScript implementation, `@synp/core` ([README](ts/README.md)) |
| `cpp/` | The C++17 implementation: the format, the catalog and its queries ([README](cpp/README.md)) |
| `docs/` | Overview, user guide and integration guides (to come) |

## Two implementations, one test suite

There are two implementations of the library:

- **C++17** for plug-ins and native apps.
- **TypeScript** for web pages, Node and the FS1x editor.

Each runs natively where it is used. One spec, one set of SQL files and one conformance suite keep them identical: a
change to the format changes the spec, the vectors and both implementations together.

Both are here: the TypeScript in `ts/`, the C++ in `cpp/`. Each runs every case of `conformance/` in its own test
suite.

## How the apps take it

Each app keeps a copy of this repository and keeps it in step with this one, as FSVR keeps `hollow/`:

- Montage holds it in `src/synp/`.
- FSVR holds it in `synp/`.

A copy is never edited in place. A change is made here, committed, and copied over by the app's sync script, which
writes `SYNP.stamp`: this repository's commit and a hash of the files copied. An app's tests check that the copy still
matches its stamp.

## Licence

- **Code:** MIT ([LICENSE](LICENSE)).
- **Spec and documents** (`spec/`, `docs/`): CC BY 4.0 ([LICENSE-spec](LICENSE-spec)).
- **Conformance vectors:** MIT, as code. They hold no material from any synth maker: their SysEx is made up.
