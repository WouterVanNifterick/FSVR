# synp library, interface version 1 (draft)

This document defines the **library**: the part of synp an app opens and talks to. The library finds the packs in the
folders an app gives it, indexes them into the catalog ([catalog.md](catalog.md)), keeps the user's state, and makes
every change to the files: saves, moves, copies, removals, history, undo, and the management tools. An app asks it for
these through one interface of JSON requests and answers, and knows nothing of how they are done.

The files it reads and writes are those of [format.md](format.md). "MUST", "SHOULD" and "MAY" are used as in RFC 2119.

This is a draft: no implementation has it yet. It becomes version 1 when the C++ implementation passes
`conformance/library/`.

## 1. What an app gives and what it gets

```
app ──config──▶ library ◀──requests── the app's browser (a web page over a bridge, a native UI, a console)
     sources        │    ──answers, events──▶
     adapters       ├─ finds packs, reads patches, keeps catalog.sqlite current
     services       ├─ keeps library-state.json (stars, ratings, the user's tags)
                    ├─ writes: save, move, copy, remove, history, trash, journal (undo)
                    └─ management: bulk edits, rename, validate, dedupe, import, export
```

| The app gives | |
| --- | --- |
| **Sources** (section 2) | The folders that hold packs, and which of them the user may change |
| **Adapters** (section 11) | For each synth, what only the app knows about its data: what a raw file holds, how to rename a patch inside its SysEx, how loud it is. All optional |
| **Services** (section 11) | Rendering a patch to sound, fetching from the network. Optional |

The app keeps: its UI; loading a patch into its engine or onto the instrument; converting between synths; moving its
own older state into the library once (it reads its old stars and sends `star`).

## 2. The config

A library is opened with a config. In a program it is the binding's own structure (section 13); on the command line
it is a JSON file:

```json
{ "format": "synp-library", "version": 1,
  "userData": "C:/Users/me/AppData/Roaming/FS1x/library",
  "builder": "fs1x 1.4.0",
  "history": 20,
  "raw": ["syx"],
  "sources": [
    { "id": "user", "label": "My library", "path": "C:/Users/me/Documents/FSVR/Library", "root": "user",
      "writable": true },
    { "id": "factory", "label": "Factory", "root": "library", "index": ["factory.index.json"] },
    { "id": "added", "label": "Added packs", "path": "C:/Users/me/AppData/Roaming/FS1x/packs", "root": "added",
      "prefix": "" } ] }
```

| Member | |
| --- | --- |
| `userData` | the library's own folder (2.1). Required |
| `builder` | the catalog's `builder` (catalog.md, section 1) |
| `history` | how many earlier versions of a patch are kept (8.3); default 20 |
| `raw` | the extensions of raw patch files, in lower case, without the dot; adapters add theirs (11.1). Default `["syx"]` |
| `sources` | in the order the library lists them |
| `test` | for conformance only: `{ "now": <ms since 1970>, "random": "<hex>" }`. The clock stays at `now`, and the random part of each uid takes the bytes of `random` in turn, from the start again when they run out, so that a run's answers are the same each time |

A **source**:

| Member | |
| --- | --- |
| `id` | lower-case letters, digits and hyphens; unique among the sources |
| `label` | what a browser calls it |
| `path` | its folder. A source with no `path` is described by its `index` alone, and its files are read through `read` |
| `root` | the catalog's `root` for its packs: `packs`, `added`, `library` or `user` |
| `writable` | whether the user may change its packs (3.3); default false |
| `layout` | `packs` (default): each folder and `.synpack` in it is a pack (3.1). `pack`: the folder itself is one pack |
| `reserved` | names of folders in it that are not the user's packs: listed, never written, and no new pack may take them |
| `prefix` | put before a pack's id to make its slug; default `<id>/`. `""` where ids are unique by the app's own rule |
| `index` | `index.json` documents (format.md, 7.4) describing packs of this source whose files the library cannot read alone: an app's built-in presets, raw banks no adapter reads. In a program, their bytes; in a JSON config, their paths |
| `read` | in a program only: the app's reader for a file of this source that is not on disk |

### 2.1 The library's own folder

| File | |
| --- | --- |
| `catalog.sqlite` | the catalog (section 5). Made again from the sources whenever it is missing or not schema 2 |
| `library-state.json` | the user's state (format.md, section 8) |
| `library-journal.jsonl` | the journal (section 9) |
| `library.lock` | held while a process writes (2.2) |
| `cache/` | what the library worked out for files it may not write: generated tags and adapters' rows, by content hash |

