# Patch files: the library as folders of patches

Every patch is one file, a bank is a folder, and nothing in a file points at another file. The proposal is from the developers' thread of 2026-11-30; the proof of concept is on the branch `patch-store-poc`, and this branch, `patch-library`, moves it onto the patch library's format, synp, which the FS1x editor writes too; its spec, SQL and conformance vectors are a repository of their own, copied into `synp/` (below, synp). Neither branch is merged. This page says what it does, what it does not do yet, and what was measured.

## The file

A patch file is a `.synp`: a zip of `meta.json` and the payloads beside it, revision 2 of synp's format (`synp/spec/format.md`).

```
014 Solid Bass.synp
├── meta.json             what the sysex cannot say, and what each file below holds
└── data/
    ├── performance.syx   the performance
    ├── voice-1.syx       the voice of part 1, sent to part 1
    └── voice-2.syx       the voice of part 2, sent to part 2
```

The sysex is split by what each file holds, synp's split SysEx: the performance bulk, the voice of each part it plays, each sent to the part it plays on, and its Fseq as `data/fseq.syx`, a file each. `meta.json`'s `payload` lists them in the order they are sent, each with what it `holds`; one after another they are the stream an FS1R takes as it is. A voice with its Fseq is `data/voice.syx` and `data/fseq.syx`. A voice or an Fseq alone stays one file, `patch.syx`, as does a DX7 voice: its VCED after its ACED when it has one, which a DX7 takes as it is. A voice or an Fseq that no performance plays is a file of its own.

```json
{
  "format": "synp",
  "version": 1,
  "uid": "01KC4ZQ8V0T3N2M6Y5X8B7R9DW",
  "name": "Solid Bass",
  "kind": "performance",
  "synth": "fs1r",
  "category": [
    "Bass"
  ],
  "categoryNative": "Ba",
  "creators": [
    "someone"
  ],
  "created": "2026-12-10",
  "tags": [
    "DX7",
    "character:Warm"
  ],
  "payload": [
    {
      "file": "data/performance.syx",
      "type": "sysex",
      "holds": [
        "performance"
      ]
    },
    {
      "file": "data/voice-1.syx",
      "type": "sysex",
      "holds": [
        "voice"
      ]
    },
    {
      "file": "data/voice-2.syx",
      "type": "sysex",
      "holds": [
        "voice"
      ]
    }
  ],
  "contents": [
    {
      "kind": "voice",
      "name": "Bass 1",
      "part": 1
    },
    {
      "kind": "voice",
      "name": "Sub",
      "part": 2
    }
  ],
  "origin": {
    "file": "ROM1A.syx",
    "imported": "2026-12-01"
  }
}
```

- **The uid** is a ULID, given once when FSVR first writes the file, and kept through renames, moves and edits. What a user keeps about a patch hangs on it (below).
- **The name and the category** are the sysex's own. `meta.json` repeats them so the file can be read without knowing the FS1R's bytes, and FSVR rewrites both when the patch is renamed or recategorized. `category` is a list of MIDI 2.0 program categories, the one the FS1R's category maps onto first; `categoryNative` is the FS1R's own code.
- **`contents`** lists what the patch holds that loads alone, as the FS1x editor lists it: for a performance, the voice of each part it plays (`part`, 1 to 4; a part that is Bank Off or receives nothing plays none) and then its Fseq; for a file of several patches, each performance, voice and Fseq, a kind at a time. A file of DX voices lists nothing. An item's place in it is its entry number.
- **`synth`** is `fs1r`, or `dx7` for a file of DX voices.
- **Tags** are plain words or `key:value`, split at the first colon. These are the creator's; the user's own are kept apart.
- **`analysis`** is what a tool measured from a render of the patch. FSVR writes none and keeps one as it was; its `tags` are the generated tags, which the catalog keeps apart from the creator's. One that is not an object is dropped, with a problem.

The file is written as the FS1x editor writes it, so the same patch has the same content from either:

