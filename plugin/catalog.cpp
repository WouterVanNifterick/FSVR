#include "catalog.h"
#include "patchfiles/json.h"
#include "patchfiles/synp.h"
#include <sqlite3.h>
#include <algorithm>
#include <atomic>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <vector>
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

namespace fsvr {

namespace fs = std::filesystem;
using json::Value;

namespace {

// Schema 1, statement for statement as the FS1x editor makes it, so that either one's catalog is the other's.
const char* const kSchemaSql = R"sql(
CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);
CREATE TABLE packs (
  id INTEGER PRIMARY KEY, slug TEXT NOT NULL UNIQUE, uid TEXT,
  root TEXT NOT NULL, path TEXT NOT NULL,
  title TEXT NOT NULL, vendor TEXT, owner TEXT NOT NULL, status TEXT, category TEXT, image TEXT,
  flags INTEGER NOT NULL DEFAULT 0, items INTEGER NOT NULL DEFAULT 0,
  writable INTEGER NOT NULL DEFAULT 0, stamp TEXT NOT NULL, json TEXT NOT NULL);
CREATE TABLE files (
  id INTEGER PRIMARY KEY, pack INTEGER NOT NULL REFERENCES packs,
  path TEXT NOT NULL, section TEXT NOT NULL DEFAULT '', format TEXT NOT NULL, size INTEGER, hash TEXT);
CREATE TABLE items (
  id INTEGER PRIMARY KEY,
  key TEXT,
  pack INTEGER NOT NULL REFERENCES packs,
  file INTEGER NOT NULL REFERENCES files,
  entry INTEGER,
  parent INTEGER REFERENCES items,
  head INTEGER REFERENCES items,
  variants INTEGER,
  name TEXT NOT NULL, kind TEXT NOT NULL, synth TEXT, category TEXT, category_native TEXT, creators TEXT,
  grp TEXT, variant TEXT, is_primary INTEGER NOT NULL DEFAULT 0,
  program INTEGER, flags INTEGER NOT NULL DEFAULT 0, preview INTEGER NOT NULL DEFAULT 0);
CREATE INDEX items_key ON items (key) WHERE key IS NOT NULL;
CREATE INDEX items_parent ON items (parent) WHERE parent IS NOT NULL;
CREATE INDEX items_group ON items (pack, grp) WHERE grp IS NOT NULL;
CREATE INDEX items_variants ON items (head) WHERE head IS NOT NULL;
CREATE INDEX items_patches ON items (kind, synth, category, category_native, pack, head) WHERE entry IS NULL;
CREATE TABLE tags (
  item INTEGER NOT NULL REFERENCES items,
  source TEXT NOT NULL,
  key TEXT NOT NULL,
  value TEXT NOT NULL);
CREATE INDEX tags_kv ON tags (key, value);
CREATE INDEX tags_item ON tags (item);
CREATE TABLE links (item INTEGER NOT NULL REFERENCES items, rel TEXT NOT NULL, target TEXT NOT NULL);
CREATE INDEX links_item ON links (item);
CREATE VIEW items_words AS
  SELECT i.id AS id,
    i.name || ' ' || coalesce(i.creators, '') || ' ' || coalesce(i.grp, '') || ' ' ||
    CASE WHEN i.entry IS NULL THEN p.title || ' ' || f.section ELSE '' END || ' ' ||
    coalesce((SELECT group_concat(t.key || ' ' || t.value, ' ') FROM tags t WHERE t.item = i.id AND t.source = 'creator'), '') AS words
  FROM items i JOIN packs p ON p.id = i.pack JOIN files f ON f.id = i.file;
CREATE VIRTUAL TABLE items_fts USING fts5 (
  words, content = '', detail = none, columnsize = 0, tokenize = 'unicode61 remove_diacritics 2');
)sql";

// A pack's id times this is the first id of its files and of its items: a pack holds fewer of either.
constexpr int64_t kPackSpan = int64_t(1) << 24;

using Row = CatalogRow;
using FileRow = CatalogFile;
using Pack = CatalogPack;

std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(' '), e = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, e - a + 1);
}

// A name as a pack's id: lower-case letters and digits, a hyphen for each run of anything else.
std::string slugOf(const std::string& name) {
    std::string out;
    bool gap = false;
    for (unsigned char c : name) {
        if (c < 0x80 && std::isalnum(c)) {
            if (gap && !out.empty()) out += '-';
            out += (char)std::tolower(c);
            gap = false;
        } else {
            gap = true;
        }
    }
    return out.empty() ? "pack" : out;
}

