// synp_conformance <synp folder>: the patch library's conformance vectors (synp/conformance; its README says what
// counts as a pass) run against src/patchfiles, after checking that the folder is still the copy its SYNP.stamp
// names. Built with the plug-in (FSVR_SYNP_CATALOG, plugin/CMakeLists.txt), it also builds the catalog of
// conformance/catalog/packs.json with plugin/catalog.cpp and compares every table with tables.json. Prints each
// failure and a count per area; exits non-zero on any failure.
#include "patchfiles/json.h"
#include "patchfiles/synp.h"
#include "patchfiles/zip.h"
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <vector>
#ifdef FSVR_SYNP_CATALOG
#include "catalog.h"
#include <sqlite3.h>
#endif

namespace fs = std::filesystem;
using fsvr::json::Value;
namespace json = fsvr::json;
namespace synp = fsvr::synp;
namespace zip = fsvr::zip;

namespace {

fs::path root;
int fails = 0;

void fail(const std::string& area, const std::string& name, const std::string& why) {
    ++fails;
    std::printf("FAIL %s/%s: %s\n", area.c_str(), name.c_str(), why.c_str());
}

bool readFile(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream f(p, std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>());
    return true;
}

std::vector<uint8_t> bytesOf(const std::string& s) { return std::vector<uint8_t>(s.begin(), s.end()); }

std::vector<uint8_t> unhex(const std::string& hex) {
    std::vector<uint8_t> out;
    for (size_t k = 0; k + 1 < hex.size(); k += 2) out.push_back((uint8_t)std::stoi(hex.substr(k, 2), nullptr, 16));
    return out;
}

std::string sha(const std::vector<uint8_t>& d) { return synp::sha256(d.data(), d.size()); }

// Two JSON values alike as values: an object's members in any order.
bool same(const Value& a, const Value& b) {
    if (a.type != b.type) return false;
    switch (a.type) {
    case Value::Null: return true;
    case Value::Bool: return a.b == b.b;
    case Value::Number: return a.n == b.n;
    case Value::String: return a.s == b.s;
    case Value::Array:
        if (a.items.size() != b.items.size()) return false;
        for (size_t k = 0; k < a.items.size(); ++k)
            if (!same(a.items[k], b.items[k])) return false;
        return true;
    case Value::Object:
        if (a.members.size() != b.members.size()) return false;
        for (auto& m : a.members) {
            const Value* other = b.get(m.first);
            if (!other || !same(m.second, *other)) return false;
        }
        return true;
    }
    return false;
}

std::string text(const Value& v) { return json::stringify(v, 0); }

const Value* member(const Value& v, const char* key) { return v.get(key); }
std::string str(const Value& v, const char* key) {
    const Value* m = v.get(key);
    return m ? m->str() : std::string();
}
double num(const Value& v, const char* key) {
    const Value* m = v.get(key);
    return m && m->type == Value::Number ? m->n : -1;
}
bool refused(const Value& expect) {
    const Value* r = expect.get("refused");
    return r && r->type == Value::Bool && r->b;
}

// An area's cases.json: its cases, or none (a failure) when it cannot be read.
std::vector<Value> casesOf(const std::string& area) {
    std::vector<uint8_t> raw;
    Value doc;
    if (!readFile(root / "conformance" / area / "cases.json", raw) || !json::parse(raw, doc) || !doc.get("cases")) {
        fail(area, "cases.json", "cannot be read");
        return {};
    }
    return doc.get("cases")->items;
}

struct Count {
    std::string area;
    int run = 0, passed = 0;
};
std::vector<Count> counts;

// Runs each case of an area through check, which returns "" for a pass or why it failed.
template <typename Check>
void area(const std::string& name, Check check) {
    Count c{name};
    for (const Value& kase : casesOf(name)) {
        ++c.run;
        const std::string why = check(kase, *kase.get("expect"));
        if (why.empty()) ++c.passed;
        else fail(name, str(kase, "name"), why);
    }
    counts.push_back(c);
}

// The copy is the one its stamp names: SHA-256 over "<sha-256 of the bytes> <path>" lines, in path order, the stamp
// left out (tools/sync_synp.py).
void stampCheck() {
    std::vector<std::pair<std::string, fs::path>> files;
    std::error_code ec;
    for (auto it = fs::recursive_directory_iterator(root, ec); it != fs::recursive_directory_iterator(); it.increment(ec)) {
        if (ec) break;
        if (!it->is_regular_file()) continue;
        const std::string rel = it->path().lexically_relative(root).generic_u8string();
        if (rel != "SYNP.stamp") files.push_back({rel, it->path()});
    }
    std::sort(files.begin(), files.end());
    std::string lines;
    for (auto& f : files) {
        std::vector<uint8_t> d;
        readFile(f.second, d);
        lines += sha(d) + " " + f.first + "\n";
    }
    const std::string have = sha(bytesOf(lines));
    std::vector<uint8_t> stamp;
    std::string want, commit;
    if (readFile(root / "SYNP.stamp", stamp)) {
        const std::string s(stamp.begin(), stamp.end());
        size_t at = 0;
        while (at < s.size()) {
            size_t end = s.find('\n', at);
            if (end == std::string::npos) end = s.size();
            const std::string line = s.substr(at, end - at);
            if (line.rfind("tree ", 0) == 0) want = line.substr(5);
            if (line.rfind("commit ", 0) == 0) commit = line.substr(7);
            at = end + 1;
        }
    }
    Count c{"stamp", 1, 0};
    if (want.empty()) fail("stamp", "SYNP.stamp", "missing");
    else if (want != have) fail("stamp", "SYNP.stamp", "synp/ is not the copy its stamp names: tree " + have + ", stamped " + want + " (tools/sync_synp.py)");
    else {
        c.passed = 1;
        std::printf("synp/ is synp %s, %zu files\n", commit.substr(0, 9).c_str(), files.size());
    }
    counts.push_back(c);
}

std::string jsonCase(const Value& kase, const Value& expect) {
    Value v;
    std::string why;
    if (!json::parse(str(kase, "input"), v, &why)) return "not read: " + why;
    if (json::stringify(v, 0) != str(expect, "compact")) return "compact " + json::stringify(v, 0);
    if (json::stringify(v, 2) != str(expect, "pretty")) return "pretty " + json::stringify(v, 2);
    return "";
}

std::string tagCase(const Value& kase, const Value& expect) {
    const synp::Tag t = synp::parseTag(str(kase, "input"));
    if (t.key != str(expect, "key") || t.value != str(expect, "value")) return "split as [" + t.key + "] [" + t.value + "]";
    if (synp::tagOf(t.key, t.value) != str(expect, "tag")) return "written back as " + synp::tagOf(t.key, t.value);
    return "";
}

std::string metaCase(const Value& kase, const Value& expect) {
    Value meta;
    std::vector<std::string> problems;
    std::string err;
    const bool read = synp::parseMeta(bytesOf(str(kase, "input")), meta, problems, err);
    if (refused(expect)) return read ? "read, where it is refused" : "";
    if (!read) return "refused: " + err;
    if (!same(meta, *expect.get("meta"))) return "read as " + text(meta);
    if ((double)problems.size() != num(expect, "problems")) return std::to_string(problems.size()) + " problems";
    if (synp::metaJson(meta) != str(expect, "written")) return "written as " + synp::metaJson(meta);
    return "";
}

std::string keyCase(const Value& kase, const Value& expect) {
    if (const Value* u = member(kase, "uid")) {
        const std::vector<uint8_t> random = unhex(str(*u, "random"));
        if (random.size() != 10) return "random is not 10 bytes";
        const std::string uid = synp::newUid((uint64_t)num(*u, "now"), random.data());
        return uid == expect.str() ? "" : "uid " + uid;
    }
    if (const Value* u = member(kase, "isUid")) {
        const bool is = synp::isUid(str(*u, "value"));
        return expect.type == Value::Bool && is == expect.b ? "" : std::string("isUid ") + (is ? "true" : "false");
    }
    if (const Value* h = member(kase, "hash")) {
        const std::string key = synp::hashKey(unhex(str(*h, "hex")));
        return key == expect.str() ? "" : "key " + key;
    }
    return "no uid, isUid or hash";
}

std::string zipCase(const Value& kase, const Value& expect) {
    const fs::path dir = root / "conformance" / "zip";
    std::vector<uint8_t> file;
    if (!readFile(dir / fs::u8path(str(kase, "file")), file)) return "no file " + str(kase, "file");
    std::vector<zip::Entry> entries;
    const bool read = zip::read(file, entries);
    if (refused(expect)) return read ? "read, where it is refused" : "";
    if (!read) return "refused";
    const std::vector<Value>& want = expect.get("entries")->items;
    if (entries.size() != want.size()) return std::to_string(entries.size()) + " entries";
    for (size_t k = 0; k < entries.size(); ++k) {
        const zip::Entry& e = entries[k];
        if (e.name != str(want[k], "name") || (double)e.data.size() != num(want[k], "size") ||
            (double)zip::crc32(e.data) != num(want[k], "crc32") || sha(e.data) != str(want[k], "sha256"))
            return "entry " + std::to_string(k) + " is " + e.name + ", " + std::to_string(e.data.size()) + " bytes";
    }
    if (const Value* w = member(kase, "write"); w && w->type == Value::Bool && w->b) {
        const Value& bytes = *expect.get("bytes");
        const std::vector<uint8_t> written = zip::write(entries);
        std::vector<uint8_t> theirs;
        readFile(dir / fs::u8path(str(bytes, "file")), theirs);
        if ((double)written.size() != num(bytes, "size") || sha(written) != str(bytes, "sha256") || written != theirs)
            return "written as " + std::to_string(written.size()) + " bytes, " + sha(written);
    }
    return "";
}

// An exploded patch's files as its entries, by their paths under the folder; false when it is no patch's folder.
bool folderEntries(const fs::path& dir, std::vector<zip::Entry>& out) {
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        zip::Entry e;
        e.name = it->path().lexically_relative(dir).generic_u8string();
        if (!readFile(it->path(), e.data)) return false;
        names.push_back(e.name);
        out.push_back(std::move(e));
    }
    return synp::isPatchFolder(dir.filename().u8string(), names);
}