- **Deflated**, each entry, but media (`.ogg`, `.jpg`, `.jpeg`, `.png`, `.webp`) and an entry that deflate does not make smaller, which are stored. Each entry has its CRC-32, its name in UTF-8 with the zip's UTF-8 flag, and the date 1980-01-01, the entries in name order (`meta.json` among them, by UTF-16 code units). FSVR's deflate is its own (`zip::deflate`) and the editor's is the browser's, so the two may pack a patch into different bytes, though never different content. Written stored (`synp::writeStored`), the same patch is the same bytes from either, which synp's vectors pin.
- **Its content**, the SHA-256 of a line `<SHA-256 of the entry> <name>` for each entry, `meta.json` among them, in name order (`synp::content`), is what a save compares. A save that would not change it writes nothing:
  - an edit of a patch's attributes that changes nothing;
  - Save to Bank of a performance as it was;
  - Export Preset, or the Init Patch saved, over a file of the same patch. The same sysex is the same patch, so the file keeps its uid and what it says.
- **`meta.json` as JavaScript's `JSON.stringify(meta, null, 2)` writes it**, then a newline: the members FSVR knows in the format's order, the others after them in the order they came, numbers and escapes as JavaScript writes them (`synp/cpp/include/synp/json.h`).
- **What this version does not know is kept.** A member of `meta.json` it has no name for, and any other file in the zip, are written back when FSVR edits the file.

A patch can also be a folder named `<name>.synp` that holds `meta.json` or `patch.syx`, its entries the files in it, held to a zip's limits (4,096 entries, 64 MiB). A `.synp` folder holding neither is a folder like any other. FSVR reads such a folder in the library and in a `.synpack`, and writes it again file by file, only the files that changed.

Payloads: the payloads of one type are one load, sent in the order `meta.json`'s `payload` lists them, and FSVR loads the sysex one. Without the list, or when none of its files is there, that load is `patch.syx`, or else every `data/*.syx` in name order. A patch that holds `patch.syx` is read without its `data/*.syx`, listed or not. A patch holding only another plugin's state, or only an FS1x document, says so and is not loaded.

When FSVR writes a patch, the sysex it held before goes, wherever it was kept, and FSVR writes its own. The payload list is always written: FSVR's files take the place of the first sysex payload, and any other payload stays as listed.

### FSVR's older `.fsvr`

An `.fsvr` from before the patch library is XML with the sysex in base64, `<fsvr version="1">`. Import still reads one: it plays, and Save writes it as a `.synp` into a bank; an `Init.fsvr` still plays as the Init Patch until Use Current writes an `Init.synp`. The proof of concept's zip `.fsvr` (a `meta.json` and a `patch.syx`, `"fsvr": 2`) was never released, and is not read: synp refuses it (synp's `format.md`, 3.4), and FSVR reads no zip but a `.synp`. A library folder holds `.synp` files only.

## The library

```
Documents/FSVR/Library/
├── DX7 Cartridges/
│   ├── pack.json
│   ├── ROM1A/
│   │   ├── 001 BRASS 1.synp
│   │   └── 002 BRASS 2.synp ...
│   └── ROM1B/ ...
├── My Presets/
│   └── Fat Pad.synp
├── Rave Stabs.synpack     a pack zipped, written through synp's library
├── Old Bank.syx           a bank as every bank was: still read, never touched
└── Deleted/               where a deleted file or folder goes
```

- A folder that holds patch files is a bank. A folder that holds only folders groups them. Folders nest six deep.
- A bank's files are read in name order. An imported bank numbers its files so that order is the source's: `014 Solid Bass`. The number is the performance's place in the bank. Voices and Fseqs that no performance plays count apart, `V003` and `F001`.
- A folder in the library's own is a pack. Its `pack.json` (schema 2) says what it is: FSVR writes one when it imports a folder, with an `id` made from the folder's name, a uid, the title, the `user` flag and where it came from, and keeps its `id` and title in step when the folder is renamed. A `collection.json`, and the proof of concept's `bank.json`, read as one.
- A `.synpack`, a pack's folder zipped, in the library's own folder is read as banks: the pack, and a bank for each folder in it. It is written through synp's library alone, which writes the file again whole (synp's `spec/library.md` 8.5), when that library says it may change: its `pack.json`'s `owner` is `own`; one with no owner is a third party's and read only until Make It Mine on its menu sets it (3.4). Import copies one into the library as it is. A read-only one's banks are listed after the built-in ones and ahead of the folders and `.syx` files, wherever the file sorts among them, and its patches are numbered after the user's own; one that may change is listed where it sorts among the user's banks, its patches numbered with theirs.
- A pack's `pack.json` of schema 1 reads as schema 2 does (synp's `parsePack`): its `creator` is the vendor and its `cover` the `image`. Set Cover Image... writes the pack's `pack.json` as schema 2.
- A patch file that holds no sysex, another synth's (FS1x's packs hold 120 such, `synth` `fs1x`), is not listed and is no error; the bank's card counts them, and a folder of nothing else is no bank.
- A `.syx` or `.fs1` in the library's own folder is a bank as before. Convert to Patch Files, on the bank's right-click menu, makes a folder of it and moves the `.syx` to Deleted.