### 2.2 Several processes

Several processes MAY open the same library at once: the instances of one plug-in in a host, an app and its command
line. A process takes `library.lock` for each write and lets it go when the write is done, and reads
`library-state.json` and the journal again whenever their files changed since it last read them. Each process keeps the
catalog current for itself through stamps (section 5), so a change one process makes is seen by the others at their
next `refresh`.

## 3. Packs

### 3.1 Finding them

In a source of layout `packs`, looked through when the library opens and at each `refresh`:

- **A folder** is a pack. Its manifest is its `pack.json`, else its `collection.json`, else FSVR's `bank.json`, read as
  schema 2 (format.md, 7.1). A folder with none has a manifest made from its name: `id` its name as an id, `title` its
  name.
- **A `.synpack`** is a pack, read-only.
- **The source's loose files**, the raw files and `.synp` patches at its top, are one pack when there are any: id the
  source's id, title its label.
- **Skipped:** a name that starts with `.`, so `.synp-trash/` and `.history/`.
- **Reserved folders** are packs like the others, read-only (3.3).

A source's packs are listed with its loose files' pack first, then in the name order of their folders and files, by
UTF-16 code unit.

Inside a pack, every folder is a section, except an exploded patch (format.md, section 3), which is one patch.

A **patch** in a pack is a `.synp` (a zip, or an exploded folder), or a raw file: a file whose extension is in `raw`,
or that the pack's `items.json` or an `index` names. Any other file (a cover, a README, a clip) is not a patch.

### 3.2 Slugs

A pack's slug, by which requests and the catalog name it, is the source's `prefix` followed by the pack's id. Two packs
with the same slug are an error of the config: the second is left out, and the library says so in `refresh`'s
`problems`.

### 3.3 Which packs may change

A pack may change when all of these hold; otherwise it is read-only, for the first reason that fails:

| Reason | Holds when |
| --- | --- |
| `source` | its source is `writable` |
| `synpack` | it is a folder, not a `.synpack` |
| `reserved` | its folder is not one of the source's `reserved` |
| `owner` | its manifest has no `owner`, or `own` |
| `factory` | its manifest's `flags` do not hold `factory` |

A write to a read-only pack is refused with error `read-only` and that reason (6.2). The user's state (section 7) is
not a write to a pack: a read-only pack's items can be starred, rated and tagged.

## 4. Items

The items of a pack are its patches and their entries (format.md, section 1), worked out in this order, the first that
applies:

1. **An `index`** of the source that describes this pack: its rows, as they are.
2. **The pack's `index.json`**, when it is a `.synpack`'s; or, in a folder, when it is newer than every file it lists
   and each file's size matches. A library MAY always read the files instead.
3. **Each patch's own:**
   - a `.synp`: its `meta.json` (name, kind, synth, category, creators, tags, group, variant, primary) and an entry for
     each of its `contents`; generated tags from `meta.analysis.tags`;
   - a raw file: what the pack's `items.json` says of it and of `<file>#<n>`, then what the adapter that claims the
     file gives (11.1);
   - a raw file neither describes: one item, named after the file without its extension, of kind `file`.

The **keys** are format.md's (section 2): `u:<uid>` and `u:<uid>/<n>` for a `.synp` with a uid; `h:<hash>` for an
entry of a raw file when an adapter gives its bytes; otherwise `pack:<id>:<path>` and `pack:<id>:<path>#<n>`. Rows from
an `index` keep the keys they give, an app's own keys among them.

**Keys that change.** A write can give an item a new key: a patch saved with a uid where it had none, a moved file's
`pack:` key. The library then moves what the user's state held under the old key to the new one, and lists both in the
change's `keys` (8.1).

## 5. The catalog

The library keeps one catalog, `catalog.sqlite` in its folder, built as catalog.md says, with the packs at places in
the order of the sources and of the packs in each.

- **Stamps.** Each pack has a stamp, a hash of its files' paths, sizes and times (of an `index`, its own `stamp`),
  kept in `packs.stamp`. On opening and at each `refresh`, the library puts in again every pack whose stamp changed,
  takes out every pack that is gone, and puts in the new ones at the first free places. A new pack's place is chosen
  inside the transaction that puts it in, so two processes putting packs in at once do not take the same place.
