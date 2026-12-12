#include "library.h"
#include "core/core.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <set>
#ifdef _WIN32
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <shlobj.h>
#endif

namespace fs = std::filesystem;

namespace fsvr {

const char* const kCategories[23] = {"--", "Piano", "Chromatic", "Organ", "Guitar", "Bass", "Strings", "Ensemble", "Brass", "Reed",
                                     "Pipe", "Synth Lead", "Synth Pad", "Synth FX", "Ethnic", "Percussive", "Sound FX", "Drums",
                                     "Synth Comp", "Vocal", "Combination", "Material Wave", "Sequence"};

std::vector<uint8_t> bulk(int ah, int am, int al, const uint8_t* data, size_t size) {
    std::vector<uint8_t> m = {0xF0, 0x43, 0x00, 0x5E, (uint8_t)(size >> 7 & 0x7F), (uint8_t)(size & 0x7F), (uint8_t)ah, (uint8_t)am, (uint8_t)al};
    m.insert(m.end(), data, data + size);
    int sum = 0;
    for (size_t i = 4; i < m.size(); ++i) sum += m[i];
    m.push_back((uint8_t)(-sum & 0x7F));
    m.push_back(0xF7);
    return m;
}

std::vector<uint8_t> readdress(const std::vector<uint8_t>& syx, int ah, int am, int al) {
    if (syx.size() < 12 || syx[3] != 0x5E) return syx;
    return bulk(ah, am, al, syx.data() + 9, syx.size() - 11);
}

int nameLength(const Item& it) { return it.address >= 0x60 ? 8 : it.address >= 0x40 || !it.address ? 10 : 12; }

// The checksum of the last message in syx: a native bulk's over its byte count, address and data, a DX
// VCED's over its 155 data bytes.
static void resum(std::vector<uint8_t>& syx) {
    size_t f = syx.size();
    while (f > 0 && syx[f - 1] != 0xF0) --f;   // just past the last F0: a DX voice's VCED follows its ACED
    if (f == 0 || syx.size() < f + 5) return;
    const size_t start = f - 1 + (syx[f + 2] == 0x5E ? 4 : 6), cs = syx.size() - 2;
    int sum = 0;
    for (size_t i = start; i < cs; ++i) sum += syx[i];
    syx[cs] = (uint8_t)(-sum & 0x7F);
}

std::vector<uint8_t> renamed(const Item& it, const std::string& name) {
    if (it.slot >= 0) return vmemRenamed(it, name);
    std::vector<uint8_t> s = it.syx;
    const int n = nameLength(it);
    size_t at = 9;
    if (!it.address) {   // a DX voice: VCED bytes 145..154, after the ACED
        at = s.size();
        while (at > 0 && s[at - 1] != 0xF0) --at;
        at += 5 + 145;
    }
    if (at + (size_t)n + 2 > s.size()) return s;
    for (int k = 0; k < n; ++k) {
        const char c = k < (int)name.size() ? name[(size_t)k] : ' ';
        s[at + (size_t)k] = (uint8_t)(c >= 32 && c < 127 ? c : ' ');
    }
    resum(s);
    return s;
}

std::vector<uint8_t> recategorized(const Item& it, int category) {
    std::vector<uint8_t> s = it.syx;
    const size_t at = it.address == 0x10 || it.address == 0x11 ? 9 + 14 : it.address >= 0x40 && it.address <= 0x51 ? 9 + 0x0E : 0;
    if (!at || at + 2 > s.size()) return s;
    s[at] = (uint8_t)std::clamp(category, 0, 22);
    resum(s);
    return s;
}

bool readFile(const std::string& utf8Path, std::vector<uint8_t>& out) {
    std::ifstream f(fs::u8path(utf8Path), std::ios::binary);
    if (!f) return false;
    out.assign(std::istreambuf_iterator<char>(f), {});
    return true;
}

bool writeFile(const std::string& utf8Path, const std::vector<uint8_t>& bytes) {
    std::error_code ec;
    fs::create_directories(fs::u8path(utf8Path).parent_path(), ec);
    std::ofstream f(fs::u8path(utf8Path), std::ios::binary | std::ios::trunc);
    f.write((const char*)bytes.data(), (std::streamsize)bytes.size());
    return (bool)f;
}

static std::string lower(std::string s) {
    for (char& c : s) c = (char)std::tolower((unsigned char)c);
    return s;
}

// A name as a file's or a folder's: nothing a file system refuses, no space or dot at its end.
static std::string safeName(std::string s) {
    for (char& c : s)
        if (std::strchr("<>:\"/\\|?*", c) || (unsigned char)c < 32) c = '_';
    while (!s.empty() && (s.back() == ' ' || s.back() == '.')) s.pop_back();
    return s.substr(std::min(s.find_first_not_of(' '), s.size()));
}

// Written beside the file and moved over it, so a reader never finds half a file.
static bool writeWhole(const std::string& utf8Path, const std::vector<uint8_t>& bytes) {
    const std::string tmp = utf8Path + ".tmp";
    if (!writeFile(tmp, bytes)) return false;
    std::error_code ec;
    fs::rename(fs::u8path(tmp), fs::u8path(utf8Path), ec);
    if (ec) fs::remove(fs::u8path(tmp), ec);
    return !ec;
}

// A file or a folder into the library's Deleted folder, under a name nothing there has.
static bool discard(const std::string& dir, const fs::path& from, std::string& err) {
    const fs::path bin = fs::u8path(dir) / "Deleted";
    std::error_code ec;
    fs::create_directories(bin, ec);
    fs::path to = bin / from.filename();
    for (int k = 2; fs::exists(to, ec); ++k) to = bin / fs::u8path(from.stem().u8string() + " " + std::to_string(k) + from.extension().u8string());
    fs::rename(from, to, ec);
    if (ec) err = "Cannot move " + from.u8string() + ": " + ec.message();
    return !ec;
}

// ---- a bank as patch files ---------------------------------------------------------------------------

constexpr const char* kBankInfo = "bank.json";   // the proof of concept's manifest, read as a pack.json

// A patch file's extension, and an exploded patch's folder's: .synp.
static bool patchExt(const std::string& ext) { return ext == kPatchExt; }
// A pack zipped: .synpack, and the FS1x editor's .fs1xpack.
static bool packExt(const std::string& ext) { return ext == ".synpack" || ext == ".fs1xpack"; }

// The pack file a pack file's bank or patch is, or is in: its path up to the file's name; in, the rest (the path in
// the pack, '/' between its folders, as readPack joins them). Empty for a path in no pack file.
static std::string packFileOf(const std::string& path, std::string* in = nullptr) {
    for (size_t at = 0; at <= path.size();) {
        const size_t e = std::min(path.find_first_of("/\\", at), path.size());
        std::string ext = fs::u8path(path.substr(0, e)).extension().u8string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return (char)std::tolower(c); });
        if (e > 0 && packExt(ext)) {
            if (in) *in = e < path.size() ? path.substr(e + 1) : std::string();
            return path.substr(0, e);
        }
        at = e + 1;
    }
    return {};
}

std::string itemKey(const Item& it) {
    if (it.key.empty()) it.key = !it.uid.empty() && it.entry >= -1 ? synp::uidKey(it.uid, it.entry) : synp::hashKey(it.syx);
    return it.key;
}

// A folder named <name>.synp holding meta.json or patch.syx: one patch, its entries files ("exploded"), as the FS1x
// editor's repository keeps its packs so that a diff shows their JSON. Without either it is a folder like any other.
static bool explodedPatch(const fs::directory_entry& e) {
    std::error_code ec;
    if (!e.is_directory(ec)) return false;
    std::vector<std::string> names;
    for (const char* name : {synp::kMeta, synp::kSysex})
        if (fs::is_regular_file(e.path() / name, ec)) names.push_back(name);
    return synp::isPatchFolder(e.path().filename().u8string(), names);
}

// Its files' paths, sizes and times, which change when any of them does.
static std::string folderStamp(const fs::path& d) {
    std::vector<std::string> lines;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec))
        if (it->is_regular_file(ec))
            lines.push_back(it->path().u8string() + "|" + std::to_string(it->file_size(ec)) + "|" + std::to_string((long long)it->last_write_time(ec).time_since_epoch().count()));
    std::sort(lines.begin(), lines.end());
    std::string s;
    for (auto& l : lines) s += l + ";";
    return s;
}

// An exploded patch's files as its entries, by their paths under it, the hidden ones passed over; false past a
// zip's limits, so a folder past them is not read through.
static bool folderEntries(const fs::path& d, std::vector<synp::zip::Entry>& entries) {
    std::error_code ec;
    size_t bytes = 0;
    for (fs::recursive_directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) {
        if (it->path().filename().u8string()[0] == '.') {
            if (it->is_directory(ec)) it.disable_recursion_pending();
            continue;
        }
        if (!it->is_regular_file(ec)) continue;
        if (entries.size() >= synp::kMostFiles || (bytes += (size_t)it->file_size(ec)) > synp::kMostBytes) return false;
        synp::zip::Entry e;
        e.name = it->path().lexically_relative(d).generic_u8string();
        if (!readFile(it->path().u8string(), e.data)) return false;
        entries.push_back(std::move(e));
    }
    return true;
}

// A patch from the entries of an exploded patch, with their content hash.
static bool patchOfEntries(std::vector<synp::zip::Entry> entries, PatchFile& out) {
    const std::string content = synp::content(entries);
    synp::Patch p;
    std::string err;
    if (!synp::fromEntries(std::move(entries), p, err) || !patchFileOf(std::move(p), out)) return false;
    out.content = content;
    return true;
}