## The user's state

What the user keeps about a preset is not part of the patch: a star, a colour mark, junk, their own tags, and the rating an earlier FSVR gave it (FSVR keeps ratings, but no longer shows or sets them). A factory or Bonus preset takes them without its read-only bank changing, and an update of a pack loses nothing. `Documents/FSVR/library-state.json` keeps them for every instance, by each item's key:

| Key | For |
|---|---|
| `u:<uid>` | a patch file's patch itself: its performance, or the one voice or Fseq the file holds |
| `u:<uid>/<n>` | the n-th entry of its `contents`, from 0: a performance's voices and its Fseq |
| `h:<16 hex digits>` | anything else, by the SHA-256 of its sysex: a factory preset, a `.syx` bank's, a file with no uid yet |

```json
{
  "format": "synp-state",
  "version": 1,
  "items": {
    "u:01KC4ZQ8V0T3N2M6Y5X8B7R9DW": {
      "rating": 4,
      "tags": [
        "live"
      ]
    }
  }
}
```

- A patch file keeps its state through a rename, new attributes and Save over it: its uid does not change. A `.syx` bank's item is known by its bytes, and its state moves to its new bytes when it is renamed or recategorized.
- When FSVR writes a file that had no uid (a `.synp` another writer made without one), it gives it one and moves what its items' `h:` keys held to their `u:` keys. Convert to Patch Files moves them from the `.syx` bank's items to the same data in the new files.
- `Ratings.json`, where FSVR kept ratings by a hash of the bytes before, is read once into `library-state.json` when there is none yet, and left where it is.
- The Tags column shows the creator's tags, less those the user hid (`hidden`), then the user's own. `rating` and `tags` are read and kept; nothing in FSVR sets them.
- A `library-state.json` FSVR cannot read is left as it is, and nothing is written over it.

## The catalog

`Documents/FSVR/catalog.sqlite` lists every item of the library in the patch library's tables (schema 4, `synp/spec/catalog.md`; `library_catalog.cpp` gives no file or item its `content`, so this file does not fold copies into one row, where the library's own catalog does for a file of one patch), made by synp's own SQL as the FS1x editor's is, so that a browser or a host listing presets can find an item by its words, kind, synth, category, pack or tags without opening a file. A performance file's voices carry the part they play (`part`, 1 to 4), so the file is one sound: a query with `entries: "programs"` lists the performance and none of its voices.

- **Packs.** Each bank at the top of the library is a pack, in the order the Bank column shows them:

  | Bank | Pack's root | Owner | Flags | Writable |
  |---|---|---|---|---|
  | the factory set and the other built-in banks | `packs` | `yamaha` (Templates: `third-party`) | `factory` | no |
  | a folder | `user` | its `pack.json`'s, else `own` | its `pack.json`'s, else `user` | yes |
  | a `.synpack` | `added` | its `pack.json`'s, else `third-party` | its `pack.json`'s | no |
  | a `.syx` | `user` | `own` | `user` | yes |

  A folder's or a `.synpack`'s `pack.json` also gives the pack's id, uid, title, vendor, status, category and image. Its folders are the files' sections.
