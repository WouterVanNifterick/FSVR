#include "library_catalog.h"
#include "synp/json.h"
#include "synp/synp.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <filesystem>
#include <set>
#include <string>
#include <vector>

namespace fsvr {

namespace fs = std::filesystem;
using synp::json::Value;

namespace {

using Row = synp::CatalogItem;
using FileRow = synp::CatalogFile;
using Pack = synp::CatalogPack;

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

// A file's size; an exploded patch's, the sum of its entries' (its files but the hidden ones, as it is read).
int64_t sizeOf(const std::string& path) {
    std::error_code ec;
    const fs::path p = fs::u8path(path);
    if (fs::is_directory(p, ec)) {
        int64_t sum = 0;
        for (fs::recursive_directory_iterator it(p, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename().u8string()[0] == '.') {
                if (it->is_directory(ec)) it.disable_recursion_pending();
                continue;
            }
            if (it->is_regular_file(ec)) sum += (int64_t)it->file_size(ec);
        }
        return ec ? -1 : sum;
    }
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
    row.generated = synp::generatedTags(f.meta);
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
        // The part of the performance's sound it plays (catalog schema 3), which makes the patch one sound; still its
        // program too, as synp's library gives one.
        if (c.part > 0) e.part = e.program = c.part;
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
    addBank(p, b, {b.name, "", "syx", -1, "", ""}, nullptr);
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
    if (manifest) p.json = synp::json::stringify(*manifest, 0);
    for (int k : lib.under(top)) {
        const Bank& b = lib.banks[(size_t)k];
        const std::string section = under(b.path, t.path);
        for (auto& f : b.files) {
            const Library::FileRead r = lib.fileRead(f.path);
            if (!r.file || !r.bank || r.bank->empty()) continue;
            const std::string format = formatOf(f.path);   // an exploded patch's is its folder's, synp
            addPatchFile(p, r, {under(f.path, t.path), section, format, sizeOf(f.path), "", format == "synp" ? r.file->content : ""});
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
    addBank(p, b, {p.path, "", formatOf(b.path), sizeOf(b.path), "", ""}, read ? &bytes : nullptr);
    return p;
}

// The packs in the order a list shows them, their slugs made unique; every item carries its pack's flags.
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
        const int bits = flagBits(p.flags);
        for (auto& r : p.items) r.flags = bits;
    }
    packs.erase(std::remove_if(packs.begin(), packs.end(), [](const Pack& p) { return p.items.empty(); }), packs.end());
    return packs;
}

} // namespace

std::string catalogStamp(const CatalogSource& from) {
    std::string s = from.builder + "\n" + std::to_string(synp::kCatalogSchema) + "\n";
    auto sizes = [&](const Bank& b) {
        s += b.name + "|" + std::to_string(b.perfs.size()) + "|" + std::to_string(b.voices.size()) + "|" + std::to_string(b.fseqs.size()) + "\n";
    };
    if (from.factory) sizes(*from.factory);
    if (from.lib) {
        for (auto& b : from.lib->banks)
            if (b.path.empty()) sizes(b);
        s += from.lib->stamp();
    }
    return synp::sha256((const uint8_t*)s.data(), s.size()).substr(0, 16);
}

synp::CatalogData catalogData(const CatalogSource& from) {
    return {from.builder, catalogStamp(from), packsOf(from)};
}

bool writeCatalog(const std::string& path, const CatalogSource& from, std::string& err) {
    return synp::writeCatalog(path, catalogData(from), err);
}

} // namespace fsvr