- **The user's tags** go into `tags` with source `user`, from the state, and are put in again when the state changes.
- **Ready.** Until the first look at every source is done, answers to reads come from the catalog as it stands and say
  `"ready": false`. The library sends `ready` when it is done (section 12).

A library SHOULD write the catalog in place, a pack at a time, in a transaction each, so that a reader never waits on
a whole rebuild.

## 6. Requests and answers

A request is a JSON object with `op` and the op's members, and MAY have an `id`, which the answer repeats:

```json
{ "id": 7, "op": "star", "keys": ["u:01JF6Y8Q4ZKQ7M0F3V9X2B5C1D"], "on": true }
{ "id": 7, "ok": { "change": { "state": [ { "key": "u:01JF6Y8Q4ZKQ7M0F3V9X2B5C1D", "member": "star", "from": false, "to": true } ] } } }
```

- **One at a time.** A library answers requests in the order they came, one at a time, so a read sees every write
  asked for before it.
- **Bytes** travel as base64 (RFC 4648, with padding), in members named `bytes`, except through a binding that passes
  them as they are (section 13).
- **Paths** in requests and answers are a pack's slug and a path in the pack, with `/` between parts.
- **Answers grow.** A reader of an answer ignores members it does not know; a later version adds members, never
  changes one.

### 6.1 The answer

Either `{ "ok": { … } }`, always an object, or `{ "error": { "code", "message", … } }`.

### 6.2 Errors

| `code` | |
| --- | --- |
| `bad-request` | a member missing or of the wrong type; `message` names it |
| `unknown-op` | an `op` this library does not know |
| `unsupported` | an op this version names but this library does not do yet |
| `not-found` | a key, a pack or a version that is not there; `key` or `pack` names it |
| `read-only` | a write to a pack that may not change; `reason` is one of 3.3's, `pack` names it |
| `exists` | a pack id or path that is taken, where the request asked not to make it unique |
| `conflict` | `ifContent` did not match (8.1), or what an undo would put back has changed since (section 9) |
| `no-adapter` | the op needs an adapter call that no adapter for the kind gives; `kind` and `call` name them |
| `no-service` | the op needs a service the app did not give; `service` names it |
| `gone` | an undo whose files were emptied from the trash |
| `limits` | more than the library takes at once: an import of more than 2,000 files, a patch over format.md's limits |
| `io` | the disk refused; `message` says what the system said |

## 7. Reads

| `op` | Members | `ok` |
| --- | --- | --- |
| `search` | `query`, `offset`, `limit` (at most 10,000), `fold` (default true) | `total`, `rows`, `ready` |
| `facets` | `query`, `facets` (any of `kind`, `synth`, `category`, `pack`) | a member for each facet asked, an array of `{ value, count }` |
| `tags` | `query`, `limit` (default 200) | `tags`: `{ source, key, value, count }` |
| `packs` | | `packs`: `{ slug, id, source, root, title, items, writable, reason, stamp }` |
| `pack` | `pack` | `pack`: the manifest as read, its sections, its counts, `writable` and `reason` |
| `group` | `pack`, `group` | `rows`: the patches of a group, in place order |
| `entries` | `key` | `rows`: a patch's entries, in place order |
| `get` | `key`, `file` (bool), `loads` (bool) | `row`, `pack`, `path`, `entry`; `meta` for a `.synp`; with `loads`, each load's `type`, `files` and `bytes` (format.md, 3.1); with `file`, the patch file's `bytes` (an exploded patch zipped, stored) |
| `history` | `key` | `versions`: `{ n, modified, size, content }`, newest first (8.3) |
| `diff` | `a`, `b`: each `{ key, version }` (`version` optional) | `meta`: `{ member, a, b }` for each member that differs; `entries`: `{ name, a, b }` with `size` and `sha256` each; `params` when an adapter gives them (11.1) |

A `query` is catalog.md's (section 3), with three members more, which the library turns into `keys`:

| Member | |
| --- | --- |
| `starred` | only the items the user starred |
| `rating` | only the items the user rated this many stars or more |
| `userTags` | the user's tags each item must have |

Each row is catalog.md's, with the user's `star`, `rating` and `userTags` added.

## 8. Writes

### 8.1 What every write does

