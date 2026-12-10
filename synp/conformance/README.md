# Conformance vectors

These files say what every implementation of synp must give for a set of inputs. Both implementations, C++ and
TypeScript, run them in their own test suites, and a change to the format changes these files in the same commit as
the spec.

## The areas

Each area has a `cases.json`: `{ "about": "…", "cases": [ … ] }`. A case has a `name`, its input, and `expect`.

| Area | Input | `expect` |
| --- | --- | --- |
| `json/` | `input`: JSON text | `compact` and `pretty`: the value as JavaScript's `JSON.stringify(value)` and `JSON.stringify(value, null, 2)` write it |
| `tags/` | `input`: a tag | `key`, `value`, and `tag`: the tag written back from them |
| `meta/` | `input`: the text of a `meta.json` | `meta`: the object as read; `problems`: how many; `written`: the text a writer writes. Or `refused: true` |
| `keys/` | `uid` cases: `now` (ms) and `random` (20 hex digits); `isUid` cases: `value`; `hash` cases: `hex` bytes | the uid; true or false; the `h:` key |
| `zip/` | `file`: a zip next to the cases, made from the case's `entries` (and `deflate`, `damage`) | `entries`: `name`, `size`, `crc32`, `sha256` of each, in directory order; or `refused: true`. A case with `write: true` also expects the stored writer's bytes: `bytes` (the file `<name>.written.zip`) |
| `synp/` | `file`: a `.synp`, `.fsvr` or other file next to the cases; or `folder`: an exploded patch, a folder next to the cases | `meta`, `problems` (a count), `entries` (`name`, `size`, `sha256`, `meta.json` left out, in name order), `loads` (each `type` and its `files`, in the order a reader tries them, section 3.1 of the spec), `rewritten`: `stored` (`size` and `sha256` of the patch written back with every entry stored) and `content` (its content hash, section 3.5); or `refused: true` |
| `catalog/` | `packs.json`: packs as `index.json` gives them | `tables.json`: every table's rows in id order after building, and `items_words` for every item. `queries.json`: each query and its answer |
| `library/` | a tree of files, a config's `sources`, and requests in order | for each request, what its answer must hold, and what the tree must hold after it (spec/library.md, section 14). Written by hand from the spec: no implementation is the reference for this area yet |

## What counts as a pass

- **JSON results.** They are compared as values, not as text, except where a case gives text: the `compact` and
  `pretty` of `json/`, and the `written` of `meta/`, which must match character for character.
- **Problem lists.** Only their length is compared, since each implementation words its problems in its own way.
- **Refusals.** A refusal is any error. Its message is not compared.
- **Hashes.** They are lower-case hex.
- **Deflated writes.** Only their content is compared (`rewritten.content`): two deflaters may pack the same entries
  differently. A runner SHOULD also write each patch deflated and check that it reads back with that content.

## Where the expectations come from

The inputs are written by hand in the cases, and the binary files are made once from each case's recipe. The
expectations are what the reference implementation gives: today the TypeScript, through `ts/scripts/vectors.ts`
(`tsx scripts/vectors.ts <this folder>`, run in `ts/`). The script never rewrites a binary input that is
already there. It rewrites `expect`, so `git diff` shows any answer that changed.

A case is added to the inputs first, then the script fills in its expectations. Both implementations must then pass it.
When the two disagree, the spec decides. If the spec does not say, it is changed to say, before either implementation
is changed.

## The runners

| Implementation | Runner | How |
| --- | --- | --- |
| TypeScript | `ts/test/conformance.test.ts` | `npx vitest run` in `ts/` |
| C++ | `cpp/test/conformance.cpp`, the program `synp_conformance` | `synp_conformance <synp folder>`, or `ctest` ([cpp/README](../cpp/README.md)) |

## The SysEx in here

Every SysEx message in these vectors is made up: `F0 7D …` (the non-commercial manufacturer id) or made-up bytes after
a real header shape. None of it comes from any synth maker's data.
