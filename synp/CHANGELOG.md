# Changes

## Revision 1, 2026-12-10

The first revision. It describes the format as the FS1x editor and FSVR's `patch-library` branch read and write it on
that day:

- `.synp` patches, `meta.json` version 1;
- `pack.json` schema 2, `index.json` version 1, `library-state.json` version 1;
- catalog schema 1.

## Planned for revision 2

These changes come before any app writes `.synp` files in bulk; until then nothing released reads the format:

- **Compressed entries.** Entries are deflated, except media (`ogg`, `jpg`, `png`, `webp`) and any entry that deflating
  does not make smaller.
  - What has to be stable becomes the content, not the bytes. A writer never rewrites a file whose content (entry names
    and unpacked bytes) is unchanged.
  - The vectors compare content; byte-equal output is kept only for stored writes.
- **Split SysEx by default.** Multi-message patches are written as `data/performance.syx`, `data/voice-1.syx` …
  `data/fseq.syx`. A patch holds either `patch.syx` or `data/*.syx`, never both. All SysEx payloads together are one
  load.
- **Exploded patches inside a `.synpack`.** A pack zip holds its patches as `<name>.synp/` folders, one zip level deep.
  Readers also take nested `.synp` zips.
- **The `content` column.** `index.json` gains it: the SHA-256 of a patch's content.
- **`meta.analysis`.** The descriptors and tags measured from a render. The catalog keeps them as tags of source
  `generated`.
- **Catalog schema 2.** The tag source `generated`, and `files.content`.