- **Items.** A patch file is an item, with its `contents` under it as entries, keyed `u:<uid>` and `u:<uid>/<n>` as the user's state keys them, so a rating joins on `key`. A file of one voice or one Fseq lists it as its entry 0 as well, as the editor's `contentsOf` does; the rating is the patch's.
- **Items of a bank.** A `.syx` bank, and a built-in one, is an item of kind `bank`, with its performances, voices and Fseqs under it, each numbered among its kind (`program`). A file of one patch is that patch.
- **What an item says.** A patch file's `meta.json` gives its name, kind, synth, category, `categoryNative`, creators, group, variant and primary, and else its sysex does. The creator's tags go into `tags` as source `creator`, and the generated ones (`meta.analysis.tags`) as source `generated`. The user's tags do not, since the user's state is not in the catalog.
- **Files.** A `.synp`'s row keeps its content hash (`content`), a `.synp` in a `.synpack` too. An exploded patch is one file: its folder's path, format `synp`, its size the sum of its entries'.
- **Variants.** The patches of a pack that share a `group` fold into one row: its primary, else its first.
- **Words.** `items_fts` holds each item's words as `items_words` gives them, as the editor's builder puts them in, so that the editor's `removePack` takes a pack out of FSVR's catalog as it does out of its own.
- **When it is made.** The worker looks at the library once a second. The catalog is made again once the library has gone two looks without a change, so a run of edits or an import makes it once:
  - Its rows are read while the library is held, in 10 to 30 ms for check_plugin's library, and the file is written on a thread of its own.
  - It is skipped when the catalog there was made of the same library: its `meta` holds the stamp of what it was made of.
  - It is written in a file beside the catalog, which then takes its place.
  - When a reader holding the catalog open keeps the new one out, FSVR tries again on the next look.
  - Deleting it loses nothing.
- FSVR itself reads nothing from it yet.

## What Import does

Loading a file converts it. Each performance takes along the voices and the Fseq it plays:

- those that came right after it in the file, as before;
- **those its parts name by number in the same file.** An FS1R's own dump holds 128 performances that name its 128 Int voices by number. Each performance gets a copy of its voices, so a file no longer depends on the bank it sits in, on the other files, or on the order of the library.

A factory voice a part names stays a reference: the ROM does not change.

A folder of files comes in as a folder of banks, under the folders the files were in. A file that holds one patch becomes a patch of the folder it was in. This holds when each file reads on its own. Files that need each other (a DX7II's supplement in one file and its bank in the next, a performance bank that names voices in another file) are read together into one bank, as before.

A bank of more than 1,024 patches stays one `.syx`. A merged DX7 file can hold 40,000 voices, and that many files in one folder is no library.

A DX performance is kept as the FS1R performance FSVR built from it at import. Until now it was built again on every read, so a later change to that mapping does not reach a bank imported earlier. A DX voice with no performance is still given one on every read, and only the voice is stored.

## The browser

- The Bank column is the Library: a tree with an icon for the built-in banks, folders and `.syx` files.
- A folder's row shows everything in it and in the folders under it.
- Tags. Import sets `DX7` and `Fseq` from what the patch holds, and the search box finds them.
- The list is the patch library's search (synp's `Library`, `synp/spec/library.md`), with stars, colour marks, junk, the filters read from the sysex (`feature:` tags) and Similar, as synp's `spec/browse.md` describes a browser; `docs/editor.md` has the rest.
- A voice a performance's file holds is shown by its name in Parts, since no bank and number finds it. The same voice in several performances' files is listed once on the Voices tab.
- Edit Attributes has Tags, Author and Notes for a patch file. They go into `meta.json`, Author as its `creators` (several split at commas).
- Rename renames the file after its number. Delete moves the file, or the folder, to Deleted. Save to Bank writes one more file, or writes the same file again and keeps its tags.
- Patches dragged onto a bank are copied into it, or with Shift moved. A patch file of a folder bank goes whole through synp's `copy` or `move` into the bank's pack and folder, its meta, uid and state with it; a copy is a new patch, a new uid that links `derived-from` the old one. Any other patch, a `.syx` bank's or the factory's, goes as its sysex (a performance with the voices and the Fseq that came with it) to the end of the bank, as Save to Bank writes one, and a move then takes it out of its own bank. A read-only bank takes nothing, and its patches are copied, never moved.
- Export Current Preset writes a `.synp`, the same file a library folder holds.

## How patches sound: the analyser