static bool readPatchFolder(const fs::path& d, PatchFile& out) {
    std::vector<synp::zip::Entry> entries;
    return folderEntries(d, entries) && patchOfEntries(std::move(entries), out);
}

// Whether the patch file, or the exploded patch's folder, at path holds the patch's content already: a save of it
// there would change nothing, so none is written.
static bool unchanged(const std::string& path, const synp::Patch& p) {
    std::error_code ec;
    if (fs::is_directory(fs::u8path(path), ec)) {
        std::vector<synp::zip::Entry> entries;
        return folderEntries(fs::u8path(path), entries) && synp::content(entries) == synp::contentOf(p);
    }
    std::vector<uint8_t> was;
    return readFile(path, was) && synp::holds(was, p);
}

// A pack's manifest: pack.json, else a collection.json, else the proof of concept's bank.json.
static bool readManifest(const fs::path& folder, synp::json::Value& pack) {
    for (const char* name : {synp::kPackManifest, "collection.json", kBankInfo}) {
        std::vector<uint8_t> bytes;
        std::vector<std::string> problems;
        std::string err;
        if (readFile((folder / name).u8string(), bytes) && synp::parsePack(bytes, pack, problems, err)) return true;
    }
    return false;
}

// Where a performance names a part's voice and its Fseq (Data List: the common block, then four parts).
constexpr int kParts = 192, kPartSize = 52, kPartBank = 1, kPartProgram = 2, kIntBank = 1;
constexpr int kFseqPart = 0x15, kFseqBank = 0x16, kFseqNumber = 0x17;

struct Library::Patch {
    std::string kind, name;
    int category = 0;
    char prefix = 0;                 // in a numbered bank's file names: V a voice on its own, F an Fseq
    std::vector<uint8_t> syx;
    std::vector<std::string> tags;
};

// A bank's internal memory item by its number, as the plug-in finds it when the bank plays: the bulk dumped
// from that number, else the n-th.
static int internalIndex(const std::vector<Item>& items, int n) {
    for (size_t k = 0; k < items.size(); ++k)
        if (items[k].number == n) return (int)k;
    return n >= 0 && n < (int)items.size() ? n : -1;
}

static int partVoiceOf(const Bank& b, const Item& perf, int part) {
    const uint8_t* q = perf.data() + kParts + kPartSize * part;
    return perf.partVoice[part] >= 0 ? perf.partVoice[part] : q[kPartBank] == kIntBank ? internalIndex(b.voices, q[kPartProgram]) : -1;
}

static bool namesIntFseq(const Item& perf) { return (perf.data()[kFseqPart] & 7) != 0 && !(perf.data()[kFseqBank] & 1); }

static int fseqOf(const Bank& b, const Item& perf) {
    return perf.fseq >= 0 ? perf.fseq : namesIntFseq(perf) ? internalIndex(b.fseqs, perf.data()[kFseqNumber]) : -1;
}

// A bank as patches that each load alone. A performance takes its parts' voices and its Fseq along, sent to
// the parts and the Fseq it plays them on, so the reader binds them again (format_fs1r.cpp, format_vced.cpp).
// A DX voice's own performance is not kept: the reader makes it again from the voice. What no performance
// plays is a patch of its own.
static std::vector<Library::Patch> patchesOf(const Bank& b);

Library::Library() {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)   // read once
#endif
    const char* format = std::getenv("FSVR_LIBRARY_FORMAT");
    patchFiles = !(format && std::string(format) == "syx");
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)
#endif
    const char* env = std::getenv("FSVR_LIBRARY");
    if (env && *env) {
        dir = env;
        return;
    }
    fs::path docs;
#ifdef _WIN32
    PWSTR p = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p))) docs = p;
    CoTaskMemFree(p);
#else
    const char* home = std::getenv("HOME");
    docs = fs::path(home ? home : ".") / "Documents";
#endif
    dir = (docs / "FSVR" / "Library").u8string();
}

// A folder the system will not let the app read lists as empty, and the banks just vanish. macOS does that to
// ~/Documents for an app it has no grant for, and a new version of an unsigned app is a new app to it.
static std::string unreadable(const std::string& what, const std::error_code& ec) {
    std::string s = "Cannot read " + what + ": " + ec.message();
#ifdef __APPLE__
    if (ec == std::errc::operation_not_permitted)
        s += ". Allow FSVR under System Settings, Privacy & Security, Files & Folders";
#endif
    return s;
}

// The library's folder is walked in name order: a .syx or .fs1 in it is a bank (an .fs1 is a performance and its
// four voices), and so is every folder that holds patch files or a folder that does, down a few levels. Deleted
// is where banks go, and a name that starts with a dot is the system's.
bool Library::rescan(bool force) {
    constexpr int kDeepest = 6;
    struct Node { fs::path path; bool folder; int depth; std::vector<fs::path> files; };
    std::vector<Node> nodes;
    std::map<std::string, std::string> stamps;   // each file's size and time
    std::string stamp;
    error.clear();
    auto key = [](const fs::directory_entry& e) {
        std::error_code ec;
        return lower((e.is_directory(ec) && !explodedPatch(e) ? e.path().filename() : e.path().stem()).u8string());
    };
    std::function<bool(const fs::path&, int)> walk = [&](const fs::path& d, int depth) {
        std::error_code ec;
        std::vector<fs::directory_entry> entries;
        for (fs::directory_iterator it(d, ec), end; !ec && it != end; it.increment(ec)) entries.push_back(*it);
        if (ec && depth == 0 && ec != std::errc::no_such_file_or_directory) error = unreadable(dir, ec);   // no folder yet is an empty library
        std::sort(entries.begin(), entries.end(), [&](const fs::directory_entry& a, const fs::directory_entry& b) { return key(a) < key(b); });
        const size_t self = nodes.size();
        if (depth > 0) nodes.push_back({d, true, depth - 1, {}});
        if (depth == 1)   // a pack: its manifest is read with it
            for (const char* name : {synp::kPackManifest, "collection.json", kBankInfo})
                if (fs::directory_entry m(d / name, ec); m.is_regular_file(ec))
                    stamp += m.path().u8string() + "|" + std::to_string(m.file_size(ec)) + "|" + std::to_string((long long)m.last_write_time(ec).time_since_epoch().count()) + "\n";
        bool any = false;
        for (auto& e : entries) {
            const std::string name = e.path().filename().u8string();
            const bool exploded = depth > 0 && explodedPatch(e);
            if (e.is_directory(ec) && !exploded) {
                if (name[0] != '.' && !(depth == 0 && name == "Deleted") && depth < kDeepest) any |= walk(e.path(), depth + 1);
                continue;
            }
            const std::string ext = lower(e.path().extension().u8string());
            if (!exploded && (!e.is_regular_file(ec) || (depth == 0 ? ext != ".syx" && ext != ".fs1" && !packExt(ext) : !patchExt(ext)))) continue;
            if (depth == 0) nodes.push_back({e.path(), false, 0, {}});
            else nodes[self].files.push_back(e.path());
            const std::string path = e.path().u8string();
            stamps[path] = exploded ? folderStamp(e.path()) : std::to_string(e.file_size(ec)) + "|" + std::to_string((long long)e.last_write_time(ec).time_since_epoch().count());
            stamp += path + "|" + stamps[path] + "\n";
            any = true;
        }
        if (depth > 0 && !any) nodes.pop_back();   // an empty folder is no bank
        return any;
    };
    walk(fs::u8path(dir), 0);
    if (!force && stamp == stamp_) return false;
    stamp_ = stamp;
    banks = builtin;
    packs.clear();
    others.clear();
    for (auto& r : read_) r.second.seen = false;
    for (auto& node : nodes) {
        if (!node.folder && packExt(lower(node.path.extension().u8string()))) {
            readPack(node.path.u8string(), stamps[node.path.u8string()]);
            continue;
        }
        if (!node.folder) {
            std::vector<uint8_t> bytes;
            if (!readFile(node.path.u8string(), bytes)) {
                if (error.empty()) error = "Cannot read " + node.path.u8string();
                continue;
            }
            Bank b = readPatches(bytes, node.path.stem().u8string());
            if (b.empty()) continue;
            b.path = node.path.u8string();
            banks.push_back(std::move(b));
            continue;
        }
        Bank b;
        b.name = node.path.filename().u8string();
        b.path = node.path.u8string();
        b.folder = true;
        b.depth = node.depth;
        if (synp::json::Value pack; node.depth == 0 && readManifest(node.path, pack)) packs[b.path] = std::move(pack);
        size_t end = 0;
        for (auto& f : node.files) {
            const std::string path = f.u8string();
            std::error_code ec;
            const bool exploded = fs::is_directory(f, ec);
            readInto(b, end, path, stamps[path], [&](PatchFile& out) {
                if (exploded) return readPatchFolder(f, out);
                std::vector<uint8_t> bytes;
                return readFile(path, bytes) && readPatchFile(bytes, out);
            });
        }
        banks.push_back(std::move(b));
    }
    // A folder of nothing but another synth's patches, and no bank under it, is no bank: its count stays in others.
    auto othersUnder = [&](const std::string& path) {
        for (auto& o : others)
            if (o.first == path || (o.first.size() > path.size() && o.first.compare(0, path.size(), path) == 0 && (o.first[path.size()] == '/' || o.first[path.size()] == '\\')))
                return true;
        return false;
    };
    for (size_t k = banks.size(); k-- > 0;) {
        const Bank& b = banks[k];
        const bool parent = k + 1 < banks.size() && banks[k + 1].depth > b.depth && banks[k + 1].folder;
        if (b.folder && b.files.empty() && b.depth > 0 && !parent && othersUnder(b.path)) banks.erase(banks.begin() + (long)k);
    }
    // A pack file's banks, read only unless synp's library says they may change, after the built-in ones and ahead of
    // the folders and .syx files, wherever the file sorts among them: the read-only banks lead, as bank.list shows them
    // and Save leaves them out. A pack file that may change stays where it sorts among the user's banks.
    markPacks();
    std::stable_partition(banks.begin() + (long)builtin.size(), banks.end(), [](const Bank& b) { return b.readonly(); });
    for (auto it = read_.begin(); it != read_.end();) it = it->second.seen ? std::next(it) : read_.erase(it);
    perfs.clear();
    voices.clear();
    fseqs.clear();
    const int nb = readOnlyBanks();
    for (int j = 0; j < (int)banks.size(); ++j) {
        const int k = (j + nb) % (int)banks.size();   // the folder's banks, then the built-in ones and the pack files'
        for (int i = 0; i < (int)banks[(size_t)k].perfs.size(); ++i) perfs.push_back({k, i});
        for (int i = 0; i < (int)banks[(size_t)k].voices.size(); ++i) voices.push_back({k, i});
        for (int i = 0; i < (int)banks[(size_t)k].fseqs.size(); ++i) fseqs.push_back({k, i});
    }
    return true;
}

