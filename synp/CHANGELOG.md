# Changes

## Revision 1, 2026-12-10

The first revision. It describes the format as the FS1x editor and FSVR's `patch-library` branch read and write it on
that day:

- `.synp` patches, `meta.json` version 1;
- `pack.json` schema 2, `index.json` version 1, `library-state.json` version 1;
- catalog schema 1.

## Revision 2, 2026-12-10

Before any app writes `.synp` files in bulk; nothing released read revision 1. No version number changes
(format.md section 9).

- **Compressed entries** (format.md 3.2). Entries are deflated, except media (`ogg`, `jpg`, `png`, `webp`) and any entry
  that deflating does not make smaller. A writer may still store every entry.
- **Content, not bytes, is what stays put** (3.2, 3.5). A patch's content hash is over its entry names and unpacked
  bytes; a writer never rewrites a patch whose content is unchanged. The vectors compare content for deflated writes and
  bytes for stored ones.
- **Loads by type** (3.1). The payloads of one type are one load, in the order listed; a reader takes the first type it
  can load. A writer must write `payload`.
- **Split SysEx** (3.1). A patch of several things should keep its SysEx as `data/performance.syx`,
  `data/voice-<n>.syx`, `data/fseq.syx` …; never `patch.syx` and `data/*.syx` both, and `patch.syx` wins if a file has
  both.
- **Exploded patches** (3, 7.2). A `<name>.synp/` folder holding `meta.json` or `patch.syx` is a patch, never a
  section. A `.synpack` holds its patches exploded; readers also take `.synp` zips inside it.
- **`meta.analysis`** (4, 5): what a tool measured from a render, its `tags` the patch's generated tags.
- **`index.json`** (7.4): `files` gains `content`; an exploded patch is one file; the column `generated`.
- **Catalog schema 2** (catalog.md): `files.content`, and tags of source `generated`.

## Revision 2, clarified, 2026-12-10

Found by the C++ port of the catalog's queries; both implementations already did this.

- **The query text** (catalog.md 3.1): what space is (JavaScript's `\s`), which quotes are dropped, letters and numbers
  as Unicode 16.0's categories L and N, lower case as Unicode's full default lower-casing; the query's `kind` and
  `synth` taken as given, its tags' keys lower-cased.
- **Case ignored** (3.2) folds A to Z only, as SQLite's `lower()` and `NOCASE` do.
- **`<patch key>#<n>`** (3.5) allows leading zeros.
- **`pack_stamps`** gives the packs in id order: `ORDER BY id` in `sql/catalog.sql`, the one change to what runs.

## Both implementations here, 2026-12-10

No change to the format.

- **`ts/`**, `@synp/core`: the TypeScript of the FS1x editor, moved here. Its test runs every case and checks the SQL
  text it embeds against `sql/`.
- **`cpp/`**: the C++17 of FSVR's `patch-library` branch, moved here, with a port of the catalog's queries. Its runner,
  `synp_conformance`, runs every case, the queries included.

## The library's interface, a draft, 2026-12-10

[library.md](spec/library.md): the library an app opens with its folders and talks to through JSON requests. It finds
the packs and keeps the catalog current, keeps the user's state, and makes every change to the files, with history, a
trash and a journal for undo; adapters and services are what the app gives. `conformance/library/` holds its first 14
cases, written by hand. No change to the format.