`src/analysis/` gives a performance or a voice its `character:` tags (synp's `format.md`, section 5) from how it sounds, on one scale for every bank.

- **The probe.** A device in its init performance is loaded as the plug-in loads the patch: a performance, the voice each part plays (its file's, else the factory's preset by bank and number, else the bank's Int voice by number) sent to that part, and its Fseq when its Fseq part is set; a voice alone plays on part 1. Every part with a receive channel plays C4 at velocity 100, held 2 s, then 2 s of release, at 48 kHz, as `tools/fsvr_render.cpp` plays a note. Both channels' mean is measured.
- **The measures** are the FS1x editor's for its clips (Montage `src/formats/packs/src/clipCharacter.ts`), ported: the centroid is the power-weighted mean of the third-octave bands' centres (50 Hz up, a 1024-point Hann window every 10 ms) over the frames within 30 dB of the loudest; the attack runs from the onset (the first millisecond within 40 dB of the loudest, or the start of a swell) to the first millisecond within 3 dB of the loudest of the half second after it. A probe that stays under -100 dBFS is silent and gets no tags: the factory's eight FseqBase voices, which sound only under their Fseq.
- **The thresholds** are fixed, never relative to a bank: Bright at a centroid of 1000 Hz or more, Dark at 300 Hz or less, Fast at an attack of 1 ms or less, Slow at 50 ms or more. In between a patch gets no tag of the pair. They are round numbers set so that each end is about a fifth of the FS1R's factory set, as FS1x set its own from its clips' spread. `fsvr_console analyse -factory --dry` measured the 384 performances and 1,408 voices on 2026-12-11:

| | 10% | 20% | 50% | 80% | 90% |
|---|---|---|---|---|---|
| centroid | 223 Hz | 292 Hz | 490 Hz | 956 Hz | 1493 Hz |
| attack | 1 ms | 1 ms | 6 ms | 43 ms | 139 ms |

  At FSVR's thresholds 19.0% are Bright, 21.3% Dark, 22.6% Fast and 19.2% Slow (of the 1,784 that sound). FS1x's (1500 Hz, 400 Hz, 5 ms, 150 ms; its clips spread 394, 726 and 1528 Hz, 3, 9 and 87 ms) would call 9.9% Bright, 36.6% Dark, 49.3% Fast and 9.6% Slow: one held C4 is darker and starts sooner than a pack's riff. The performances alone spread 272, 458 and 884 Hz and 2, 11 and 74 ms; the voices alone 297, 498 and 999 Hz and 1, 5 and 33 ms.
- **Where a result goes.** A writable folder bank's `.synp` keeps it in its own `meta.analysis`: `{"version": 1, "renderer": "fsvr probe C4", "descriptors": {"centroidHz": 691, "attackMs": 2}, "tags": [...]}`, with `"silent": true` among the descriptors of a silent probe. Everything else (a `.syx` bank's items, the factory's, a `.synpack`'s, the part voices a performance's file holds) goes into `analysis.json` beside `library-state.json`, `{"schema": 1, "items": {"h:<16 hex digits>": <the same object>}}`, by the `h:` key of its sysex: so a copy of the same sysex anywhere has it too. An analysis of another version or renderer is made again.
- **What reads it.** FSVR's adapter gives every item it reads in a sysex its `feature:` tags and the store's result: a `.syx` bank's items, a `.synp` in a folder (since synp c58ec8f) and a `.synp` in a `.synpack` (since c0b4b08, which reads each patch from the pack file beside its `index.json`); each the patch itself, and its part voices where the adapter lists as many items as its `contents`, of the same kinds. The row then adds the tags its file gives (a folder `.synp`'s `meta.analysis`, a `.synpack`'s `index.json`) in a group (`character`, `feature`) the adapter gave none of (synp's library.md, section 4): so a pack from FS1x shows FS1x's Bright, Dark, Fast or Slow until FSVR has analysed it, and FSVR's from then on, while its `feature:` tags are FSVR's from the first. Analysing a writable folder's `.synp` puts FSVR's result in its `meta.analysis` in place of FS1x's; a `.synpack` is not written, so its patches' results go to `analysis.json`. The adapter's version carries the store's stamp, the first 16 hex digits of the SHA-256 of `analysis.json` as last read or written, so every bank and pack file is read again once a run ends and the Filters column counts the new tags.
- **Analyse N New Sounds** (`docs/editor.md`) runs on one thread, about a fifth of a second a sound on the desktop: the factory's 1,792 in some six minutes. `fsvr_console analyse <file|folder|-factory> [--again] [--store analysis.json] [--dry]` does the same from a shell, a line a sound, then the spread.
- **Not yet.** The rule goes by group, and nothing in the adapter's answer says "measured, none": where FSVR's result for a `.synpack`'s patch has none of Bright, Dark, Fast and Slow (a centroid between 300 and 1000 Hz, an attack between 1 and 50 ms), the adapter gives no `character:` tag, and the index's (FS1x's) still show.

## What it does not do

- **CLAP's preset discovery.** A host cannot list the library's patches yet. A provider would read the catalog, but the framework's CLAP entry (`hollow/`, changed only with Hollow's own copy) gives out the plug-in factory alone.
- **Hiding a creator's tag.** A creator's tags are read and shown, and kept when FSVR writes the file. The user's own tags (Add Tag..., a drop on a tag), stars, marks and junk are set, in `library-state.json`; a rating is kept as it is.
- **A pack's `items.json` and `index.json`.** Not read: a pack is read from its patch files.
- **Parameters the FS1R does not have.** Nothing writes them. They would go in an entry of their own beside the sysex.
- **MIDI bank and program by folder.** The Code column still shows U numbers, which are places in the list. They are in no file any more, but program change still goes by them.
- **The factory set as files.** It stays compiled in.
- **Show in Explorer.** The framework opens web links only.
- **A voice inside a performance's file cannot be deleted on its own.** It is the performance's.
- `docs/plugin_guide.md` still describes banks as `.syx` files.

`FSVR_LIBRARY_FORMAT=syx` in the environment keeps new banks as one `.syx` each, as on `main`. `tests/check_plugin.cpp` runs its older part that way, and has a part of its own for the patch files.

## synp

The patch library's spec, its SQL, its conformance vectors and its C++ library are synp's, a repository of their own that FSVR and the FS1x editor both take in. `synp/` is a copy of it and is never edited here: a change is made in synp, committed there, and copied over by `python tools/sync_synp.py <synp checkout>`, which writes `synp/SYNP.stamp`, the commit and a hash of the files copied.

- **The code.** FSVR builds synp's C++ library, `synp/cpp` (`add_subdirectory`, and `build.bat` compiles its format's three files with the engine): `synp` the format, which the engine and the console link, and in a plug-in build `synp_catalog`, the catalog and its queries, on the plug-in's SQLite. The plug-in's own code calls `synp::`; `src/patchfiles/container_fsvr.cpp`, `plugin/patchfile.cpp`, `library.cpp` and `library_catalog.cpp` are what is FSVR's of it.
- **The SQL.** The catalog runs `synp/sql/schema.sql` and the named statements of `synp/sql/catalog.sql`, which synp's build puts into `synp_catalog`.
- **The vectors.** `synp_conformance` (`synp/cpp/test/conformance.cpp`) first checks that `synp/` is the copy its stamp names. It then runs synp's vectors: JSON, tags, `meta.json`, keys, zip and `.synp`, 102 cases. Each `.synp` case reads a file or an exploded folder, and checks what was read, its loads, the patch written stored to the byte, and its content; written deflated, it must read back as the same content. `build.bat test` runs it, and `ctest` as `synp`.
- **The catalog's vectors.** In a plug-in build it also makes the catalog of `conformance/catalog/packs.json` in memory, compares each of its seven tables with `tables.json`, and asks it the 66 questions of `queries.json`: 175 cases in all. FSVR's browser does not ask the catalog anything yet.