std::string hex16(const std::string& text) {
    return synp::sha256((const uint8_t*)text.data(), text.size()).substr(0, 16);
}

int flagBits(const std::vector<std::string>& flags) {
    int bits = 0;
    for (auto& f : flags) bits |= f == "factory" ? 1 : f == "user" ? 2 : f == "demo" ? 4 : 0;
    return bits;
}

const char* kindOf(const Bank& b, const Item& it) {
    if (!b.perfs.empty() && &it >= b.perfs.data() && &it < b.perfs.data() + b.perfs.size()) return "performance";
    if (!b.voices.empty() && &it >= b.voices.data() && &it < b.voices.data() + b.voices.size()) return "voice";
    return "fseq";
}

// What an item's sysex says of it: its synth, and an FS1R item's category, as MIDI 2.0's and as the FS1R's code.
void describe(Row& r, const Item& it) {
    r.synth = it.address ? "fs1r" : "dx7";
    if (it.address && it.category > 0 && it.category < 23) {
        r.category = {synp::midiCategory(it.category)};
        r.categoryNative = synp::kFs1rCodes[it.category];
    }
}

// A path under a folder, '/' between its parts; "" for the folder itself.
std::string under(const std::string& path, const std::string& folder) {
    std::string rel = fs::u8path(path).lexically_relative(fs::u8path(folder)).generic_u8string();
    return rel == "." ? std::string() : rel;
}

int64_t sizeOf(const std::string& path) {
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    if (!fs::is_regular_file(p, ec)) return -1;
    const auto n = fs::file_size(p, ec);
    return ec ? -1 : (int64_t)n;
}

std::string formatOf(const std::string& path) {
    std::string ext = lower(fs::u8path(path).extension().u8string());
    return ext.empty() ? ext : ext.substr(1);
}

// A bank read from sysex as one file: itself, and when it holds more than one patch, each of them under it, a kind
// at a time and numbered among its kind. Its key is that of bytes (the file's), else of its patches' sysex.
void addBank(Pack& p, const Bank& b, const FileRow& file, const std::vector<uint8_t>* bytes) {
    struct One { const Item* it; const char* kind; int program; };
    std::vector<One> all;
    int n = 0;
    for (auto& it : b.perfs)
        if (!it.ofVoice) all.push_back({&it, "performance", ++n});   // a voice's own performance is not in the file
    n = 0;
    for (auto& it : b.voices) all.push_back({&it, "voice", ++n});
    n = 0;
    for (auto& it : b.fseqs) all.push_back({&it, "fseq", ++n});
    if (all.empty()) return;
    Row bank;
    bank.file = (int)p.files.size();
    p.files.push_back(file);
    if (all.size() == 1) {
        bank.key = itemKey(*all[0].it);
        bank.name = trimmed(all[0].it->name);
        bank.kind = all[0].kind;
        describe(bank, *all[0].it);
        p.items.push_back(std::move(bank));
        return;
    }
    if (bytes) {
        bank.key = synp::hashKey(*bytes);
    } else {
        std::vector<uint8_t> syx;
        for (auto& one : all) syx.insert(syx.end(), one.it->syx.begin(), one.it->syx.end());
        bank.key = synp::hashKey(syx);
    }
    bank.name = b.name;
    bank.kind = "bank";
    bank.synth = all[0].it->address ? "fs1r" : "dx7";
    const int parent = (int)p.items.size();
    p.items.push_back(bank);
    for (size_t k = 0; k < all.size(); ++k) {
        Row e;
        e.key = itemKey(*all[k].it);
        e.file = bank.file;
        e.entry = (int)k;
        e.parent = parent;
        e.name = trimmed(all[k].it->name);
        e.kind = all[k].kind;
        describe(e, *all[k].it);
        e.program = all[k].program;
        p.items.push_back(std::move(e));
    }
}

