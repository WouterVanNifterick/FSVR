// The patch library's catalog, catalog.sqlite: packs and their items as the patch library's tables (schema 2,
// synp/spec/catalog.md), written with synp's own SQL (synp/sql/schema.sql and the named statements of
// synp/sql/catalog.sql, built in), so that the FS1x editor's catalog and FSVR's are made by the same statements. The
// rows come from the library (library_catalog.h) or from packs as an index gives them (the conformance runner).
#pragma once
#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace fsvr {

constexpr int kCatalogSchema = 2;

// An item as the catalog keeps it: a patch file, a bank, one patch of a bank, or an entry of a patch.
struct CatalogRow {
    std::string key;
    int file = 0;          // its file's place in the pack
    int entry = -1;        // its place in its file, -1 for the whole file
    int parent = -1;       // the row of the patch or bank it is in, -1 for none
    std::string name, kind, synth;
    std::vector<std::string> category;   // MIDI 2.0's, the main one first
    std::string categoryNative;
    std::vector<std::string> creators, tags;   // tags: the creator's, as written
    std::vector<std::string> generated;        // the tags a tool made: a .synp's meta.analysis.tags
    std::string group, variant;
    bool primary = false;
    int program = -1;      // -1 for none
    int flags = 0;         // CLAP's, as bits: 1 factory, 2 user, 4 demo
    bool preview = false;
};

// A file of a pack. An exploded patch is one: its folder's path, format synp, its entries' sizes summed, no hash.
struct CatalogFile {
    std::string path, section, format;
    int64_t size = -1;     // -1 for none
    std::string hash;      // "" for none
    std::string content;   // a patch's content hash (synp::content), "" for a file that is no patch
};

struct CatalogPack {
    std::string slug, uid, root, path, title, vendor, owner, status, image, json = "null";
    std::vector<std::string> category, flags;
    bool writable = false;
    std::string stamp;     // what the pack lists, as one value; "" to have it worked out from the rows
    std::vector<CatalogFile> files;
    std::vector<CatalogRow> items;
};

// A catalog's rows: what writing it takes.
struct CatalogData {
    std::string builder;   // "FSVR 0.8.5", in the catalog's meta
    std::string stamp;     // what it was made of, kept in meta as "stamp" when not ""
    std::vector<CatalogPack> packs;
};

// synp/sql/catalog.sql's statements by name, each as the file says to run it.
const std::map<std::string, std::string>& catalogStatements();
// What a pack lists, as one value: it changes when its title, a file or an item does.
std::string packStamp(const CatalogPack& p);
// The stamp the catalog at path was made with; "" when there is none, it cannot be read, or its schema is another.
std::string catalogStampAt(const std::string& path);
// Makes the catalog in a file beside path, which then takes its place, so a reader never sees half of one. False,
// with err saying why, when it cannot (a pack too big for its ids, a reader holding the old one); the catalog at path
// stays as it was.
bool writeCatalog(const std::string& path, const CatalogData& data, std::string& err);

} // namespace fsvr