void Library::readInto(Bank& b, size_t& end, const std::string& path, const std::string& stamp, const std::function<bool(PatchFile&)>& load) {
    Read& r = read_[path];
    r.seen = true;
    if (r.stamp != stamp) {
        r = Read{};
        r.stamp = stamp;
        r.seen = true;
        if (!load(r.file)) {
            r.other = r.file.noSysex;   // another synth's patch: not FSVR's to list, and nothing wrong with it
            if (!r.other && error.empty()) error = "Cannot read " + path;
        } else {
            r.bank = readPatches(r.file.syx, "");
            r.stream = r.bank.rewrapped.empty() ? std::move(r.file.syx) : r.bank.rewrapped;
            r.file.syx.clear();
            // What the file says is about its patch: a performance's file says nothing of the voices and the Fseq in it.
            const auto meta = std::make_shared<const Meta>(r.file.meta);
            const bool performance = !r.bank.perfs.empty() && !r.bank.perfs[0].ofVoice;
            for (auto* list : {&r.bank.perfs, &r.bank.voices, &r.bank.fseqs})
                if (!performance || list == &r.bank.perfs)
                    for (Item& it : *list) it.meta = meta;
            // Each item's place in the file's contents (patchfile.h), what its key counts by, or the patch itself.
            // A voice's own performance, made on every read, is its voice's.
            const std::vector<Content> contents = contentsOf(r.bank);
            for (size_t n = 0; n < contents.size(); ++n)
                if (contents[n].item) const_cast<Item*>(contents[n].item)->entry = (int)n;
            if (const Item* patch = patchItem(r.bank)) const_cast<Item*>(patch)->entry = -1;
            for (Item& it : r.bank.perfs)
                if (it.ofVoice) it.entry = it.partVoice[0] >= 0 && it.partVoice[0] < (int)r.bank.voices.size() ? r.bank.voices[(size_t)it.partVoice[0]].entry : -2;
            for (auto* list : {&r.bank.perfs, &r.bank.voices, &r.bank.fseqs})
                for (Item& it : *list) it.uid = r.file.meta.uid;
        }
    }
    if (r.other) ++others[b.path];
    if (r.bank.empty()) return;
    const int file = (int)b.files.size(), voices = (int)b.voices.size(), fseqs = (int)b.fseqs.size();
    auto placed = [&](Item it) {
        it.at += end;
        it.file = file;
        return it;
    };
    for (auto& it : r.bank.voices) b.voices.push_back(placed(it));
    for (auto& it : r.bank.fseqs) b.fseqs.push_back(placed(it));
    for (auto& perf : r.bank.perfs) {
        Item it = placed(perf);
        for (int& v : it.partVoice)
            if (v >= 0) v += voices;
        if (it.fseq >= 0) it.fseq += fseqs;
        b.perfs.push_back(std::move(it));
    }
    b.files.push_back({path, end, r.stream.size()});
    end += r.stream.size();
}

// A .synpack: the pack's folder zipped, every patch a .synp in it. Its top is a bank named after the pack, and
// each folder in it a bank under it, as a pack's folder in the library is; all of them read only.
void Library::readPack(const std::string& path, const std::string& stamp) {
    std::vector<uint8_t> bytes;
    std::vector<synp::zip::Entry> entries;
    if (!readFile(path, bytes) || !synp::zip::read(bytes, entries)) {
        if (error.empty()) error = "Cannot read " + path;
        return;
    }
    auto split = [](const std::string& name) {
        std::vector<std::string> parts;
        for (size_t a = 0; a <= name.size();) {
            const size_t e = std::min(name.find('/', a), name.size());
            parts.push_back(name.substr(a, e - a));
            a = e + 1;
        }
        return parts;
    };
    // A pack zipped with its folder around it: that folder's name before every entry goes.
    std::string top;
    for (auto& e : entries) {
        const size_t slash = e.name.find('/');
        const std::string first = slash == std::string::npos ? "" : e.name.substr(0, slash + 1);
        if (&e == &entries[0]) top = first;
        else if (first != top) top.clear();
    }
    if (!top.empty())
        for (auto& e : entries) e.name.erase(0, top.size());
    synp::json::Value pack;
    for (const char* name : {synp::kPackManifest, "collection.json"}) {
        const auto m = std::find_if(entries.begin(), entries.end(), [&](const synp::zip::Entry& e) { return e.name == name; });
        std::vector<std::string> problems;
        std::string err;
        if (m != entries.end() && synp::parsePack(m->data, pack, problems, err)) {
            packs[path] = pack;
            break;
        }
    }
    const synp::json::Value* title = pack.get("title");
    // Its patches: each .synp in it, and each folder named <name>.synp holding meta.json or patch.syx, whose files
    // are the patch's entries. A .synp folder holding neither is a section like any other folder.
    std::set<std::string> patchFolders;
    for (auto& e : entries) {
        const size_t slash = e.name.rfind('/');
        if (slash == std::string::npos) continue;
        const std::string folder = e.name.substr(0, slash), leaf = e.name.substr(slash + 1);
        if (synp::isPatchFolder(folder, {leaf})) patchFolders.insert(folder);
    }
    struct One { std::string name; const synp::zip::Entry* file = nullptr; std::vector<synp::zip::Entry> entries; };
    std::map<std::string, One> patches;   // by the patch's path in the pack
    for (auto& e : entries) {
        const std::vector<std::string> parts = split(e.name);
        std::string prefix;
        for (size_t k = 0; k < parts.size(); ++k) {
            prefix += (k ? "/" : "") + parts[k];
            const bool file = k + 1 == parts.size();
            if (file ? !patchExt(lower(fs::u8path(parts[k]).extension().u8string())) : !patchFolders.count(prefix)) continue;
            std::string at, rest;
            for (size_t j = 0; j < parts.size(); ++j) (j <= k ? at : rest) += (j && j != k + 1 ? "/" : "") + parts[j];
            One& p = patches[at];
            p.name = at;
            if (k + 1 == parts.size()) p.file = &e;
            else p.entries.push_back({rest, e.data});
            break;
        }
    }
    // The folders holding patches and the folders above them, by their names in lower case: depth first, as the walk goes.
    struct Folder { std::vector<std::string> parts; std::vector<const One*> patches; };
    std::map<std::vector<std::string>, Folder> folders;
    folders[{}];
    for (auto& one : patches) {
        std::vector<std::string> parts = split(one.first);
        parts.pop_back();
        std::vector<std::string> key;
        for (size_t k = 0; k < parts.size(); ++k) {
            key.push_back(lower(parts[k]));
            folders[key].parts.assign(parts.begin(), parts.begin() + (long)k + 1);
        }
        folders[key].patches.push_back(&one.second);
    }
    for (auto& f : folders) {
        Folder& folder = f.second;
        Bank b;
        b.name = !folder.parts.empty() ? folder.parts.back() : title && !title->str().empty() ? title->str() : fs::u8path(path).stem().u8string();
        b.path = path;
        for (auto& part : folder.parts) b.path += "/" + part;
        b.folder = b.packed = true;
        b.locked = true;   // until synp's library says it may change (markPacks)
        b.depth = (int)folder.parts.size();
        std::sort(folder.patches.begin(), folder.patches.end(), [](const One* x, const One* y) { return lower(x->name) < lower(y->name); });
        size_t end = 0;
        for (const One* p : folder.patches)
            readInto(b, end, path + "/" + p->name, stamp, [&](PatchFile& out) {
                return p->file ? readPatchFile(p->file->data, out) : patchOfEntries(p->entries, out);
            });
        banks.push_back(std::move(b));
    }
}

// A patch written where it was read: a zip, or an exploded patch's folder, an entry a file, where what it no
// longer holds goes. Where it holds the same content already, nothing is written.
bool Library::writePatch(const std::string& path, const PatchFile& f, std::string& err) {
    std::error_code ec;
    const fs::path at = fs::u8path(path);
    const synp::Patch patch = patchOf(f);
    if (unchanged(path, patch)) return true;
    if (!fs::is_directory(at, ec)) {
        if (writeWhole(path, synp::write(patch))) return true;
        err = "Cannot write " + path;
        return false;
    }
    const std::vector<synp::zip::Entry> entries = synp::entriesOf(patch);
    for (auto& e : entries) {
        const std::string file = (at / fs::u8path(e.name)).u8string();
        std::vector<uint8_t> was;
        if (readFile(file, was) && was == e.data) continue;
        if (!writeWhole(file, e.data)) { err = "Cannot write " + file; return false; }
    }
    for (auto& e : f.file.entries)
        if (std::none_of(entries.begin(), entries.end(), [&](const synp::zip::Entry& w) { return w.name == e.name; })) fs::remove(at / fs::u8path(e.name), ec);
    return true;
}