// A patch file: the patch, as its meta.json says and else as its sysex does, and its contents under it.
void addPatchFile(Pack& p, const Library::FileRead& r, const FileRow& file) {
    const synp::Patch& f = r.file->file;
    const Bank& b = *r.bank;
    const std::string& uid = r.file->meta.uid;
    const Item* patch = patchItem(b);
    Row row;
    row.file = (int)p.files.size();
    p.files.push_back(file);
    row.key = patch ? itemKey(*patch) : !uid.empty() ? synp::uidKey(uid) : synp::hashKey(*r.stream);
    row.name = f.text("name");
    if (row.name.empty()) row.name = patch ? trimmed(patch->name) : fs::u8path(file.path).stem().u8string();
    row.kind = f.text("kind");
    if (row.kind.empty()) row.kind = patch ? kindOf(b, *patch) : "bank";
    if (patch) describe(row, *patch);
    else if (!b.voices.empty() || !b.perfs.empty()) row.synth = (!b.perfs.empty() ? b.perfs[0] : b.voices[0]).address ? "fs1r" : "dx7";
    else row.synth = "fs1r";
    if (const std::string s = f.text("synth"); !s.empty()) row.synth = s;
    if (std::vector<std::string> c = f.list("category"); !c.empty()) row.category = std::move(c);
    if (const std::string c = f.text("categoryNative"); !c.empty()) row.categoryNative = c;
    row.creators = r.file->meta.creators;
    row.tags = r.file->meta.tags;
    row.group = f.text("group");
    row.variant = f.text("variant");
    if (const Value* v = f.meta.get("primary")) row.primary = v->type == Value::Bool && v->b;
    const int parent = (int)p.items.size();
    p.items.push_back(row);
    const std::vector<Content> contents = contentsOf(b);
    for (size_t n = 0; n < contents.size(); ++n) {
        const Content& c = contents[n];
        Row e;
        // Its place in the file's contents, even where that is the patch itself (a file of one voice lists it).
        e.key = !uid.empty() ? synp::uidKey(uid, (int)n) : c.item ? itemKey(*c.item) : row.key + "#" + std::to_string(n);
        e.file = row.file;
        e.entry = (int)n;
        e.parent = parent;
        e.name = c.name;
        e.kind = c.kind;
        if (c.item) describe(e, *c.item);
        else e.synth = row.synth;
        e.program = c.part;
        p.items.push_back(std::move(e));
    }
}

// A bank built into the plug-in, as a pack of one file.
Pack builtinPack(const Bank& b) {
    Pack p;
    p.slug = slugOf(b.name);
    p.root = "packs";
    p.path = p.slug;
    p.title = b.name;
    p.owner = b.name.rfind("Yamaha", 0) == 0 ? "yamaha" : "third-party";
    p.flags = {"factory"};
    addBank(p, b, {b.name, "", "syx", -1}, nullptr);
    return p;
}

// A folder of the library, or a .synpack, with the folders in it: their patch files, each folder a section.
Pack folderPack(const Library& lib, int top) {
    const Bank& t = lib.banks[(size_t)top];
    Pack p;
    const auto m = lib.packs.find(t.path);
    const Value* manifest = m != lib.packs.end() ? &m->second : nullptr;
    auto text = [&](const char* member) {
        const Value* v = manifest ? manifest->get(member) : nullptr;
        return v ? v->str() : std::string();
    };
    p.slug = !text("id").empty() ? text("id") : slugOf(t.name);
    p.uid = text("uid");
    p.root = t.packed ? "added" : "user";
    p.path = under(t.path, lib.dir);
    p.title = !text("title").empty() ? text("title") : t.name;
    p.vendor = text("vendor");
    p.owner = !text("owner").empty() ? text("owner") : t.packed ? "third-party" : "own";
    p.status = text("status");
    p.image = text("image");
    if (const Value* c = manifest ? manifest->get("category") : nullptr) p.category = c->stringList();
    if (const Value* f = manifest ? manifest->get("flags") : nullptr) p.flags = f->stringList();
    else if (!t.packed) p.flags = {"user"};
    p.writable = !t.packed;
    if (manifest) p.json = json::stringify(*manifest, 0);
    for (int k : lib.under(top)) {
        const Bank& b = lib.banks[(size_t)k];
        const std::string section = under(b.path, t.path);
        for (auto& f : b.files) {
            const Library::FileRead r = lib.fileRead(f.path);
            if (!r.file || !r.bank || r.bank->empty()) continue;
            addPatchFile(p, r, {under(f.path, t.path), section, formatOf(f.path), sizeOf(f.path)});
        }
    }
    return p;
}