std::string synpCase(const Value& kase, const Value& expect) {
    synp::Patch p;
    std::string err;
    bool read;
    if (kase.get("folder")) {
        std::vector<zip::Entry> entries;
        if (!folderEntries(root / "conformance" / "synp" / fs::u8path(str(kase, "folder")), entries)) return "no patch folder " + str(kase, "folder");
        read = synp::fromEntries(std::move(entries), p, err);
    } else {
        std::vector<uint8_t> file;
        if (!readFile(root / "conformance" / "synp" / fs::u8path(str(kase, "file")), file)) return "no file " + str(kase, "file");
        read = synp::read(file, p, err);
    }
    if (refused(expect)) return read ? "read, where it is refused" : "";
    if (!read) return "refused: " + err;
    if (!same(p.meta, *expect.get("meta"))) return "meta read as " + text(p.meta);
    if ((double)p.problems.size() != num(expect, "problems")) return std::to_string(p.problems.size()) + " problems";
    std::vector<const zip::Entry*> entries;
    for (auto& e : p.entries)
        if (e.name != synp::kMeta) entries.push_back(&e);
    std::sort(entries.begin(), entries.end(), [](const zip::Entry* a, const zip::Entry* b) { return json::compareUtf16(a->name, b->name) < 0; });
    const std::vector<Value>& want = expect.get("entries")->items;
    if (entries.size() != want.size()) return std::to_string(entries.size()) + " entries";
    for (size_t k = 0; k < entries.size(); ++k)
        if (entries[k]->name != str(want[k], "name") || (double)entries[k]->data.size() != num(want[k], "size") ||
            sha(entries[k]->data) != str(want[k], "sha256"))
            return "entry " + std::to_string(k) + " is " + entries[k]->name;
    Value loads = Value::array();
    for (auto& load : synp::loads(p)) {
        Value one = Value::object(), files = Value::array();
        for (auto& payload : load.files) files.items.push_back(Value::string(payload.file));
        one.set("type", Value::string(load.type));
        one.set("files", std::move(files));
        loads.items.push_back(std::move(one));
    }
    if (!same(loads, *expect.get("loads"))) return "loads " + text(loads);
    // Stored, the bytes are the vectors' to the byte; deflated, this writer's own bytes, which must read back as the
    // same content.
    const std::vector<uint8_t> stored = synp::writeStored(p), deflated = synp::write(p);
    const Value& rewritten = *expect.get("rewritten");
    const Value& pinned = *rewritten.get("stored");
    if ((double)stored.size() != num(pinned, "size") || sha(stored) != str(pinned, "sha256"))
        return "rewritten stored as " + std::to_string(stored.size()) + " bytes, " + sha(stored);
    const std::string content = synp::contentOf(p);
    if (content != str(rewritten, "content")) return "content " + content;
    std::string again;
    if (!synp::fileContent(deflated, again) || again != content) return "written deflated, it reads back as content " + again;
    if (deflated.size() > stored.size()) return "deflated it is " + std::to_string(deflated.size()) + " bytes, more than stored";
    if (!synp::holds(stored, p) || !synp::holds(deflated, p)) return "a written patch does not hold its own content";
    return "";
}