// A name no file or folder in the folder has yet (the library's own when none is given), with ext after it.
std::string Library::uniqueName(std::string stem, const std::string& in, const std::string& ext) const {
    stem = safeName(stem);
    if (stem.empty()) stem = "Bank";
    const fs::path folder = fs::u8path(in.empty() ? dir : in);
    std::error_code ec;
    std::string name = stem;
    for (int k = 2; fs::exists(folder / fs::u8path(name + ext), ec); ++k) name = stem + " " + std::to_string(k);
    return name;
}

Library::FileRead Library::fileRead(const std::string& path) const {
    const auto r = read_.find(path);
    if (r == read_.end()) return {};
    return {&r->second.file, &r->second.bank, &r->second.stream};
}

std::vector<int> Library::under(int bank) const {
    std::vector<int> out;
    if (bank < 0 || bank >= (int)banks.size()) return out;
    out.push_back(bank);
    const Bank& top = banks[(size_t)bank];
    for (size_t k = (size_t)bank + 1; top.folder && k < banks.size() && banks[k].folder && banks[k].depth > top.depth; ++k) out.push_back((int)k);
    return out;
}

static std::vector<Library::Patch> patchesOf(const Bank& b) {
    constexpr int kPerfBulk = 0x10, kVoiceBulk = 0x40, kFseqBulk = 0x60;   // the edit buffers' addresses
    std::vector<Library::Patch> out;
    std::vector<bool> voiceTaken(b.voices.size()), fseqTaken(b.fseqs.size());
    auto add = [](std::vector<uint8_t>& to, const std::vector<uint8_t>& m) { to.insert(to.end(), m.begin(), m.end()); };
    auto voiceBytes = [&](const Item& v, int part) { return v.address ? readdress(v.syx, kVoiceBulk + part, 0, 0) : v.syx; };
    for (const Item& perf : b.perfs) {
        Library::Patch p;
        p.kind = perf.ofVoice ? "voice" : "performance";
        p.name = perf.name;
        p.category = perf.category;
        if (!perf.ofVoice) add(p.syx, readdress(perf.syx, kPerfBulk, 0, 0));
        bool dx = false;
        for (int part = 0; part < 4; ++part) {
            const int v = partVoiceOf(b, perf, part);
            if (v < 0) continue;
            voiceTaken[(size_t)v] = true;
            dx |= !b.voices[(size_t)v].address;
            add(p.syx, voiceBytes(b.voices[(size_t)v], part));
        }
        if (const int f = fseqOf(b, perf); f >= 0) {
            fseqTaken[(size_t)f] = true;
            add(p.syx, readdress(b.fseqs[(size_t)f].syx, kFseqBulk, 0, 0));
            p.tags.push_back("Fseq");
        }
        if (dx) p.tags.insert(p.tags.begin(), "DX7");
        out.push_back(std::move(p));
    }
    for (size_t k = 0; k < b.voices.size(); ++k)
        if (!voiceTaken[k]) {
            const Item& v = b.voices[k];
            Library::Patch p;
            p.kind = "voice";
            p.name = v.name;
            p.category = v.address ? v.category : 0;
            p.prefix = 'V';
            p.syx = voiceBytes(v, 0);
            if (!v.address) p.tags.push_back("DX7");
            out.push_back(std::move(p));
        }
    for (size_t k = 0; k < b.fseqs.size(); ++k)
        if (!fseqTaken[k]) {
            Library::Patch p;
            p.kind = "fseq";
            p.name = b.fseqs[k].name;
            p.prefix = 'F';
            p.syx = readdress(b.fseqs[k].syx, kFseqBulk, 0, 0);
            out.push_back(std::move(p));
        }
    return out;
}

// What a patch file's sysex holds, for its meta.json: its first performance, else voice, else Fseq.
// A save into a pack file (library.md 8.2) of the patch as its .synp would hold it: its meta.json, its payloads (as
// meta.payload lists them) and the rest of its files as media. Over the file at path in the pack, else a new file in
// the bank's folder, named by the library from the patch's name.
static synp::json::Value packSave(const Bank& b, const std::string& path, const PatchFile& f) {
    using synp::json::Value;
    const synp::Patch p = patchOf(f);
    Value r = Value::object(), pays = Value::array(), media = Value::array();
    r.set("op", Value::string("save"));
    if (!path.empty()) {
        Value item = Value::object();
        item.set("pack", Value::string(b.pack));
        item.set("path", Value::string(path));
        r.set("item", std::move(item));
    } else {
        r.set("pack", Value::string(b.pack));
        if (!b.section.empty()) r.set("section", Value::string(b.section));
    }
    r.set("meta", p.meta);
    std::set<std::string> listed;
    if (const Value* list = p.meta.get("payload"))
        for (auto& l : list->items) {
            const Value *file = l.get("file"), *type = l.get("type"), *holds = l.get("holds");
            const synp::zip::Entry* e = file ? p.entry(file->str()) : nullptr;
            if (!e) continue;
            Value one = Value::object();
            one.set("file", Value::string(file->str()));
            one.set("type", Value::string(type && !type->str().empty() ? type->str() : "sysex"));
            if (holds) one.set("holds", *holds);
            one.set("bytes", Value::binary(e->data));
            pays.items.push_back(std::move(one));
            listed.insert(file->str());
        }
    for (auto& e : p.entries)
        if (!listed.count(e.name) && e.name != "meta.json") {
            Value one = Value::object();
            one.set("file", Value::string(e.name));
            one.set("bytes", Value::binary(e.data));
            media.items.push_back(std::move(one));
        }
    r.set("payloads", std::move(pays));
    if (!media.items.empty()) r.set("media", std::move(media));
    return r;
}

static void describe(PatchFile& f, const Bank& b) {
    const bool perf = !b.perfs.empty() && !b.perfs[0].ofVoice;
    const Item* it = perf ? &b.perfs[0] : !b.voices.empty() ? &b.voices[0] : !b.fseqs.empty() ? &b.fseqs[0] : nullptr;
    if (!it) return;
    f.kind = perf ? "performance" : !b.voices.empty() ? "voice" : "fseq";
    f.name = it->name;
    f.category = perf || (it->address >= 0x40 && it->address < 0x60) ? std::clamp(it->category, 0, 22) : 0;
}

// A pack FSVR makes, a folder in the library's own, gets its manifest: pack.json, schema 2, with a uid given once,
// its title the folder's name, and where it came from when it came from a file.
static void writePackInfo(const fs::path& folder, const std::string& source) {
    std::error_code ec;
    if (fs::exists(folder / synp::kPackManifest, ec)) return;
    const std::string name = folder.filename().u8string();
    synp::json::Value pack = synp::json::Value::object();
    pack.set("schema", synp::json::Value::number(synp::kPackSchema));
    pack.set("id", synp::json::Value::string(synp::packId(name)));
    pack.set("uid", synp::json::Value::string(synp::newUid()));
    pack.set("title", synp::json::Value::string(name));
    pack.set("flags", synp::json::Value::strings({"user"}));
    if (!source.empty()) {
        synp::json::Value origin = synp::json::Value::object();
        origin.set("file", synp::json::Value::string(source));
        origin.set("imported", synp::json::Value::string(today()));
        origin.set("tool", synp::json::Value::string("FSVR"));
        pack.set("origin", std::move(origin));
    }
    const std::string text = synp::packJson(pack);
    writeFile((folder / synp::kPackManifest).u8string(), std::vector<uint8_t>(text.begin(), text.end()));
}

// Each patch as a file in the folder. A numbered bank's files sort in the bank's order, "014 Solid Bass", and
// the number is the performance's place in it; a voice or an Fseq no performance plays counts apart, V and F.
bool Library::writePatches(const std::string& folder, const std::vector<Patch>& patches, const std::string& source, bool numbered, std::string& err) {
    const std::string day = today();
    int count[3] = {};
    for (const Patch& p : patches) {
        PatchFile f;
        f.kind = p.kind;
        f.name = p.name;
        f.category = p.category > 0 && p.category <= 22 ? p.category : 0;
        f.meta.tags = p.tags;
        if (!source.empty()) {
            f.meta.source = source;
            f.meta.imported = day;
        }
        f.syx = p.syx;
        std::string stem = safeName(p.name);
        if (stem.empty()) stem = "Untitled";
        if (numbered) {
            char number[16];
            const int n = ++count[p.prefix == 'V' ? 1 : p.prefix == 'F' ? 2 : 0];
            if (p.prefix) std::snprintf(number, sizeof number, "%c%03d ", p.prefix, n);
            else std::snprintf(number, sizeof number, "%03d ", n);
            stem = number + stem;
        }
        const std::string path = (fs::u8path(folder) / fs::u8path(uniqueName(stem, folder, kPatchExt) + kPatchExt)).u8string();
        read_.erase(path);
        if (!writeWhole(path, writePatchFile(f))) {
            err = "cannot write " + path;
            return false;
        }
    }
    return true;
}

int Library::addFolder(const std::string& name, const Bank& b, std::string& err, const std::string& source) {
    const fs::path folder = fs::u8path(dir) / fs::u8path(uniqueName(name, "", ""));
    const std::vector<Patch> patches = patchesOf(b);
    if (!writePatches(folder.u8string(), patches, source, patches.size() > 1, err)) return -1;   // one patch alone needs no number
    writePackInfo(folder, source);
    rescan(true);
    const int k = bankOf(folder.u8string());
    if (k < 0) err = error.empty() ? "cannot find " + folder.u8string() + " after writing it" : error;
    return k;
}