// A .syx (or .fs1) in the library's own folder, as a pack of that file.
Pack filePack(const Library& lib, const Bank& b) {
    Pack p;
    p.slug = slugOf(b.name);
    p.root = "user";
    p.path = under(b.path, lib.dir);
    p.title = b.name;
    p.owner = "own";
    p.flags = {"user"};
    p.writable = true;
    std::vector<uint8_t> bytes;
    const bool read = readFile(b.path, bytes);
    addBank(p, b, {p.path, "", formatOf(b.path), sizeOf(b.path)}, read ? &bytes : nullptr);
    return p;
}

// The packs in the order a list shows them, their slugs made unique.
std::vector<Pack> packsOf(const CatalogSource& from) {
    std::vector<Pack> packs;
    if (from.factory && !from.factory->empty()) packs.push_back(builtinPack(*from.factory));
    if (from.lib) {
        const Library& lib = *from.lib;
        for (auto& b : lib.banks)
            if (b.path.empty() && !b.empty()) packs.push_back(builtinPack(b));
        for (int k = 0; k < (int)lib.banks.size(); ++k) {
            const Bank& b = lib.banks[(size_t)k];
            if (b.path.empty() || b.depth != 0) continue;
            packs.push_back(b.folder ? folderPack(lib, k) : filePack(lib, b));
        }
    }
    std::set<std::string> taken;
    for (auto& p : packs) {
        const std::string base = p.slug;
        for (int n = 2; !taken.insert(p.slug).second; ++n) p.slug = base + "-" + std::to_string(n);
    }
    packs.erase(std::remove_if(packs.begin(), packs.end(), [](const Pack& p) { return p.items.empty(); }), packs.end());
    return packs;
}

// What a pack lists, as one value: it changes when its title, a file or an item does.
std::string packStamp(const Pack& p) {
    std::string s = p.title + "\n";
    for (auto& f : p.files) s += f.path + "|" + f.format + "|" + std::to_string(f.size) + "\n";
    for (auto& r : p.items) s += r.key + "|" + r.name + "|" + r.kind + "|" + std::to_string(r.entry) + "\n";
    return hex16(s);
}

// A list as the catalog keeps it in one column: a value a line, the first first; "" (NULL) for none.
std::string lines(const std::vector<std::string>& values) {
    std::string out;
    for (size_t k = 0; k < values.size(); ++k) out += (k ? "\n" : "") + values[k];
    return out;
}

class Statement {
public:
    Statement(sqlite3* db, const char* sql) { sqlite3_prepare_v2(db, sql, -1, &s_, nullptr); }
    ~Statement() { sqlite3_finalize(s_); }
    Statement(const Statement&) = delete;
    Statement& operator=(const Statement&) = delete;
    bool ok() const { return s_ != nullptr; }
    Statement& text(const std::string& v) {
        sqlite3_bind_text(s_, ++k_, v.data(), (int)v.size(), SQLITE_TRANSIENT);
        return *this;
    }
    Statement& textOrNull(const std::string& v) { return v.empty() ? null() : text(v); }
    Statement& number(int64_t v) {
        sqlite3_bind_int64(s_, ++k_, v);
        return *this;
    }
    Statement& null() {
        sqlite3_bind_null(s_, ++k_);
        return *this;
    }
    bool run() {
        const int rc = sqlite3_step(s_);
        sqlite3_reset(s_);
        sqlite3_clear_bindings(s_);
        k_ = 0;
        return rc == SQLITE_DONE;
    }
    // The first column of the first row, "" for none; the statement is then done.
    std::string first() {
        std::string out;
        if (sqlite3_step(s_) == SQLITE_ROW)
            if (const unsigned char* t = sqlite3_column_text(s_, 0)) out = (const char*)t;
        sqlite3_reset(s_);
        return out;
    }
private:
    sqlite3_stmt* s_ = nullptr;
    int k_ = 0;
};

bool exec(sqlite3* db, const char* sql, std::string& err) {
    char* why = nullptr;
    if (sqlite3_exec(db, sql, nullptr, nullptr, &why) == SQLITE_OK) return true;
    err = why ? why : sqlite3_errmsg(db);
    sqlite3_free(why);
    return false;
}