- **Only writable packs.** Every file a write touches is in a pack that may change (3.3).
- **`dryRun`.** A write with `"dryRun": true` works out its change and answers it, and touches nothing.
- **The change.** Every write answers `change`:

  ```json
  { "files": [ { "do": "write", "pack": "user/pads", "path": "Glass.synp", "content": "…", "size": 2412 },
               { "do": "history", "pack": "user/pads", "path": "Glass.synp", "to": ".history/01JF…/3.synp" },
               { "do": "move", "pack": "user/pads", "path": "Old.synp", "toPack": "user/leads", "to": "Old.synp" },
               { "do": "trash", "pack": "user/pads", "path": "Gone.synp", "to": ".synp-trash/12/Gone.synp" } ],
    "meta":  [ { "key": "u:01JF…", "member": "creators", "from": ["A"], "to": ["B"] } ],
    "state": [ { "key": "u:01JF…", "member": "star", "from": false, "to": true } ],
    "keys":  [ { "from": "pack:pads:Glass.synp", "to": "u:01JF…" } ],
    "packs": ["user/pads"],
    "journal": 12 }
  ```

- **`ifContent`.** A write to one patch MAY give the content hash it expects the file to have; if the file's differs,
  the write is refused with `conflict`, so a browser does not overwrite what another changed.
- **Whole or nothing.** A file is written under a temporary name in its folder and renamed into place. A write that
  fails part way puts back what it had done and answers the error.
- **Never lost.** The library never deletes a file of a pack. What a write replaces or removes goes to the pack's
  trash, `<pack>/.synp-trash/<journal id>/`, under its path in the pack; `to` in the change is the path in the pack.
  Only `emptyTrash` deletes, when the user asks.
- **Uids.** A `.synp` the library writes that has no uid is given one (section 4, keys that change).
- **Unchanged is not written.** A patch whose content (format.md, 3.5) would not change is not written: its `files`
  entry has `"do": "same"`.
- **Journal.** Every write that changes something is a journal entry (section 9), and its id is `change.journal`.

### 8.2 The writes

| `op` | Members | What it does |
| --- | --- | --- |
| `save` | `pack`, `path`, `replace`, `meta`, `payloads`, `media`, `ifContent` | Writes a `.synp`. `payloads` are `{ file, type, holds, bytes }` (`patch.syx`, `data/voice-1.syx`, `fs1x.json`, …), written as `meta.payload` lists them; `media` are `{ file, bytes }`. With `replace` (a key of a `.synp` in a writable pack) it writes over that patch, keeping its `uid` and `created`; otherwise it makes a new patch with a new uid at `path`, else `<name>.synp` at the pack's top, its name made unique (`Name 2`, `Name 3` …). A new patch's `created` and `modified` are today's date in UTC (`yyyy-mm-dd`); a patch written over keeps `created` and takes today as `modified`. Answers `key`, `pack`, `path`, `content`, `written` |
| `put` | `pack`, `files`: `{ path, bytes }`, `unique` (default true) | Puts files into a pack as they are: raw files, or `.synp` made elsewhere. A taken path is made unique, or with `"unique": false` refused with `exists` |
| `describe` | `pack`, `path`, `item`, `entries` | Writes what an app knows of a raw file into the pack's `items.json`: `item` for `<file>`, `entries` for `<file>#<n>`, each any members of format.md section 4. An app that reads a raw file the library cannot sends this once, and the file lists as it describes |
| `editPatch` | `key`, `set`, `remove` | Changes members of a patch's `meta.json` (not `format`, `version`, `uid`, `payload`); for a raw file, of its `items.json` member. The payload is not touched |
| `createPack` | `source`, `id`, `manifest` | Makes a folder with a `pack.json` of schema 2: `owner` `own`, a new `uid`, the `manifest` members given. Refused with `exists` for an id taken in the source or `reserved` |
| `editPack` | `pack`, `set`, `remove`, `cover` (`{ file, bytes }`) | Changes members of `pack.json` (written as format.md 7.1 orders them), and writes the cover |
| `move` | `keys`, `to`: `{ pack, section }` | Moves the files of these patches; uids go with them. Between packs on different volumes, a copy and then the trash. An entry alone cannot be moved: refused with `bad-request` |
| `copy` | `keys`, `to` | Copies them. A copied `.synp` takes a new uid and a link `derived-from` the original; a raw file is copied as it is |
| `duplicate` | `keys` | A copy beside each, named `Name 2` … |
| `remove` | `keys` | Their files go to the trash. An entry alone cannot be removed: refused with `bad-request` |
| `restore` | `key`, `version` | Puts an earlier version back as a save does: the current one goes to history |
| `emptyTrash` | `before` (a journal id, optional) | Deletes the trash of those journal entries. Their undo answers `gone` after |
| `refresh` | `force` | Looks at every source again (section 5). Answers `changed` (slugs) and `problems` |