int Library::convert(int bank, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size() || banks[(size_t)bank].readonly() || banks[(size_t)bank].folder) return -1;
    const Bank b = banks[(size_t)bank];   // a copy: every write below reads the library again
    if (patchesOf(b).size() > kFolderPatches) {
        err = "\"" + b.name + "\" holds more than 1,024 patches: it stays one file";
        return -1;
    }
    const int made = addFolder(b.name, b, err, fs::u8path(b.path).filename().u8string());
    if (made < 0) return -1;
    const std::string folder = banks[(size_t)made].path;
    // What the user kept about the bank's items follows them into their files, found by their data: a performance's
    // file sends its performance and voices to the edit buffer and the parts.
    auto body = [](const Item& it) {
        constexpr size_t kBulkHead = 9, kBulkTail = 2;   // a native bulk's data is between its address and its checksum
        return it.address && it.syx.size() > kBulkHead + kBulkTail ? std::vector<uint8_t>(it.syx.begin() + kBulkHead, it.syx.end() - kBulkTail) : it.syx;
    };
    std::map<std::vector<uint8_t>, std::string> was[3];
    for (int kind = 0; kind < 3; ++kind)
        for (const Item& it : kind == 0 ? b.perfs : kind == 1 ? b.voices : b.fseqs) was[kind].emplace(body(it), itemKey(it));
    for (const int k : under(made))
        for (int kind = 0; kind < 3; ++kind)
            for (const Item& it : kind == 0 ? banks[(size_t)k].perfs : kind == 1 ? banks[(size_t)k].voices : banks[(size_t)k].fseqs)
                if (auto w = was[kind].find(body(it)); w != was[kind].end()) rekeyed.push_back({w->second, itemKey(it)});
    if (const int old = bankOf(b.path); old >= 0 && !remove(old, err)) return -1;
    return bankOf(folder);
}

void Library::giveUid(PatchFile& f, const Bank& b, int file) {
    if (!f.meta.uid.empty()) return;
    f.meta.uid = synp::newUid();
    for (auto* list : {&b.perfs, &b.voices, &b.fseqs})
        for (const Item& it : *list)
            if (it.file == file && it.entry >= -1) rekeyed.push_back({itemKey(it), synp::uidKey(f.meta.uid, it.entry)});
}

bool Library::setMeta(int bank, int file, const Meta& meta, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size() || file < 0 || file >= (int)banks[(size_t)bank].files.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    const std::string path = banks[(size_t)bank].files[(size_t)file].path;
    PatchFile f = read_[path].file;
    f.meta = meta;
    f.meta.uid = read_[path].file.meta.uid;
    f.syx = read_[path].stream;
    if (banks[(size_t)bank].packed) {   // a pack file's: through synp's library, which writes nothing when nothing changed
        std::string in;
        packFileOf(path, &in);
        if (!packWrite({packSave(banks[(size_t)bank], in, f)}, err)) return false;
        read_.erase(path);
        rescan(true);
        return true;
    }
    giveUid(f, banks[(size_t)bank], file);
    // An edit that changes nothing writes nothing: the file is compared with meta.json's modified left as it was.
    if (unchanged(path, patchOf(f))) return true;
    f.modified = today();
    read_.erase(path);
    if (!writePatch(path, f, err)) return false;
    rescan(true);
    return true;
}

bool Library::setAnalysis(const std::string& path, const synp::json::Value& analysis, std::string& err) {
    for (int k = 0; k < (int)banks.size(); ++k) {
        const Bank& b = banks[(size_t)k];
        if (!b.folder || b.readonly() || b.packed) continue;   // a pack file's goes to the analysis store
        for (int file = 0; file < (int)b.files.size(); ++file) {
            if (b.files[(size_t)file].path != path) continue;
            if (lower(fs::u8path(path).extension().u8string()) != kPatchExt) break;
            const auto r = read_.find(path);
            if (r == read_.end()) break;
            PatchFile f = r->second.file;
            f.syx = r->second.stream;
            f.file.meta.set("analysis", analysis);
            giveUid(f, b, file);
            if (unchanged(path, patchOf(f))) return true;
            return writePatch(path, f, err);
        }
    }
    err = "\"" + path + "\" is no patch file FSVR can write";
    return false;
}

int Library::bankOf(const std::string& path) const {
    std::error_code ec;
    for (int k = 0; k < (int)banks.size(); ++k)
        if (fs::equivalent(fs::u8path(banks[(size_t)k].path), fs::u8path(path), ec)) return k;
    return -1;
}

int Library::add(const std::string& name, const std::vector<uint8_t>& bytes, std::string& err, const std::string& source) {
    if (patchFiles) {
        const Bank b = readPatches(bytes, "");
        if (!b.empty() && patchesOf(b).size() <= kFolderPatches) return addFolder(name, b, err, source);
    }
    const std::string path = (fs::u8path(dir) / fs::u8path(uniqueName(name) + ".syx")).u8string();
    if (!writeFile(path, bytes)) {
        err = "cannot write " + path;
        return -1;
    }
    rescan(true);
    const int k = bankOf(path);
    if (k < 0) err = error.empty() ? "cannot find " + path + " after writing it" : error;   // written, but the folder cannot be read back
    return k;
}

