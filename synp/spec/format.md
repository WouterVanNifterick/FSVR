# synp format, revision 1

This document defines how synth patches, packs of patches and their metadata are stored:

- the patch file `.synp`;
- its `meta.json`;
- tags, categories and keys;
- the pack (`pack.json`, `items.json`, `index.json`, `.synpack`);
- the user's own state.

The catalog that lists them is in [catalog.md](catalog.md).

"MUST", "SHOULD" and "MAY" are used as in RFC 2119. An implementation conforms when it passes the vectors in
[`conformance/`](../conformance/README.md).

## 1. The model

```
library ── pack ── section (a folder) ── patch (.synp, or a raw file) ── entry (a voice in a performance or a bank)
                                            └─ group: the variants of one sound, one of them primary
```

- **Library.** Every pack an app can see.
- **Pack.** A folder with a manifest (`pack.json`), or that folder zipped as a `.synpack`. It is CLAP's *soundpack*.
  Its folders are **sections**.
- **Patch.** One thing to load. Either a `.synp`, or a **raw file** in a format the app already reads (`.syx`, a
  synth's own format). Raw files are never rewritten; metadata for them comes from the pack's `items.json` (section 7.3).
- **Entry.** What a patch holds that can be loaded alone: the voices and the sequence of a performance, the 32 voices
  of a bank. Each is listed as an item of its own, so "every voice in every pack" is one query. Its place in the file,
  from 0, is CLAP's `load_key`.
- **Group.** The variants of one sound inside one pack. One of them is **primary**: choosing the group loads it, and it
  carries what the variants share (facts, image, description).

## 2. Keys

Every item has a key. Everything a user keeps about an item (a star, a rating, their tags) hangs on its key.

| Key | Names | Lasts |
| --- | --- | --- |
| `u:<uid>` | a `.synp` | through renames, moves and edits: the uid is written into `meta.json` once |
| `u:<uid>/<n>` | the n-th entry a `.synp` holds (`meta.contents`, from 0) | as long as the patch's contents keep their order |
| `h:<hash>` | an entry of a raw file: the first 16 lower-case hex digits of the SHA-256 of its bytes | as long as its bytes |
| `pack:<id>:<path>`, `pack:<id>:<path>#<n>` | a patch of a pack that has no uids yet, by its path in the pack, and its n-th entry | as long as its path |

- **uid.** A ULID: 26 characters of Crockford's base 32 (`0-9`, `A-Z` without `I`, `L`, `O`, `U`).
  - The first 10 characters are the time in milliseconds since 1970, most significant first.
  - The other 16 are 80 random bits, taken 5 at a time from the first byte on.
- **`h:` keys.** One is shared by every copy of the same bytes, so a star on a voice stars it in every bank that holds
  it. Which bytes an entry hashes is the synth's own rule. For a DX7 voice inside a 32-voice bank, it is the voice as a
  single-voice dump.
- **App keys.** An app MAY have keys of its own for the files of its own library (`<kind>:<id>`, `<kind>:<id>#<n>`).

## 3. The patch file, `.synp`

A `.synp` is a zip, or a folder named `<name>.synp` that holds the same entries ("exploded").

| Entry | |
| --- | --- |
| `meta.json` | required, except in an older file (section 3.4): what the payload cannot say (section 4) |
| `patch.syx` | the SysEx that loads the patch on the instrument, in the order it is sent. An FS1R performance is the performance, then the voice of each part addressed to its part, then the sequence. A DX7 voice is its ACED, then its VCED |
| `data/*.syx` | the same SysEx as separate files (`performance.syx`, `voice-1.syx` .. `voice-4.syx`, `fseq.syx`, `system.syx`, `tuning.syx`) |
| `fs1x.json` | the FS1x editor's document, for what SysEx cannot hold |
| another payload | another plug-in's state in that plug-in's own format (`state.vstpreset`, `state.clap-preset`, `state.fxp`) |
| `preview.ogg` | a clip of the patch played (Opus); generated |
| `preview.png` | the clip's spectrum strip; generated |
| `image.jpg`, `image.png`, `image.webp` | a picture |
| `thumb.webp` | the picture, at most 256 pixels on its longer side; generated |

### 3.1 What loads

`meta.payload` lists the payloads in the order a reader tries them. A reader loads the first one it can and ignores the
rest; a writer lists the richest first.

Without `payload`, or when none of its entries is in the patch, the order is:

1. `fs1x.json`;
2. then `patch.syx`;
3. then each `data/*.syx` in name order.

### 3.2 How it is written

- Entries are stored, not compressed. A reader MUST still read deflated entries.
- No dates: every entry is dated 1980-01-01 00:00.
- Entries go in name order, sorted by UTF-16 code unit, with `meta.json` among them.
- Names are UTF-8, with the zip's UTF-8 flag (bit 11).
- What a writer does not know is written back as it was: other entries, and the members of `meta.json` it has no name
  for.

So the same patch gives the same bytes, and a rewrite changes a file only where something changed. The exact layout of
each record is pinned by the vectors in `conformance/zip/`.

### 3.3 Limits

A reader MUST refuse rather than skip:

| Refused | |
| --- | --- |
| Size | more than 4,096 entries, or more than 64 MiB unpacked |
| Archive kind | encrypted entries, ZIP64, split archives |
| Unknown method | any method but 0 (stored) and 8 (deflate) |
| Damage | an entry whose length or CRC-32 does not match its directory record |

A damaged patch is not a patch.

### 3.4 Older files

A reader SHOULD also take FSVR's `.fsvr` files as `.synp` version 0:

- **Version 2:** a zip of `meta.json` and `patch.syx`, with `"fsvr": 2` in `meta.json`.
- **Version 1:** XML, `<fsvr version="1" type="…"><name/><category/><sysex encoding="base64"/></fsvr>`.
- **A zip with `patch.syx` and no `meta.json`:** a version 0 patch with an empty name.

## 4. `meta.json`

One JSON object. It is written with its members in the order of this table, unknown members after them in the order
they were read, indented by two spaces, with one line feed at the end.

All JSON in this format is read as JavaScript's `JSON.parse` reads it and written as its `JSON.stringify` writes it
(`conformance/json/`):

- **Strings and numbers.** Escapes and number forms are JavaScript's.
- **A repeated member.** It keeps its first place and its last value.
- **Member order.** The members of every object are written in JavaScript's order. Members whose names are array
  indices (digits without a leading zero, below 2^32 − 1) come first, in ascending order, and then the others in the
  order they were read. This holds for `meta.json` too, so a member named `"2"` is written before `format`. Writers
  SHOULD NOT give members such names.

| Member | |
| --- | --- |
| `format`, `version` | `"synp"`, `1` |
| `uid` | the patch's ULID (section 2) |
| `name` | as the instrument shows it, where it has a name |
| `kind` | `performance`, `voice`, `fseq`, `song`, `kit` |
| `synth` | the synth it plays on: `fs1r`, `fs1x`, `dx7`, `v50`, `anx` … |
| `synths` | the synths of its parts, when there are several |
| `plugin` | for another plug-in's state: its CLAP or VST3 id |
| `category` | the shared categories (section 6), an array, the main one first |
| `categoryNative` | the synth's own category, as the synth names it (an FS1R code `Pd`, a Montage `Main/Sub`) |
| `creators` | the people who made it, an array (CLAP's `creators`) |
| `description` | a few sentences |
| `created`, `modified` | `yyyy-mm-dd`, or a full ISO 8601 time |
| `tags` | the creator's tags (section 5) |
| `flags` | CLAP's: `factory`, `user`, `demo`. A favourite is the user's, kept in their state (section 8) |
| `group`, `variant`, `primary` | the sound it is a variant of (an id unique in its pack), what sets it apart from the other variants, in a few words, and whether it is the variant loaded for the group |
| `payload` | `[{ "file", "type", "holds" }]`: what loads (section 3.1). `type` is `sysex`, `fs1x`, `vstpreset`, `clap-preset`, `fxp` or a plug-in's own; `holds` lists what the file holds: `performance`, `voice`, `fseq`, `system`, `tuning` |
| `contents` | `[{ "kind", "name", "part", "synth" }]`: the entries the payload holds, in order, so that an index lists them without reading the payload. `part` counts from 1; `synth` is given where it is not the patch's |
| `image`, `imageCredit` | the picture's entry name, and `{ what, who, licence, url }` |
| `origin` | where the sound is known from: `{ instrument, maker, year, file, imported }` |
| `provenance` | how it was made: `{ made, from, owner, cleared, notes }` |
| `licence` | what a user may do with it |
| `links` | `[{ "rel", "uid" }]`, with `rel` one of `variant-of`, `translation-of`, `remake-of`, `derived-from`; the other patch may be in this pack or another |
| `knownFrom`, `facts`, `reference`, `score`, `steps`, `riffs` | sound-pack members; an implementation that does not know them keeps them as unknown members |

A patch that is not primary leaves out what its group's primary says: `facts`, `knownFrom`, `image`, and `description`
when it is the same. An index takes these from the primary.

### 4.1 Reading

A reader takes what it can and says what it could not (the vectors in `conformance/meta/` give the exact problems):

- **Not a patch.** A `meta.json` that is not a JSON object, or whose `format` is not `synp` (after the older forms
  below), is refused.
- **No usable version.** A `version` that is not a number is read as 0. A version above the reader's is read, with a
  problem.
- **Wrong types.** A member of the wrong type is dropped, with a problem:
  - `name` becomes `""`;
  - from a list, only its strings are kept;
  - a string where a list belongs becomes a list of one.
- **Payloads without a file and a type** are dropped from `payload`.
- **Older forms:**
  - `"fsvr": <n>` without `format` is version 0;
  - `author` and `creator` become `creators` when there is none;
  - `category` given as a string becomes `categoryNative`.

### 4.2 Writing

A writer writes `format` and `version` as its own and every other member as it was read. It writes nothing for a member
it does not have, and never writes `fsvr`.

## 5. Tags

A tag is a string.

- **Plain word** (`stab`, `bright`): a tag as MIDI 2.0's program list and CLAP's *features* have them.
- **`key:value`** (`character:Warm`, `era:1992`): split at the first colon, the key in lower case, the value as written,
  both trimmed. A tag whose only colon is its first character is a plain word. A key may repeat.

A `key:value` tag maps to CLAP's `extra_info`, and to a VST3 attribute where the key is one of VST3's.

**Suggested keys.** A browser offers these; a validator does not enforce them.

| Key | Values |
| --- | --- |
| `instrument` | VST3's `MusicalInstrument`, `\|` between levels: `Synth Lead\|Analog`, `Piano\|A. Piano` |
| `style` | VST3's `MusicalStyle`: `Electronica/Dance`, `Ambient/ChillOut`, `Pop` … |
| `character` | VST3's `MusicalCharacter`: `Analog`, `Digital`, `Bright`, `Dark`, `Warm`, `Percussive`, `Moving`, `Long Release` … |
| `era` | a year or a decade: `1983`, `1990s` |
| `song`, `artist` | where the sound is known from |
| `fit` | the analyser a fitted patch came from |
| `engine` | for a sound one of several engines made |

**The creator's tags and the user's.**
- **Creator's tags.** These are `meta.json`'s `tags` (and `pack.json`'s for the pack). They travel with the file, and a
  browser does not edit them in a pack that is not the user's own.
- **User's tags.** These are kept in the user's state (section 8), by item key, never in a pack's files. So a pack
  update keeps them, and a read-only pack can be tagged.
- **Saving in the user's own pack.** Saving a patch there writes the user's tags into it as the creator's, since the
  user made it.

## 6. Categories

`category` takes MIDI 2.0's suggested program categories (M2-107-UM, ProgramList, Appendix A), in this order:

Piano, Keys, Organ, Guitar, Bass, Drums, Percussion, Vocal, Strings, Brass, Winds, Ensemble, SynBass, SynLead, SynComp,
SynPad, MFX, SFX, Other.

A patch keeps its synth's own category in `categoryNative`. The FS1R's categories and the Montage's main categories
map onto the shared ones:

| FS1R | | Montage | Shared |
| --- | --- | --- | --- |
| Pf | Piano | Piano | Piano |
| | | Keyboard | Keys |
| Cp | Chromatic Percussion | Chromatic Perc | Percussion |
| Or | Organ | Organ | Organ |
| Gt | Guitar | Guitar | Guitar |
| Ba | Bass | Bass | Bass |
| St | Strings/Orchestral | Strings | Strings |
| En | Ensemble | | Ensemble |
| Co | Combination | | Ensemble |
| Br | Brass | Brass | Brass |
| Rd | Reed | Woodwind | Winds |
| Pi | Pipe | | Winds |
| Ld | Synth Lead | Syn Lead | SynLead |
| Pd | Synth Pad | Pad/Choir | SynPad |
| Sc | Synth Comping | Syn Comp | SynComp |
| Fx | Synth Sound Effects | Musical FX | MFX |
| Se | Sound Effects | Sound FX | SFX |
| Dr | Drums | Drum/Perc | Drums |
| Pc | Percussive | | Drums |
| Vo | Vocal | | Vocal |
| Et | Ethnic | Ethnic | Other |
| Wv | Material Wave | | Other |
| Sq | Sequence | | Other |

## 7. Packs

### 7.1 `pack.json`, schema 2

| Member | |
| --- | --- |
| `schema` | `2`. A `pack.json` of schema 1 and an older `collection.json` are read as earlier versions |
| `id` | the folder's name: lower-case letters, digits, hyphens |
| `uid` | a ULID, given once |
| `title`, `subtitle`, `description` | |
| `vendor` | who publishes it (CLAP's soundpack `vendor`; schema 1's `creator`) |
| `creators` | the people who made it |
| `homepage` | a web address |
| `image` | the cover's file name. Without it, `cover.jpg`, `cover.png`, `cover.webp` and `cover.svg` are looked for |
| `accent` | `#rrggbb` |
| `category`, `tags` | the pack's own, as in sections 5 and 6 |
| `version`, `released` | `released` is `yyyy-mm-dd` |
| `flags` | CLAP's: `factory`, `user`, `demo` |
| `owner` | `own`, `third-party` or `yamaha` |
| `licence` | |
| `commerce` | `{ status: free \| paid \| not-for-sale \| unreleased, price, url }` |
| `status` | `idea`, `collecting`, `in-progress`, `released` |
| `origin` | where it came from: `{ file, imported, tool, notes }` |
| `include` | paths elsewhere in the library a curated pack lists |
| `links` | `[{ "rel", "pack" }]`, with `rel` one of `variants-of`, `translations-of`, `remakes-of`, `companion` |
| `make` | the commands that make it again |

### 7.2 What a pack folder holds

```
<id>/
  pack.json                the manifest (7.1)
  cover.jpg                its cover
  README.md                about it
  <group>/<name>.synp      the patches; any folders, which are sections
  items.json               metadata for the raw files it holds (7.3)
  index.json               generated (7.4)
```

A pack may hold raw files beside `.synp` patches or instead of them: a folder of `.syx` banks is a pack of raw files.

A `.synpack` is the pack folder zipped. It holds every patch as a `.synp` file, and its `index.json`.

### 7.3 `items.json`

Metadata for the raw files of a pack, which are never rewritten:

```json
{ "Brass.syx": { "creators": ["…"], "tags": ["era:1983"] },
  "Brass.syx#3": { "name": "Brass 4", "category": ["Brass"], "tags": ["character:Bright"] } }
```

- `<file>` applies to the file and every entry of it.
- `<file>#<n>` applies to its n-th entry, from 0.
- Any member of section 4 that makes sense for an entry may be given.

### 7.4 `index.json`

Generated, and shipped in a `.synpack`. It lets a host list a pack without opening its patches:

```json
{ "format": "synpack-index", "version": 1, "stamp": "…", "pack": { "…": "pack.json as read, with counts" },
  "files": [["Brass.syx", "syx", 4104, "<sha-256>"]],
  "columns": ["key","file","entry","parent","section","name","kind","synth","category","categoryNative",
              "creators","tags","group","variant","primary","program","flags","preview"],
  "items": [["h:3f…", 0, 3, null, "", "Brass 4", "voice", "dx7", ["Brass"], null, [], ["era:1983"], null, null, 0, 3, 0, 0]] }
```

- **Rows.** A row carries what a list shows and filters on. It never carries facts, steps or descriptions; those are
  read from the patch when it is opened.
- **`files`.** `[path, format, size, sha256]`. `format` is the extension in lower case.
- **Columns of a row:**
  - `file` is a file's place in `files`;
  - `entry` is the place in that file, or null for the whole file;
  - `parent` is the row of the patch an entry is part of;
  - `flags` holds CLAP's flags as bits (1 factory, 2 user, 4 demo);
  - `primary` and `preview` are 0 or 1.
- **`stamp`.** A hash of what the index lists, so that a reader tells a changed pack by it alone.
- **New columns.** A reader takes the columns by name from `columns`, so a later version MAY add columns.

## 8. The user's state

What a user keeps about items lives in one file, `library-state.json`, in the app's folder of user data. It is not in
the catalog, so a rebuild loses nothing, and not in the packs, so a pack update loses nothing.

```json
{ "format": "synp-state", "version": 1,
  "items": { "u:01JF…": { "star": true, "rating": 4, "tags": ["live", "set:gig-2027"], "hidden": ["era:1992"] } } }
```

- `rating` runs from 0 to 5.
- `hidden` names creator tags the user does not want to see.
- A browser loads the user's tags into the catalog's `tags` with source `user`.

## 9. Versions

| What | Version now | An older one |
| --- | --- | --- |
| `meta.json` | `version` 1 | is read (section 4.1) |
| `pack.json` | `schema` 2 | is read |
| `index.json` | `version` 1 | |
| `library-state.json` | `version` 1 | |

A reader reads a newer `meta.json`, keeps what it does not know, and says so. Changes to this document are listed in
[CHANGELOG.md](../CHANGELOG.md).
