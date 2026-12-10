// FSVR's library as the patch library's catalog (catalog.h): each bank at the top of the library is a pack, the
// factory set and the other built-in banks, each folder, each .synpack, each .syx, so that a browser, or a host
// listing presets, finds an item by its words, its kind, its category or its tags without reading the files
// (docs/patch_store.md, The catalog). It is made again whenever the library changes and never edited, so deleting it
// loses nothing; what the user keeps about items (library-state.json) is not in it.
#pragma once
#include "synp/catalog.h"
#include "library.h"
#include <string>

namespace fsvr {

// What the catalog is made of: the factory set, then the library's banks (the built-in ones lead them).
struct CatalogSource {
    const Bank* factory = nullptr;
    const Library* lib = nullptr;
    std::string builder;   // "FSVR 0.8.5", in the catalog's meta
};

// What the catalog would be made of, as one value: the builder, the schema, the built-in banks' sizes and what the
// library's last look found. A catalog made with the same stamp holds what a new one would.
std::string catalogStamp(const CatalogSource& from);
// The rows of every bank, read while nothing changes the banks, with that stamp.
synp::CatalogData catalogData(const CatalogSource& from);
// The catalog of the banks, read and written (synp/catalog.h, synp::writeCatalog).
bool writeCatalog(const std::string& path, const CatalogSource& from, std::string& err);

} // namespace fsvr