bool importPaths(const std::vector<std::string>& paths, std::vector<std::string>& files, std::string& err) {
    std::error_code ec;
    for (auto& path : paths) {
        const fs::path p = fs::u8path(path);
        if (!fs::is_directory(p, ec)) { files.push_back(path); continue; }
        std::vector<std::string> found;
        for (fs::recursive_directory_iterator it(p, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (it->path().filename().u8string()[0] == '.') {   // .DS_Store, .git
                if (it->is_directory(ec)) it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file(ec)) continue;
            if (files.size() + found.size() >= kImportFiles) {
                err = "More than 2,000 files in " + p.filename().u8string() + ": pick a smaller folder";
                return false;
            }
            found.push_back(it->path().u8string());
        }
        std::sort(found.begin(), found.end());
        files.insert(files.end(), found.begin(), found.end());
    }
    return true;
}

// Why nothing could be read in a file: what its reading skipped, without the file's name before it.
static std::string unreadable(const Report& r, const std::string& file) {
    std::string why;
    for (auto& s : r.skipped) {
        const std::string w = s.compare(0, file.size() + 2, file + ": ") == 0 ? s.substr(file.size() + 2) : s;
        if (why.find(w) == std::string::npos) why += (why.empty() ? "" : "; ") + w;
    }
    return why.empty() ? "no performances, voices or Fseqs" : why;
}

static void append(Report* to, const Report& r) {
    if (!to) return;
    to->skipped.insert(to->skipped.end(), r.skipped.begin(), r.skipped.end());
    to->warnings.insert(to->warnings.end(), r.warnings.begin(), r.warnings.end());
}

// The TX802's presets A01-B64 from the library's bank that holds the most of them, for a TX802 performance whose
// own files lack them.
static void presetsOf(const std::vector<Bank>& banks, Pending& p) {
    const Bank* best = nullptr;
    long most = 0;
    for (const Bank& b : banks) {
        const long n = (long)std::count_if(b.tx802Presets.begin(), b.tx802Presets.end(), [](int k) { return k >= 0; });
        if (n > most) { most = n; best = &b; }
    }
    if (!best) return;
    p.presets.clear();
    for (int k : best->tx802Presets) p.presets.push_back(k >= 0 ? Pending::Voice{best->voices[(size_t)k], false, best->name} : Pending::Voice{});
}

int Library::import(const std::string& path, std::string& err, Report* report) {
    std::vector<uint8_t> bytes;
    if (!readFile(path, bytes)) {
        err = "Cannot read " + path;
        return -1;
    }
    const std::string file = fs::u8path(path).filename().u8string();
    if (const std::string ext = lower(fs::u8path(path).extension().u8string()); packExt(ext)) {   // a pack zipped goes in as it is
        const std::string to = (fs::u8path(dir) / fs::u8path(uniqueName(fs::u8path(path).stem().u8string(), "", ext) + ext)).u8string();
        std::error_code ec;
        fs::create_directories(fs::u8path(dir), ec);
        if (!writeFile(to, bytes)) {
            err = "cannot write " + to;
            return -1;
        }
        rescan(true);
        const int k = bankOf(to);
        if (k < 0) err = error.empty() ? "Nothing FSVR can read in " + file + ": no patch in the pack" : error;
        return k;
    }
    Report own;
    Pending pending;
    presetsOf(banks, pending);
    const Bank b = readPatches(bytes, file, &own, &pending);
    if (!pending.unpaired().empty()) own.skipped.push_back(file + ": " + pending.unpaired());   // as readPatches says it with no Pending
    if (b.empty()) {
        err = "Nothing FSVR can read in " + file + ": " + unreadable(own, file);
        return -1;
    }
    append(report, own);
    std::vector<uint8_t> kept = b.libraryPresets;   // the library's presets its performances play, first
    const std::vector<uint8_t>& stream = b.rewrapped.empty() ? bytes : b.rewrapped;
    kept.insert(kept.end(), stream.begin(), stream.end());
    return add(fs::u8path(path).stem().u8string(), kept, err, file);
}

// Whether a file's performances find their voices and Fseqs in any bank it shares: no bulk dumped from a
// numbered internal memory, and every part naming an Int voice (bank byte 1), and an Int Fseq, plays the one
// that came right after its performance rather than one found by number.
static bool selfContained(const Bank& b) {
    auto numbered = [](const std::vector<Item>& v) { return std::any_of(v.begin(), v.end(), [](const Item& it) { return it.number >= 0; }); };
    if (numbered(b.perfs) || numbered(b.voices) || numbered(b.fseqs)) return false;
    for (auto& perf : b.perfs) {
        const uint8_t* d = perf.data();
        for (int p = 0; p < 4; ++p)
            if (d[192 + 52 * p + 1] == 1 && perf.partVoice[p] < 0) return false;
        if ((d[0x15] & 7) != 0 && !(d[0x16] & 1) && perf.fseq < 0) return false;
    }
    return true;
}

// A shared bank holds its files in the order readPatches binds them again. The files holding no FS1R
// performance come first, each as it was (its DX banks keep their bytes, and a voice several DX performances
// name is there once), with a file that only held a supplement before the next of its folder. Then come the FS1R
// files' items: every voice and Fseq no performance claims, then each performance with the voices and Fseq it
// claims right after it. Left where it was, a loose voice after another file's performance would join that
// performance. DX files number their banks per folder, so another folder's go into a bank of their own.
// The files come in any order, a drag's or a folder's names, but a DX performance finds its voices only in the
// banks read before it: so each folder's files are read together, those whose performances name voices last.
// A TX802 performance naming a preset its files lack plays the library's (presetsOf), and those banks are kept
// first in its folder's bytes, so the bank plays them again when the library reads it alone.
// Whether a file's performances play only what the file holds: no DX performance naming another file's bank,
// no Int voice or Fseq the file lacks.
static bool readsAlone(const Bank& b, const Report& r) {
    auto told = [&](const std::vector<std::string>& lines) {
        return std::any_of(lines.begin(), lines.end(), [](const std::string& s) { return s.find("not in the files read") != std::string::npos; });
    };
    if (b.namesVoices || !b.libraryPresets.empty() || told(r.skipped) || told(r.warnings)) return false;
    for (auto& perf : b.perfs) {
        for (int part = 0; part < 4; ++part)
            if (perf.data()[kParts + kPartSize * part + kPartBank] == kIntBank && partVoiceOf(b, perf, part) < 0) return false;
        if (namesIntFseq(perf) && fseqOf(b, perf) < 0) return false;
    }
    return true;
}

// Several files as a folder of banks, when each reads alone; nothing made, and nothing said, when one does not.
std::vector<int> Library::importEach(const std::vector<std::string>& paths, std::string& err, Report* report, const std::string& name) {
    struct One { fs::path path; std::vector<Patch> patches; };
    std::vector<One> files;
    Report all;
    std::string firstUnread, why;
    int unread = 0;
    for (auto& path : paths) {
        std::vector<uint8_t> bytes;
        if (!readFile(path, bytes)) return {};
        const fs::path p = fs::u8path(path);
        const std::string file = p.filename().u8string();
        Report own;
        Pending pending;
        const Bank b = readPatches(bytes, file, &own, &pending);
        if (!pending.unpaired().empty()) return {};
        if (b.empty()) {
            if (!unread++) firstUnread = file + " (" + unreadable(own, file) + ")";
            continue;
        }
        if (!readsAlone(b, own)) return {};
        files.push_back({p, patchesOf(b)});
        if (files.back().patches.size() > kFolderPatches) return {};
        append(&all, own);
    }
    if (files.empty()) return {};
    fs::path from = files[0].path.parent_path();   // the folder they all came in
    auto inside = [&](const fs::path& p) {
        const fs::path rel = p.lexically_relative(from);
        return !rel.empty() && *rel.begin() != "..";
    };
    for (auto& f : files)
        while (!inside(f.path.parent_path()) && from.has_relative_path()) from = from.parent_path();
    const fs::path top = fs::u8path(dir) / fs::u8path(uniqueName(name.empty() ? from.filename().u8string() : name, "", ""));
    for (auto& f : files) {
        fs::path in = top;
        if (inside(f.path.parent_path()))
            for (auto& part : f.path.parent_path().lexically_relative(from))
                if (part != ".") in /= fs::u8path(safeName(part.u8string()));
        const std::string file = f.path.filename().u8string();
        const bool bank = f.patches.size() > 1;   // a file of one patch is a patch of the folder it was in
        if (bank) in /= fs::u8path(uniqueName(f.path.stem().u8string(), in.u8string(), ""));
        if (!writePatches(in.u8string(), f.patches, file, bank, why)) break;
    }
    writePackInfo(top, from.filename().u8string());
    rescan(true);
    const std::vector<int> made = under(bankOf(top.u8string()));
    if (made.empty()) return {};
    if (!why.empty()) err = why;
    if (unread == 1) err += (err.empty() ? "" : "; ") + ("nothing FSVR can read in " + firstUnread);
    else if (unread > 1) err += (err.empty() ? "" : "; ") + ("nothing FSVR can read in " + std::to_string(unread) + " files, " + firstUnread + " first");
    append(report, all);
    return made;
}

std::vector<int> Library::importAll(const std::vector<std::string>& paths, std::string& err, Report* report, const std::string& name) {
    if (patchFiles)
        if (std::vector<int> each = importEach(paths, err, report, name); !each.empty()) return each;
    std::vector<std::string> made;   // the files written, the shared bank's first
    std::vector<uint8_t> loose, claimed;
    struct Kept { std::string folder, name; std::vector<uint8_t> bytes; bool presets = false; };
    std::vector<Kept> kept;          // each folder's files that hold no FS1R performance, as they were
    std::vector<uint8_t> held;       // a file that only held a supplement, for the next file of its folder
    std::string heldIn;
    std::string folder = name, firstUnread, waiting;   // waiting: the file that left the supplement pending holds
    int unread = 0;
    Pending pending;   // an AMEM or ACED waiting for the bank or voice in the next file
    presetsOf(banks, pending);
    auto fail = [&](const std::string& why) { err += (err.empty() ? "" : "; ") + why; };
    auto write = [&](const std::string& name, const std::vector<uint8_t>& bytes, bool first) {
        std::string e;
        const int k = add(name, bytes, e);
        if (k < 0) fail(e);
        else made.insert(first ? made.begin() : made.end(), banks[(size_t)k].path);
    };
    struct File { std::string path; std::vector<uint8_t> bytes; size_t folder; bool last; };
    std::vector<File> files;
    std::vector<std::string> folders;   // in the order they first came
    for (auto& path : paths) {
        File f{path, {}, 0, false};
        if (!readFile(path, f.bytes)) { fail("cannot read " + path); continue; }
        const std::string in = fs::u8path(path).parent_path().u8string();
        f.folder = (size_t)(std::find(folders.begin(), folders.end(), in) - folders.begin());
        if (f.folder == folders.size()) folders.push_back(in);
        f.last = readPatches(f.bytes, "").namesVoices;
        files.push_back(std::move(f));
    }
    std::stable_sort(files.begin(), files.end(), [](const File& x, const File& y) { return x.folder != y.folder ? x.folder < y.folder : x.last < y.last; });
    for (auto& f : files) {
        const std::string& path = f.path;
        const std::vector<uint8_t>& bytes = f.bytes;
        const fs::path p = fs::u8path(path);
        const std::string file = p.filename().u8string();
        Report own;
        pending.folder = p.parent_path().u8string();
        const std::vector<uint8_t> aced = pending.aced, amem = pending.amem;
        const Bank b = readPatches(bytes, file, &own, &pending);
        const bool supplement = pending.aced != aced || pending.amem != amem;   // it left one for the next file
        if (supplement) waiting = file;
        if (b.empty() && !supplement) {
            if (!unread++) firstUnread = file + " (" + unreadable(own, file) + ")";
            continue;
        }
        append(report, own);
        const std::vector<uint8_t>& stream = b.rewrapped.empty() ? bytes : b.rewrapped;
        std::vector<uint8_t> asRead;   // the file as kept: after the supplement a file before it left, if any
        if (!held.empty() && heldIn == pending.folder) asRead = held;
        held.clear();
        asRead.insert(asRead.end(), stream.begin(), stream.end());
        if (b.empty()) { held = asRead; heldIn = pending.folder; continue; }
        if (!selfContained(b)) {
            asRead.insert(asRead.begin(), b.libraryPresets.begin(), b.libraryPresets.end());
            write(p.stem().u8string(), asRead, false);
            continue;
        }
        if (std::none_of(b.perfs.begin(), b.perfs.end(), [](const Item& it) { return !it.fromDx; })) {
            auto in = std::find_if(kept.begin(), kept.end(), [&](const Kept& k) { return k.folder == pending.folder; });
            if (in == kept.end()) in = kept.insert(kept.end(), Kept{pending.folder, p.parent_path().filename().u8string(), {}});
            in->bytes.insert(in->bytes.end(), asRead.begin(), asRead.end());
            // The library's presets its performances play go first, so its banks after them start a new dump.
            if (!b.libraryPresets.empty() && !in->presets) {
                in->bytes.insert(in->bytes.begin(), b.libraryPresets.begin(), b.libraryPresets.end());
                in->presets = true;
            }
            if (folder.empty() && in == kept.begin()) folder = in->name;
            continue;
        }
        if (folder.empty()) folder = p.parent_path().filename().u8string();
        std::vector<bool> voiceClaimed(b.voices.size()), fseqClaimed(b.fseqs.size());
        for (auto& perf : b.perfs) {
            for (int v : perf.partVoice)
                if (v >= 0) voiceClaimed[(size_t)v] = true;
            if (perf.fseq >= 0) fseqClaimed[(size_t)perf.fseq] = true;
        }
        for (size_t i = 0; i < b.voices.size(); ++i)
            if (!voiceClaimed[i]) loose.insert(loose.end(), b.voices[i].syx.begin(), b.voices[i].syx.end());
        for (size_t i = 0; i < b.fseqs.size(); ++i)
            if (!fseqClaimed[i]) loose.insert(loose.end(), b.fseqs[i].syx.begin(), b.fseqs[i].syx.end());
        for (auto& perf : b.perfs) {
            claimed.insert(claimed.end(), perf.syx.begin(), perf.syx.end());
            for (int v : perf.partVoice)
                if (v >= 0) claimed.insert(claimed.end(), b.voices[(size_t)v].syx.begin(), b.voices[(size_t)v].syx.end());
            if (perf.fseq >= 0) claimed.insert(claimed.end(), b.fseqs[(size_t)perf.fseq].syx.begin(), b.fseqs[(size_t)perf.fseq].syx.end());
        }
    }
    loose.insert(loose.end(), claimed.begin(), claimed.end());
    if (!kept.empty()) loose.insert(loose.begin(), kept[0].bytes.begin(), kept[0].bytes.end());
    for (size_t k = 1; k < kept.size(); ++k) write(kept[k].name, kept[k].bytes, false);
    if (!loose.empty()) write(folder.empty() ? "Imported" : folder, loose, true);
    if (unread == 1) fail("nothing FSVR can read in " + firstUnread);
    else if (unread > 1) fail("nothing FSVR can read in " + std::to_string(unread) + " files, " + firstUnread + " first");
    if (!pending.unpaired().empty()) fail(waiting + ": " + pending.unpaired());
    std::vector<int> out;   // each add() rescanned, so the indexes are read once all are written
    for (auto& path : made)
        if (const int k = bankOf(path); k >= 0) out.push_back(k);
    return out;
}

bool Library::splice(int bank, std::vector<Splice> edits, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    const std::string path = banks[(size_t)bank].path;
    std::sort(edits.begin(), edits.end(), [](const Splice& x, const Splice& y) { return x.at > y.at; });   // back to front
    if (banks[(size_t)bank].packed) return splicePack(bank, std::move(edits), err);
    if (banks[(size_t)bank].folder) return spliceFolder(bank, std::move(edits), err);
    std::vector<uint8_t> b;
    if (!readFile(path, b)) { err = "Cannot read " + path; return false; }
    for (size_t k = 1; k < edits.size(); ++k) {   // two edits of the same bytes would cut into each other's
        const size_t at = std::min(edits[k].at, b.size()), end = at + std::min(edits[k].len, b.size() - at);
        if (end > std::min(edits[k - 1].at, b.size())) { err = "Cannot edit " + path + ": two changes overlap"; return false; }
    }
    for (auto& e : edits) {
        e.at = std::min(e.at, b.size());   // past the end: appended
        const size_t len = std::min(e.len, b.size() - e.at);
        b.erase(b.begin() + (long)e.at, b.begin() + (long)(e.at + len));
        b.insert(b.begin() + (long)e.at, e.bytes.begin(), e.bytes.end());
    }
    if (readPatches(b, "").empty()) return remove(bank, err);
    if (!writeFile(path, b)) { err = "Cannot write " + path; return false; }
    rescan(true);
    return true;
}

// The number a numbered bank put before a patch file's name, "014 ", "V003 " or "F01 ": how much of the name it is.
static size_t numberLength(const std::string& stem) {
    size_t i = stem.empty() || (stem[0] != 'V' && stem[0] != 'F') ? 0 : 1;
    const size_t digits = i;
    while (i < stem.size() && std::isdigit((unsigned char)stem[i])) ++i;
    return i > digits && i < stem.size() && stem[i] == ' ' ? i + 1 : 0;
}

// edits come sorted back to front and clear of each other.
bool Library::spliceFolder(int bank, std::vector<Splice> edits, std::string& err) {
    const Bank b = banks[(size_t)bank];   // a copy: the rescan below replaces it
    const size_t end = b.files.empty() ? 0 : b.files.back().at + b.files.back().len;
    std::vector<std::vector<uint8_t>> streams;
    for (auto& f : b.files) streams.push_back(read_[f.path].stream);
    std::vector<uint8_t> added;
    for (auto& e : edits) {
        if (e.at >= end) {
            added.insert(added.begin(), e.bytes.begin(), e.bytes.end());
            continue;
        }
        size_t k = 0;
        while (k + 1 < b.files.size() && e.at >= b.files[k + 1].at) ++k;
        std::vector<uint8_t>& s = streams[k];
        const size_t at = std::min(e.at - b.files[k].at, s.size()), len = std::min(e.len, s.size() - at);
        s.erase(s.begin() + (long)at, s.begin() + (long)(at + len));
        s.insert(s.begin() + (long)at, e.bytes.begin(), e.bytes.end());
    }
    std::error_code ec;
    for (size_t k = 0; k < b.files.size(); ++k) {
        const std::string was = b.files[k].path;
        if (streams[k] == read_[was].stream) continue;
        const fs::path path = fs::u8path(was);
        PatchFile f = read_[was].file;
        const std::string oldName = f.name;
        read_.erase(was);
        const Bank now = readPatches(streams[k], "");
        if (now.empty()) {
            if (!discard(dir, path, err)) return false;
            continue;
        }
        describe(f, now);
        f.syx = streams[k];
        f.modified = today();
        giveUid(f, b, (int)k);
        const bool exploded = fs::is_directory(path, ec);   // an exploded patch keeps its folder's name
        std::string to = was;
        if (f.name != oldName && !exploded) {   // the file takes its patch's new name, after its number
            const std::string stem = path.stem().u8string(), head = stem.substr(0, numberLength(stem));
            std::string name = safeName(f.name);
            if (name.empty()) name = "Untitled";
            if (lower(head + name) != lower(stem)) to = (path.parent_path() / fs::u8path(uniqueName(head + name, b.path, kPatchExt) + kPatchExt)).u8string();
        }
        read_.erase(to);
        if (!writePatch(to, f, err)) return false;
        if (to != was) fs::remove(path, ec);
    }
    if (!added.empty() && !writePatches(b.path, patchesOf(readPatches(added, "")), "", false, err)) return false;
    rescan(true);
    // A folder left with nothing in it goes the way remove() sends it, with what else it held.
    if (bankOf(b.path) < 0 && fs::exists(fs::u8path(b.path), ec)) return discard(dir, fs::u8path(b.path), err);
    return true;
}

bool Library::remove(int bank, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    if (const Bank& b = banks[(size_t)bank]; b.packed) {   // the pack file to synp's trash, or a folder of it out of the file
        synp::json::Value r = synp::json::Value::object();
        r.set("op", synp::json::Value::string(b.section.empty() ? "removePack" : "removeSection"));
        r.set("pack", synp::json::Value::string(b.pack));
        if (!b.section.empty()) r.set("path", synp::json::Value::string(b.section));
        if (!packWrite({std::move(r)}, err)) return false;
        rescan(true);
        return true;
    }
    if (!discard(dir, fs::u8path(banks[(size_t)bank].path), err)) return false;
    rescan(true);
    return true;
}

// A pack's folder renamed: its pack.json's id follows the name, and its title too when it was the old name.
static void renamePack(const fs::path& folder, const std::string& was) {
    std::vector<uint8_t> bytes;
    std::vector<std::string> problems;
    std::string err;
    synp::json::Value pack;
    const std::string file = (folder / synp::kPackManifest).u8string();
    if (!readFile(file, bytes) || !synp::parsePack(bytes, pack, problems, err)) return;
    const std::string name = folder.filename().u8string();
    pack.set("id", synp::json::Value::string(synp::packId(name)));
    if (const synp::json::Value* title = pack.get("title"); !title || title->str() == was) pack.set("title", synp::json::Value::string(name));
    const std::string text = synp::packJson(pack);
    writeFile(file, std::vector<uint8_t>(text.begin(), text.end()));
}

bool Library::setCover(int bank, const std::string& picture, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    const Bank& b = banks[(size_t)bank];
    if (b.readonly() || !b.folder) { err = "\"" + b.name + "\" is " + (b.readonly() ? "read only" : "no folder") + ": only a pack's folder takes a cover"; return false; }
    std::error_code ec;
    // the pack: the folder in the library's own that the bank is, or is in
    const fs::path root = fs::u8path(dir), rel = fs::u8path(b.path).lexically_relative(root);
    if (rel.empty() || *rel.begin() == "..") { err = "\"" + b.name + "\" is not in the library's folder"; return false; }
    const fs::path pack = root / *rel.begin();
    std::string ext = lower(fs::u8path(picture).extension().u8string());
    if (ext == ".jpeg") ext = ".jpg";
    if (ext != ".png" && ext != ".jpg" && ext != ".svg") { err = "A cover is a PNG, JPEG or SVG picture"; return false; }
    if (b.packed) {   // a pack file's: its cover and pack.json's image written in it by synp's library
        using synp::json::Value;
        std::vector<uint8_t> bytes;
        if (!readFile(picture, bytes) || bytes.empty()) { err = "Cannot read " + picture; return false; }
        Value r = Value::object(), cover = Value::object(), set = Value::object();
        r.set("op", Value::string("editPack"));
        r.set("pack", Value::string(b.pack));
        cover.set("file", Value::string("cover" + ext));
        cover.set("bytes", Value::binary(std::move(bytes)));
        r.set("cover", std::move(cover));
        set.set("image", Value::string("cover" + ext));
        r.set("set", std::move(set));
        if (!packWrite({std::move(r)}, err)) return false;
        rescan(true);
        return true;
    }
    const fs::path to = pack / fs::u8path("cover" + ext);
    if (!fs::exists(to, ec) || !fs::equivalent(fs::u8path(picture), to, ec)) {
        std::vector<uint8_t> bytes;
        if (!readFile(picture, bytes) || bytes.empty()) { err = "Cannot read " + picture; return false; }
        if (!writeWhole(to.u8string(), bytes)) { err = "Cannot write " + to.u8string(); return false; }
    }
    // its manifest names it: pack.json as read, else what the pack had (a collection.json, a bank.json), written as one
    synp::json::Value manifest;
    if (!readManifest(pack, manifest)) manifest = synp::json::Value::object();
    const std::string name = pack.filename().u8string();
    if (!manifest.get("id")) manifest.set("id", synp::json::Value::string(synp::packId(name)));
    if (!manifest.get("uid")) manifest.set("uid", synp::json::Value::string(synp::newUid()));
    if (!manifest.get("title")) manifest.set("title", synp::json::Value::string(name));
    if (synp::json::Value* who = manifest.get("creators"); who && who->type == synp::json::Value::Array) {   // a bank.json's author "" is nobody
        std::vector<std::string> kept;
        for (auto& c : who->stringList())
            if (!c.empty()) kept.push_back(c);
        if (kept.empty()) manifest.erase("creators");
        else manifest.set("creators", synp::json::Value::strings(kept));
    }
    manifest.set("image", synp::json::Value::string("cover" + ext));
    const std::string text = synp::packJson(manifest);
    if (!writeWhole((pack / synp::kPackManifest).u8string(), std::vector<uint8_t>(text.begin(), text.end()))) {
        err = "Cannot write " + (pack / synp::kPackManifest).u8string();
        return false;
    }
    rescan(true);
    return true;
}

bool Library::rename(int bank, const std::string& name, std::string& err, std::string* path) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    if (const Bank& b = banks[(size_t)bank]; b.packed) {   // a pack file is <id>.synpack again, a folder in it renamed
        using synp::json::Value;
        const std::string file = packFileOf(b.path);
        Value r = Value::object();
        r.set("pack", Value::string(b.pack));
        if (b.section.empty()) {
            r.set("op", Value::string("renamePack"));
            r.set("id", Value::string(synp::packId(name)));
            r.set("title", Value::string(name));
        } else {
            const size_t slash = b.section.rfind('/');
            const std::string to = (slash == std::string::npos ? std::string() : b.section.substr(0, slash + 1)) + safeName(name);
            r.set("op", Value::string("renameSection"));
            r.set("path", Value::string(b.section));
            r.set("to", Value::string(to));
            if (path) *path = file + "/" + to;
        }
        if (!packWrite({std::move(r)}, err)) return false;
        if (path && b.section.empty()) *path = (fs::u8path(file).parent_path() / fs::u8path(synp::packId(name) + fs::u8path(file).extension().u8string())).u8string();
        rescan(true);
        return true;
    }
    const fs::path from = fs::u8path(banks[(size_t)bank].path);
    std::error_code ec;
    // Only the case changing keeps the name as it is; anything else is made unique like a new bank's.
    const bool folder = banks[(size_t)bank].folder;   // a folder keeps its place among the folders
    const std::string ext = folder ? "" : ".syx", in = from.parent_path().u8string();
    const std::string stem = lower((folder ? from.filename() : from.stem()).u8string()) == lower(name) ? safeName(name) : uniqueName(name, in, ext);
    const fs::path to = from.parent_path() / fs::u8path(stem + ext);
    fs::rename(from, to, ec);
    if (ec) { err = "Cannot rename " + from.u8string() + ": " + ec.message(); return false; }
    if (folder && banks[(size_t)bank].depth == 0) renamePack(to, from.filename().u8string());
    if (path) *path = to.u8string();
    rescan(true);
    return true;
}