// Where each patch of a pack stands in a folded list: the patch its group shows (its primary, else its first) and,
// on that one, how many patches the group has. A patch of no group stands for itself.
void headsOf(const std::vector<Row>& items, std::vector<int>& head, std::vector<int>& variants) {
    head.assign(items.size(), -1);
    variants.assign(items.size(), 0);
    std::map<std::string, std::vector<int>> groups;
    std::vector<const std::vector<int>*> order;
    for (int at = 0; at < (int)items.size(); ++at) {
        if (items[(size_t)at].group.empty() || items[(size_t)at].entry >= 0) continue;
        auto& members = groups[items[(size_t)at].group];
        if (members.empty()) order.push_back(&members);
        members.push_back(at);
    }
    for (const auto* members : order) {
        const auto primary = std::find_if(members->begin(), members->end(), [&](int at) { return items[(size_t)at].primary; });
        const int first = primary != members->end() ? *primary : members->front();
        for (int at : *members)
            if (at != first) head[(size_t)at] = first;
        if (members->size() > 1) variants[(size_t)first] = (int)members->size();
    }
}

bool putPacks(sqlite3* db, const std::vector<Pack>& packs, std::string& err) {
    Statement addPack(db, "INSERT INTO packs (id, slug, uid, root, path, title, vendor, owner, status, category, image, flags, items, writable, stamp, json) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    Statement addFile(db, "INSERT INTO files (id, pack, path, section, format, size, hash) VALUES (?, ?, ?, ?, ?, ?, ?)");
    Statement addItem(db, "INSERT INTO items (id, key, pack, file, entry, parent, head, variants, name, kind, synth, category, category_native, creators, grp, variant, is_primary, program, flags, preview) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)");
    Statement addTag(db, "INSERT INTO tags (item, source, key, value) VALUES (?, ?, ?, ?)");
    Statement addWords(db, "INSERT INTO items_fts (rowid, words) SELECT id, words FROM items_words WHERE id >= ? AND id < ?");
    for (const Statement* s : {&addPack, &addFile, &addItem, &addTag, &addWords})
        if (!s->ok()) {
            err = sqlite3_errmsg(db);
            return false;
        }
    auto failed = [&] {
        err = sqlite3_errmsg(db);
        return false;
    };
    for (size_t k = 0; k < packs.size(); ++k) {
        const Pack& p = packs[k];
        const int64_t place = (int64_t)k + 1, first = place * kPackSpan;
        const int flags = flagBits(p.flags);
        if (!addPack.number(place).text(p.slug).textOrNull(p.uid).text(p.root).text(p.path).text(p.title).textOrNull(p.vendor)
                 .text(p.owner).textOrNull(p.status).textOrNull(lines(p.category)).textOrNull(p.image).number(flags)
                 .number((int64_t)p.items.size()).number(p.writable ? 1 : 0).text(packStamp(p)).text(p.json).run())
            return failed();
        for (size_t f = 0; f < p.files.size(); ++f) {
            const FileRow& file = p.files[f];
            addFile.number(first + (int64_t)f).number(place).text(file.path).text(file.section).text(file.format);
            if (file.size >= 0) addFile.number(file.size);
            else addFile.null();
            if (!addFile.null().run()) return failed();
        }
        std::vector<int> head, variants;
        headsOf(p.items, head, variants);
        for (size_t at = 0; at < p.items.size(); ++at) {
            const Row& r = p.items[at];
            const int64_t id = first + (int64_t)at;
            // An entry keyed as its patch and its place in it is found by those, and keeps no key of its own.
            const bool derived = r.parent >= 0 && r.entry >= 0 && r.key == p.items[(size_t)r.parent].key + "#" + std::to_string(r.entry);
            addItem.number(id);
            if (derived) addItem.null();
            else addItem.text(r.key);
            addItem.number(place).number(first + r.file);
            if (r.entry >= 0) addItem.number(r.entry);
            else addItem.null();
            if (r.parent >= 0) addItem.number(first + r.parent);
            else addItem.null();
            if (head[at] >= 0) addItem.number(first + head[at]);
            else addItem.null();
            if (variants[at] > 0) addItem.number(variants[at]);
            else addItem.null();
            addItem.text(r.name).text(r.kind).textOrNull(r.synth).textOrNull(lines(r.category)).textOrNull(r.categoryNative)
                .textOrNull(lines(r.creators)).textOrNull(r.group).textOrNull(r.variant).number(r.primary ? 1 : 0);
            if (r.program > 0) addItem.number(r.program);
            else addItem.null();
            if (!addItem.number(flags).number(0).run()) return failed();
            for (auto& tag : r.tags) {
                const synp::Tag t = synp::parseTag(tag);
                if (!addTag.number(id).text("creator").text(t.key).text(t.value).run()) return failed();
            }
        }
        if (!addWords.number(first).number(first + kPackSpan).run()) return failed();
    }
    return true;
}

bool build(sqlite3* db, const CatalogData& data, std::string& err) {
    if (!exec(db, "PRAGMA journal_mode = OFF; PRAGMA synchronous = OFF; PRAGMA foreign_keys = ON;", err)) return false;
    if (!exec(db, kSchemaSql, err)) return false;
    {
        Statement meta(db, "INSERT INTO meta (key, value) VALUES (?, ?)");
        if (!meta.text("schema").text(std::to_string(kCatalogSchema)).run() || !meta.text("builder").text(data.builder).run() ||
            !meta.text("stamp").text(data.stamp).run()) {
            err = sqlite3_errmsg(db);
            return false;
        }
    }
    // A variant may come before the primary it names as its head: the references hold once every pack is in.
    if (!exec(db, "BEGIN; PRAGMA defer_foreign_keys = ON;", err)) return false;
    if (!putPacks(db, data.packs, err)) {
        std::string ignored;
        exec(db, "ROLLBACK", ignored);
        return false;
    }
    // Then the words merged into one tree and the file compacted, as the editor leaves its own.
    return exec(db, "COMMIT", err) && exec(db, "INSERT INTO items_fts (items_fts) VALUES ('optimize'); VACUUM;", err);
}

std::atomic<unsigned> builds{0};

} // namespace