## Checked against the FS1x editor

On 2026-12-10, with the editor's `@montage/patch-files` as it was that day, on revision 1 of the format, whose files were stored:

- FSVR made `.synp` files of 43 `.fsvr` presets; the editor read and wrote each again to the same bytes, its registry opened each as an FS1R performance with its metadata, and its `contentsOf` listed what each file's `contents` lists.
- The editor made `.synp` files of the same 43 presets; FSVR read and wrote each again to the same bytes.
- FSVR's Library imported the factory performances, the factory Fseqs, the Popular bonus set and the templates into 640 patch files; the editor wrote each again to the same bytes and listed the same `contents` for each.
- The editor wrote 300 patches whose `meta.json` holds what `JSON.stringify` writes in its less usual ways (exponents, `-0`, escapes, lone surrogates, names that are array indexes, names outside ASCII, deep nesting) and entries with names outside ASCII; FSVR wrote all 300 again to the same bytes.
- FSVR made its own patch of each of the editor's; the editor wrote each again to the same bytes.
- FSVR made the catalog of a library holding those 640 patch files and the editor's 43 presets as a pack, with the factory set: 6 packs, 684 patches and 3,697 items in all, in 0.27 s.
  - The editor's `@montage/library` searched it by words, `#category`, `@synth` and `kind:`, counted its facets, listed a performance's entries by their `u:<uid>/<n>` keys and found items by key.
  - Its `removePack` took every pack out, leaving no row and no word.

