# @synp/core

synp in TypeScript: `.synp` patches, packs' indexes and the SQLite catalog, as [spec/format.md](../spec/format.md) and
[spec/catalog.md](../spec/catalog.md) say. It is the reference implementation: the conformance vectors' expectations
are what it gives (`scripts/vectors.ts`).

It runs in a web page and in Node alike. It needs no packages: deflate and inflate are the platform's
`CompressionStream` and `DecompressionStream`, hashes are WebCrypto's, and the catalog runs on any SQLite that has FTS5
and the JSON functions, through the four calls of `Sql` (`src/types.ts`). `src/nodeSqlite.ts` gives Node's own
`node:sqlite` as one; a page gives sqlite-wasm.

| Module | |
| --- | --- |
| `zip.ts` | zip archives read (checked, held to limits) and written (deterministic) |
| `meta.ts` | `meta.json`, tags, uids |
| `synp.ts` | patches: read from a zip, a folder or FSVR's `.fsvr`; written deflated or stored; content hashes; loads |
| `categories.ts` | the shared categories and the FS1R's and Montage's mapped onto them |
| `packIndex.ts` | the rows of a pack's `index.json` |
| `schema.ts`, `sql.ts`, `sql.gen.ts` | the catalog's SQL, `sql/` as text (`scripts/gen-sql.ts` writes `sql.gen.ts`) |
| `build.ts`, `query.ts`, `types.ts` | the catalog: packs put in and taken out; search, facets, tags, entries, groups |
| `vectors.ts` | the answers the conformance vectors keep |

## Use

An app takes the package from its copy of synp. In a pnpm workspace that holds the copy, add its `ts/` folder to the
workspace and depend on `@synp/core` with `workspace:*`.

```ts
import { readSynp, loadsOf, writeSynp } from '@synp/core';
import { buildCatalog, search } from '@synp/core';
import { memoryCatalog } from '@synp/core/nodeSqlite';
```

## Test

`pnpm --filter @synp/core test` runs every conformance case and checks `src/sql.gen.ts` against `sql/`. After a change
to the spec, add the cases to `conformance/`, then fill in their expectations with
`pnpm --filter @synp/core run vectors <synp checkout>/conformance`.