std::string catalogStamp(const CatalogSource& from) {
    std::string s = from.builder + "\n" + std::to_string(kCatalogSchema) + "\n";
    auto sizes = [&](const Bank& b) {
        s += b.name + "|" + std::to_string(b.perfs.size()) + "|" + std::to_string(b.voices.size()) + "|" + std::to_string(b.fseqs.size()) + "\n";
    };
    if (from.factory) sizes(*from.factory);
    if (from.lib) {
        for (auto& b : from.lib->banks)
            if (b.path.empty()) sizes(b);
        s += from.lib->stamp();
    }
    return hex16(s);
}

std::string catalogStampAt(const std::string& path) {
    std::error_code ec;
    if (!fs::is_regular_file(fs::u8path(path), ec)) return {};
    sqlite3* db = nullptr;
    std::string stamp;
    if (sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK) {
        Statement schema(db, "SELECT value FROM meta WHERE key = 'schema'");
        Statement made(db, "SELECT value FROM meta WHERE key = 'stamp'");
        if (schema.ok() && made.ok() && schema.first() == std::to_string(kCatalogSchema)) stamp = made.first();
    }
    sqlite3_close(db);
    return stamp;
}

CatalogData catalogData(const CatalogSource& from) {
    return {from.builder, catalogStamp(from), packsOf(from)};
}

bool writeCatalog(const std::string& path, const CatalogSource& from, std::string& err) {
    return writeCatalog(path, catalogData(from), err);
}

bool writeCatalog(const std::string& path, const CatalogData& data, std::string& err) {
    const fs::path target = fs::u8path(path);
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
#ifdef _WIN32
    const int pid = _getpid();
#else
    const int pid = (int)getpid();
#endif
    // Another instance may be making one too: each makes its own file, and the last to finish is the catalog.
    const fs::path temp = target.parent_path() / (target.filename().u8string() + "." + std::to_string(pid) + "-" + std::to_string(builds++) + ".tmp");
    fs::remove(temp, ec);
    sqlite3* db = nullptr;
    bool ok = sqlite3_open_v2(temp.u8string().c_str(), &db, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) == SQLITE_OK;
    if (!ok) err = db ? sqlite3_errmsg(db) : "cannot open " + temp.u8string();
    else ok = build(db, data, err);
    sqlite3_close(db);
    if (ok) {
        fs::rename(temp, target, ec);
        if (ec) {
            err = ec.message();
            ok = false;
        }
    }
    if (!ok) fs::remove(temp, ec);
    return ok;
}

} // namespace fsvr