## Measured

On the proof of concept, before this branch's format: one run on one machine (Windows 11, NVMe, files just written and so in the system's cache), 2026-12-01. Nothing here says how a cold disk or a slow one does.

The repository's whole `presets/` folder was imported as patch files: 1,152 DX7 voices, 256 FS1R voices, 384 performances, 90 Fseqs and the four Bonus sets, 2,549 files and 3.4 MiB in all.

| What | Time |
|---|---|
| A new instance with those 2,549 files in the library | 766 to 871 ms over three starts |
| A new instance with an empty library | 570 ms |
| Import of 1,152 one-voice files | 8.2 s, about 7 ms a file |
| Import of the four Bonus dumps, 667 files | 4.2 s |

So reading, unzipping and listing 2,549 files costs 200 to 300 ms at start, about 0.1 ms a file.

The zip code was checked against Python's `zipfile` both ways: archives it wrote stored and deflated at levels 1 and 9 read back byte for byte, and what `zip::write` wrote passed its `testzip()`. 60,000 archives with bits flipped or the end cut off were refused or read, with no crash.

`check_plugin` failed now and then at the same line of its older part, "A013 did not load", on the proof of concept and on this branch, mostly while the machine was busy with something else. The check waited for the browser's list and then set `perf.bank`, while Save to Bank, which filled that list, was still about to set `perf.bank` back. The catalog's work after each change made that more likely, so the check now waits for the save to be done.

## Where the code is

| File | What |
|---|---|
| `synp/cpp/include/synp/json.h`, `synp.h`, `zip.h` | synp's: JSON as JavaScript reads and writes it; the format (`meta.json`, a `.synp` read and written, its loads and its content; tags, ULIDs, keys, categories; `pack.json`; `library-state.json`); the zip reader and writer, inflate and deflate |
| `src/patchfiles/container_fsvr.cpp` | a `.synp`, or an older XML `.fsvr`, read as the sysex it holds, anywhere a patch file is read |
| `plugin/patchfile.h`, `patchfile.cpp` | a patch file as the plug-in edits it: what its sysex says written over `meta.json` as read, the sysex split by what each file holds |
| `plugin/library.h`, `library.cpp` | the folders as banks, packs and `.synpack` files; a bank split into patches that each load alone; edits, renames and deletes as files; items' keys |
| `synp/cpp/include/synp/catalog.h`, `query.h` | synp's: the catalog's rows written into `catalog.sqlite` with synp's SQL, and its queries |
| `plugin/library_catalog.h`, `library_catalog.cpp` | the library's banks as the catalog's packs and their rows |
| `synp/cpp/test/conformance.cpp` | synp's conformance runner, on the format alone in `build.bat test`, with the catalog's tables and queries in a plug-in build |
| `synp/`, `tools/sync_synp.py` | the copy of synp, and the script that copies it over and checks it against its stamp |
| `synp/cpp/include/synp/library.h` | synp's: the library the browser asks, its search, steps, similar patches and the user's state |
| `plugin/library_adapter.h`, `library_adapter.cpp` | FSVR's adapter: an FS1R or DX7 `.syx` read as the library's items, with their categories, the tags their sysex gives and those the analyser kept |
| `src/analysis/analysis.h`, `analysis.cpp` | the analyser: what a patch loads to be heard, the probe, the centroid and the attack, the tags |
| `src/analysis/store.h`, `store.cpp` | where its results go: `meta.analysis`'s object, and `analysis.json` |
| `src/console/analyse.cpp` | `fsvr_console analyse`, and the spread it prints |
| `plugin/library_browse.h`, `library_browse.cpp` | the browser's link to the library, its query, its filters and views |
| `plugin/plugin.cpp` | the browser's rows, ◀ ▶, the quick form, the user's state through the library, the catalog made again after a change, Import's report, Edit Attributes, Convert, Export Preset |
| `plugin/skin/views/library_browser.json`, `quick_browser.json`, `dialog_attributes.json`, `topbar.json` | the browser, the quick form, the three fields, ◀ ▶; Import's and Export's file types |

The framework in `hollow/` is not changed.
