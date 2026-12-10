// The patch library's catalog: catalog.sqlite, the tables the FS1x editor makes of its packs (schema 1,
// docs/patch_store.md), made here of FSVR's banks so that a browser, or a host listing presets, finds an item by its
// words, its kind, its category or its tags without reading the files. Each bank at the top of the library is a pack:
// the factory set and the other built-in banks, each folder, each .synpack, each .syx. It is made again whenever the
// library changes and never edited, so deleting it loses nothing; what the user keeps about items
// (library-state.json) is not in it.
#pragma once
#include "library.h"
#include <cstdint>
#include <string>
#include <vector>

namespace fsvr {

constexpr int kCatalogSchema = 1;

// What the catalog is made of: the factory set, then the library's banks (the built-in ones lead them).
struct CatalogSource {
    const Bank* factory = nullptr;
    const Library* lib = nullptr;
    std::string builder;   // "FSVR 0.8.5", in the catalog's meta
};

// An item as the catalog keeps it: a patch file, a bank, one patch of a bank, or an entry of a patch.
struct CatalogRow {
    std::string key;
    int file = 0;          // its file's place in the pack
    int entry = -1;        // its place in its file, -1 for the whole file
    int parent = -1;       // the row of the patch or bank it is in, -1 for none
    std::string name, kind, synth;
    std::vector<std::string> category;   // MIDI 2.0's, the main one first
    std::string categoryNative;
    std::vector<std::string> creators, tags;
    std::string group, variant;
    bool primary = false;
    int program = 0;       // 0 for none
};

struct CatalogFile {
    std::string path, section, format;
    int64_t size = -1;     // -1 for none
};

struct CatalogPack {
    std::string slug, uid, root, path, title, vendor, owner, status, image, json = "null";
    std::vector<std::string> category, flags;
    bool writable = false;
    std::vector<CatalogFile> files;
    std::vector<CatalogRow> items;
};

// The catalog's rows, read from the banks: what writing it takes, which the banks may change after.
struct CatalogData {
    std::string builder, stamp;
    std::vector<CatalogPack> packs;
};

// What the catalog would be made of, as one value: the builder, the schema, the built-in banks' sizes and what the
// library's last look found. A catalog made with the same stamp holds what a new one would.
std::string catalogStamp(const CatalogSource& from);
// The stamp the catalog at path was made with; "" when there is none, it cannot be read, or its schema is another.
std::string catalogStampAt(const std::string& path);
// The rows of every bank, read while nothing changes the banks.
CatalogData catalogData(const CatalogSource& from);
// Makes the catalog in a file beside path, which then takes its place, so a reader never sees half of one. False,
// with err saying why, when it cannot; the catalog at path stays as it was. The second form reads the banks first.
bool writeCatalog(const std::string& path, const CatalogData& data, std::string& err);
bool writeCatalog(const std::string& path, const CatalogSource& from, std::string& err);

} // namespace fsvr