#ifdef FSVR_SYNP_CATALOG

std::vector<std::string> strings(const Value& v, const char* key) {
    const Value* m = v.get(key);
    return m ? m->stringList() : std::vector<std::string>{};
}

int whole(const Value& v, const char* key) {
    const Value* m = v.get(key);
    return m && m->type == Value::Number ? (int)m->n : -1;
}

// A pack as an index gives it (packs.json), as the catalog's rows: a file's section is its first item's.
fsvr::CatalogPack packOf(const Value& v) {
    fsvr::CatalogPack p;
    p.slug = str(v, "slug");
    p.uid = str(v, "uid");
    p.root = str(v, "root");
    p.path = str(v, "path");
    p.title = str(v, "title");
    p.vendor = str(v, "vendor");
    p.owner = str(v, "owner");
    p.status = str(v, "status");
    p.image = str(v, "image");
    p.category = strings(v, "category");
    p.flags = strings(v, "flags");
    const Value* w = v.get("writable");
    p.writable = w && w->type == Value::Bool && w->b;
    p.stamp = str(v, "stamp");
    const Value* info = v.get("info");
    p.json = info ? text(*info) : "null";
    for (const Value& f : v.get("files")->items) {
        const Value* size = f.get("size");
        p.files.push_back({str(f, "path"), "", str(f, "format"), size && size->type == Value::Number ? (int64_t)size->n : -1, str(f, "hash"), str(f, "content")});
    }
    std::vector<bool> placed(p.files.size(), false);
    for (const Value& it : v.get("items")->items) {
        fsvr::CatalogRow r;
        r.key = str(it, "key");
        r.file = whole(it, "file");
        r.entry = whole(it, "entry");
        r.parent = whole(it, "parent");
        r.name = str(it, "name");
        r.kind = str(it, "kind");
        r.synth = str(it, "synth");
        r.category = strings(it, "category");
        r.categoryNative = str(it, "categoryNative");
        r.creators = strings(it, "creators");
        r.tags = strings(it, "tags");
        r.generated = strings(it, "generated");
        r.group = str(it, "group");
        r.variant = str(it, "variant");
        const Value* primary = it.get("primary");
        r.primary = primary && primary->type == Value::Bool && primary->b;
        r.program = whole(it, "program");
        r.flags = std::max(0, whole(it, "flags"));
        const Value* preview = it.get("preview");
        r.preview = preview && preview->type == Value::Bool && preview->b;
        if (r.file >= 0 && (size_t)r.file < p.files.size() && !placed[(size_t)r.file]) {
            p.files[(size_t)r.file].section = str(it, "section");
            placed[(size_t)r.file] = true;
        }
        p.items.push_back(std::move(r));
    }
    return p;
}