### 8.3 History

Before a save, `restore` or `editPatch` replaces a `.synp` in a writable pack, the file as it was goes to
`<pack>/.history/<uid>/<n>.synp`, `n` counting up from 1. The newest versions are kept, as many as the config's
`history`; an older one goes to the trash. `history` lists them, `diff` compares any two, `restore` puts one back.

### 8.4 The user's state

| `op` | Members | |
| --- | --- | --- |
| `star` | `keys`, `on` | |
| `rate` | `keys`, `rating` (0 to 5; 0 clears it) | |
| `tag` | `keys`, `add`, `remove` | the user's own tags |
| `hide` | `keys`, `tags`, `on` | creator tags the user does not want to see |

These change `library-state.json` (format.md, section 8), never a pack, and are journal entries like the writes.

## 9. The journal

`library-journal.jsonl` holds a line for each write: `{ "id", "at", "request", "change" }`, `id` counting up from 1,
`at` an ISO 8601 time. What an undo needs is in the change and in the trash.

| `op` | Members | |
| --- | --- | --- |
| `undo` | | Undoes the newest entry not undone: the files it replaced or removed come back from the trash and the history, the files it wrote go to the trash, the state goes back. Refused with `conflict` when a file it wrote has changed since |
| `redo` | | Does again the newest entry undone, when nothing was written after the undo |
| `journal` | `limit` (default 50) | `entries`: `{ id, at, op, summary, undone }`, newest first |

An undo is itself an entry, so the tree after `save` then `undo` holds what it held before the save (with the save in
the trash).

## 10. Management

These act on many items at once. Each takes `dryRun`, answers a `change` and is one journal entry.

| `op` | Members | What it does |
| --- | --- | --- |
| `bulk` | `keys` or `query`; `set` (`creators`, `category`, …), `addTags`, `removeTags` | In a writable pack, edits each patch as `editPatch` does. In a read-only pack, tags go to the user's own (`tag`) and anything else is not done: listed in `skipped` with its reason |
| `rename` | `keys`; `names`, or `find` and `replace` (a regular expression when `regex` is true) | Renames each patch, in `meta.json` and, through the adapter's `rename`, inside its payload, so the instrument shows the new name |
| `validate` | `pack` or `keys`; `fix` | Lists `problems`, `{ key, path, problem, fix }`: a damaged file, `meta.json` problems, a missing uid, `kind` against what the adapter sniffs, `contents` against what the adapter reads. With `fix`, writes the fixes |
| `dedupe` | `pack` or none | `groups` of items that hold the same: the same `content`, or the same `h:` key. Removes nothing |
| `import` | `pack`; `files` (`{ name, bytes }`) or `paths`; `as` (`raw` or `synp`) | Brings files in. `raw` puts them as they are and describes them through the adapter that claims them. `synp` makes a `.synp` of each patch an adapter finds in them, the original kept in its `origin`. Refused per file with `no-adapter` where none claims it; listed in `skipped` |
| `export` | `keys` or `pack`; `to`: `synpack` or `bank`; `kind` | `synpack`: the pack or the patches as a `.synpack` (format.md, 7.2), answered as `bytes`. `bank`: the patches as one bank file through the adapter's `toBank` |

**Later versions** define `normalize` (levels, through the `render` service), `analyse` (generated tags), `feed`,
`install`, `update` and `uninstall`. A library of this version answers them `unsupported`.

## 11. Adapters and services

### 11.1 Adapters

An adapter is what an app knows about one synth's data, given to the library by kind. Every call is optional; an op
that needs a call no adapter gives is refused with `no-adapter`.