// ---- pack files: written through synp's library (library.md 8.5) ----------------------------------------------------

// Each pack file's banks as synp's library's packs answer has them: whether they may change and why not, the pack's
// slug and the bank's folder in it. A pack file the library does not list yet is looked for again after a refresh.
void Library::markPacks() {
    using synp::json::Value;
    bool any = false;
    for (auto& b : banks) any |= b.packed;
    if (!any || !synpCall) return;
    auto norm = [](std::string p) {
        std::replace(p.begin(), p.end(), '\\', '/');
        while (!p.empty() && p.back() == '/') p.pop_back();
        return lower(p);
    };
    for (int pass = 0; pass < 2; ++pass) {
        Value r = Value::object();
        r.set("op", Value::string("packs"));
        const Value a = synpCall(std::move(r));
        std::map<std::string, const Value*> byFile;
        if (const Value* ok = a.get("ok"))
            if (const Value* list = ok->get("packs"))
                for (auto& p : list->items)   // a pack file's place is its file, a folder's its dir
                    if (const Value* d = p.get("file") ? p.get("file") : p.get("dir")) byFile[norm(d->str())] = &p;
        bool missing = false;
        for (auto& b : banks) {
            if (!b.packed) continue;
            std::string in;
            const auto f = byFile.find(norm(packFileOf(b.path, &in)));
            if (f == byFile.end()) {
                b.locked = true, b.reason.clear(), missing = true;
                continue;
            }
            const Value *w = f->second->get("writable"), *why = f->second->get("reason"), *slug = f->second->get("slug");
            b.locked = !(w && w->type == Value::Bool && w->b);
            b.reason = b.locked && why ? why->str() : std::string();
            b.pack = slug ? slug->str() : std::string();
            b.section = in;
        }
        if (!missing || pass) break;
        Value refresh = Value::object();
        refresh.set("op", Value::string("refresh"));
        synpCall(std::move(refresh));
    }
}