Value cell(sqlite3_stmt* s, int col) {
    switch (sqlite3_column_type(s, col)) {
    case SQLITE_INTEGER: return Value::number((double)sqlite3_column_int64(s, col));
    case SQLITE_FLOAT: return Value::number(sqlite3_column_double(s, col));
    case SQLITE_TEXT: return Value::string(std::string((const char*)sqlite3_column_text(s, col), (size_t)sqlite3_column_bytes(s, col)));
    default: return Value();
    }
}

// The catalog of packs.json against tables.json, a case per table. The queries (queries.json) wait for a query API.
void catalogArea() {
    Count c{"catalog"};
    const fs::path dir = root / "conformance" / "catalog";
    std::vector<uint8_t> raw;
    Value packs, tables;
    if (!readFile(dir / "packs.json", raw) || !json::parse(raw, packs) || !readFile(dir / "tables.json", raw) || !json::parse(raw, tables)) {
        fail("catalog", "packs.json", "cannot be read");
        counts.push_back(c);
        return;
    }
    fsvr::CatalogData data;
    data.builder = "conformance";
    for (const Value& p : packs.get("packs")->items) data.packs.push_back(packOf(p));
    const fs::path file = fs::temp_directory_path() / ("synp_conformance_" + std::to_string(std::hash<std::string>()(root.u8string())) + ".sqlite");
    std::string err;
    if (!fsvr::writeCatalog(file.u8string(), data, err)) {
        fail("catalog", "build", err);
        counts.push_back(c);
        return;
    }
    sqlite3* db = nullptr;
    sqlite3_open_v2(file.u8string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr);
    for (auto& t : tables.members) {
        if (t.second.type != Value::Object) continue;   // "about"
        ++c.run;
        const std::string& table = t.first;
        std::vector<std::string> cols = t.second.get("columns")->stringList();
        std::string list;
        for (auto& col : cols) list += (list.empty() ? "" : ", ") + col;
        const std::string order = table == "meta" ? "key" : table == "tags" ? "item, source, key, value" : table == "links" ? "item, rel, target" : "id";
        const std::string sql = "SELECT " + (cols.empty() ? std::string("*") : list) + " FROM " + table + " ORDER BY " + order;
        sqlite3_stmt* s = nullptr;
        Value rows = Value::array();
        if (sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) != SQLITE_OK) {
            fail("catalog", table, sqlite3_errmsg(db));
            continue;
        }
        while (sqlite3_step(s) == SQLITE_ROW) {
            Value row = Value::array();
            for (int k = 0; k < (int)cols.size(); ++k) row.items.push_back(cell(s, k));
            rows.items.push_back(std::move(row));
        }
        sqlite3_finalize(s);
        const Value& want = *t.second.get("rows");
        if (same(rows, want)) {
            ++c.passed;
            continue;
        }
        std::string why = std::to_string(rows.items.size()) + " rows, " + std::to_string(want.items.size()) + " expected";
        for (size_t k = 0; k < std::min(rows.items.size(), want.items.size()); ++k)
            if (!same(rows.items[k], want.items[k])) {
                why += "; row " + std::to_string(k) + " is " + text(rows.items[k]) + ", expected " + text(want.items[k]);
                break;
            }
        fail("catalog", table, why);
    }
    sqlite3_close(db);
    std::error_code ec;
    fs::remove(file, ec);
    std::vector<uint8_t> q;
    Value queries;
    if (readFile(dir / "queries.json", q) && json::parse(q, queries) && queries.get("cases"))
        std::printf("catalog: the %zu query cases are not run; FSVR has no query API yet\n", queries.get("cases")->items.size());
    counts.push_back(c);
}

#endif

} // namespace

int main(int argc, char** argv) {
    root = fs::u8path(argc > 1 ? argv[1] : "synp");
    stampCheck();
    area("json", jsonCase);
    area("tags", tagCase);
    area("meta", metaCase);
    area("keys", keyCase);
    area("zip", zipCase);
    area("synp", synpCase);
#ifdef FSVR_SYNP_CATALOG
    catalogArea();
#else
    std::printf("catalog: not built in (the plug-in's build runs it)\n");
#endif
    int run = 0, passed = 0;
    std::string line;
    for (auto& c : counts) {
        run += c.run;
        passed += c.passed;
        line += (line.empty() ? "" : ", ") + c.area + " " + std::to_string(c.passed) + "/" + std::to_string(c.run);
    }
    std::printf("synp_conformance: %d of %d pass (%s)\n", passed, run, line.c_str());
    return fails ? 1 : 0;
}