| Call | Takes | Gives |
| --- | --- | --- |
| `extensions` | | the raw extensions it reads (added to `raw`) |
| `sniff` | a file's name and bytes | whether it reads it, and its `kind` and `synth` |
| `contents` | a raw file's bytes | its items: for each, `name`, `kind`, `synth`, `category`, `categoryNative`, and the bytes its `h:` key hashes |
| `split` | a patch's SysEx | the files of format.md 3.1 (`data/performance.syx`, `data/voice-1.syx` …), with `holds` |
| `rename` | a payload and a name | the payload with the name written in it |
| `params` | a payload | `{ path, label, value, display }` for each parameter, for `diff` |
| `toBank` | payloads of one kind | one bank file of the instrument's |
| `levels`, `applyGain` | a payload; a gain in dB | for `normalize` (a later version) |

### 11.2 Services

| Service | Takes | Gives |
| --- | --- | --- |
| `render` | a payload, notes, a sample rate | sound: for `normalize` and `analyse` (later versions) |
| `fetch` | a URL | bytes: for the feed (a later version) |

## 12. Events

A library sends events through the binding, apart from answers:

| `event` | Members | |
| --- | --- | --- |
| `indexing` | `done`, `total` | while it looks through the sources |
| `ready` | | the first look is done |
| `changed` | `packs`, `keys`, `why` (`write`, `refresh`, `state`) | something a browser shows changed |
| `progress` | `id`, `done`, `total` | for a long request, by its `id` |

## 13. Bindings

**C++** (`cpp/include/synp/library.h`):

```cpp
synp::LibraryConfig config;                      // the members of section 2; sources' index as bytes, read as a function
config.adapters.push_back(std::make_shared<MyFs1rAdapter>());
std::string err;
auto lib = synp::Library::open(config, err);     // looks through the sources on its own thread
lib->call(requestJson, [](std::string answer) { … });   // answered on the library's thread
std::string answer = lib->callNow(requestJson);         // waits: for a console, a test
lib->onEvent([](std::string event) { … });
```

**TypeScript** (`@synp/core/library`): the type of every request, answer and event, and a client over any transport
that carries JSON text: `client.call({ op: 'search', query })` gives a promise of the answer.

**The command line** (`synp`):

- `synp --library config.json <op> [request JSON]` answers one request.
- `synp serve --library config.json` reads one request a line from its input and writes each answer and event as a
  line, an answer with its request's `id`.

An app's bridge (a web view's native functions, an HTTP route) carries the same JSON.

## 14. Conformance

`conformance/library/cases.json` holds cases of the shape:

```json
{ "name": "save twice writes once",
  "sources": [ { "id": "user", "root": "user", "writable": true } ],
  "tree": { "user/pads/pack.json": { "json": { "schema": 2, "id": "pads", "title": "Pads" } },
            "user/pads/Glass.synp": { "from": "../synp/voice.synp" } },
  "steps": [
    { "request": { "op": "refresh" }, "expect": { "ok": {} } },
    { "request": { "op": "save", "pack": "user/pads", "replace": "u:01JF6Y8Q4ZKQ7M0F3V9X2B5C1D", "…": "…" },
      "expect": { "ok": { "written": false } } } ] }
```

- **The tree.** A runner makes a new folder for each case, a folder in it for each source (`<folder>/<source id>`,
  given as the source's `path`) and `<folder>/userData` for `userData`, and writes the `tree`'s files, by their paths
  from `<folder>`: `json` written as JSON, `text` as UTF-8, `hex` as bytes, or `from` a file of the conformance
  vectors, by its path from `library/`.
- **The config** is the case's `sources`, with `"test": { "now": 1765400000000, "random": "0123456789abcdef" }` unless
  the case gives its own. So the first uid a case makes is `01KC50MDG004HMASW9NF6YY093`, the second
  `01KC50MDG08NKRKAYDXW0J6HB7`, and today is 2025-12-10.
- **Steps.** Each `request` is sent with `callNow`, in order, and its answer must match `expect`:
  - every member `expect` gives must be in the answer, equal, recursively; members the answer has besides are allowed;
  - an array must have as many elements as `expect`'s, each matching the one at its place in the same way;
  - an `error`'s `message` is not compared.
- **After a step,** `tree` names files that must be there: with `from`, `hex` or `text`, holding those bytes; with
  `json`, JSON that matches it as an answer matches `expect`. `absent` names files that must not be there, and
  `treeHash: "start"` asks that the sources' files, those under `.synp-trash/` aside, be byte for byte what they were
  before the first step. Folders count only through their files.

A runner SHOULD run the cases both in the program and through `synp serve`.