// Writes into pack files: one request, or several as a batch, which is one undo step. err says why one was refused.
bool Library::packWrite(std::vector<synp::json::Value> requests, std::string& err) {
    using synp::json::Value;
    if (requests.empty()) return true;
    if (!synpCall) { err = "The patch library is not open, so FSVR cannot write a pack file"; return false; }
    Value r;
    if (requests.size() == 1) {
        r = std::move(requests[0]);
    } else {
        r = Value::object();
        r.set("op", Value::string("batch"));
        r.set("requests", Value::array(std::move(requests)));
    }
    const Value a = synpCall(std::move(r));
    if (const Value* e = a.get("error")) {
        const Value* m = e->get("message");
        err = "The library did not write the pack file: " + (m && !m->str().empty() ? m->str() : std::string("no reason given"));
        return false;
    }
    if (!a.get("ok")) { err = "The library did not answer"; return false; }
    return true;
}

// A pack file's bank edited as a folder's is (spliceFolder), its files written, removed and added through synp's
// library in one batch, which writes the pack file again whole. A file keeps its name; a new one is named by the
// library from its patch's name.
bool Library::splicePack(int bank, std::vector<Splice> edits, std::string& err) {
    using synp::json::Value;
    const Bank b = banks[(size_t)bank];   // a copy: the rescan below replaces it
    if (b.pack.empty() || packFileOf(b.path).empty()) { err = "\"" + b.name + "\" is in a pack file the library has not read"; return false; }
    const size_t end = b.files.empty() ? 0 : b.files.back().at + b.files.back().len;
    std::vector<std::vector<uint8_t>> streams;
    for (auto& f : b.files) streams.push_back(read_[f.path].stream);
    std::vector<uint8_t> added;
    for (auto& e : edits) {
        if (e.at >= end) {
            added.insert(added.begin(), e.bytes.begin(), e.bytes.end());
            continue;
        }
        size_t k = 0;
        while (k + 1 < b.files.size() && e.at >= b.files[k + 1].at) ++k;
        std::vector<uint8_t>& s = streams[k];
        const size_t at = std::min(e.at - b.files[k].at, s.size()), len = std::min(e.len, s.size() - at);
        s.erase(s.begin() + (long)at, s.begin() + (long)(at + len));
        s.insert(s.begin() + (long)at, e.bytes.begin(), e.bytes.end());
    }
    std::vector<Value> requests;
    Value gone = Value::array();
    for (size_t k = 0; k < b.files.size(); ++k) {
        const std::string was = b.files[k].path;
        if (streams[k] == read_[was].stream) continue;
        std::string in;
        packFileOf(was, &in);
        const Bank now = readPatches(streams[k], "");
        if (now.empty()) {   // nothing left of it: to the trash
            Value item = Value::object();
            item.set("pack", Value::string(b.pack));
            item.set("path", Value::string(in));
            gone.items.push_back(std::move(item));
            continue;
        }
        PatchFile f = read_[was].file;
        describe(f, now);
        f.syx = streams[k];
        requests.push_back(packSave(b, in, f));
    }
    if (!gone.items.empty()) {
        Value r = Value::object();
        r.set("op", Value::string("remove"));
        r.set("items", std::move(gone));
        requests.push_back(std::move(r));
    }
    if (!added.empty())
        for (const Patch& p : patchesOf(readPatches(added, ""))) {
            PatchFile f;
            f.kind = p.kind;
            f.name = p.name;
            f.category = p.category > 0 && p.category <= 22 ? p.category : 0;
            f.meta.tags = p.tags;
            f.syx = p.syx;
            requests.push_back(packSave(b, "", f));
        }
    if (!packWrite(std::move(requests), err)) return false;
    for (auto& f : b.files) read_.erase(f.path);
    rescan(true);
    return true;
}

bool Library::takeOver(int bank, std::string& err) {
    using synp::json::Value;
    if (bank < 0 || bank >= (int)banks.size() || !banks[(size_t)bank].packed || banks[(size_t)bank].pack.empty()) {
        err = "Only a pack file the library has read can be made yours";
        return false;
    }
    Value r = Value::object(), set = Value::object();
    r.set("op", Value::string("editPack"));
    r.set("pack", Value::string(banks[(size_t)bank].pack));
    set.set("owner", Value::string("own"));
    r.set("set", std::move(set));
    if (!packWrite({std::move(r)}, err)) return false;
    rescan(true);
    return true;
}

int Library::number(const std::vector<Ref>& list, int bank, int index) const {
    for (size_t k = 0; k < list.size(); ++k)
        if (list[k].bank == bank && list[k].index == index) return (int)k + 1;
    return 0;
}

} // namespace fsvr
