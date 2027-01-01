#include "library.h"
#include "patchfile.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <mutex>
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

const Item* internal(const Bank* b, std::vector<Item> Bank::*list, int n) {
    if (!b) return nullptr;
    const std::vector<Item>& items = b->*list;
    for (auto& it : items)
        if (it.number == n) return &it;
    return n >= 0 && n < (int)items.size() ? &items[(size_t)n] : nullptr;
}

void numberByPlace(Bank& b) {
    for (auto kind : kLists)
        for (size_t i = 0; i < (b.*kind).size(); ++i) (b.*kind)[i].program = (int)i + 1;
}

void tieInternals(Bank& b) {
    for (Item& perf : b.perfs)
        for (int p = 0; p < 4; ++p) {
            const uint8_t* q = perf.data() + 192 + 52 * p;
            const Item* v = q[1] == 1 && perf.partVoice[p] < 0 ? internal(&b, &Bank::voices, q[2]) : nullptr;
            if (v) perf.partVoice[p] = (int)(v - b.voices.data());
        }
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

Library::Library() {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)   // read once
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

// Names as a file manager sorts them: 2 before 10, and either case.
static bool before(const std::string& a, const std::string& b) {
    const char *p = a.c_str(), *q = b.c_str();
    while (*p && *q) {
        long long x = std::tolower((unsigned char)*p), y = std::tolower((unsigned char)*q);
        char *pe = nullptr, *qe = nullptr;
        const bool numbers = std::isdigit((unsigned char)*p) && std::isdigit((unsigned char)*q);
        if (numbers) { x = std::strtoll(p, &pe, 10); y = std::strtoll(q, &qe, 10); }
        if (x != y) return x < y;
        p = numbers ? pe : p + 1;
        q = numbers ? qe : q + 1;
    }
    return !*p && *q;
}

static bool isPack(const fs::path& file) { return lower(file.extension().u8string()) == ".synpack"; }

bool isRaw(const std::string& file) {
    const std::string ext = lower(fs::u8path(file).extension().u8string());
    return ext == ".syx" || ext == ".fs1";
}

// A sound pack's files, named from the folder its pack.json is in: its patches, each a folder of the zip or a .synp in
// it, and the rest.
struct Pack {
    std::map<std::string, synp::Patch> patches;
    Files files;
    std::string title() const {
        synp::json::Value v;
        const synp::json::Value* title = synp::json::parse(files.at("pack.json"), v) ? v.get("title") : nullptr;
        return title ? title->s : "";
    }
};

static bool readPack(const std::vector<uint8_t>& zip, Pack& out) {
    std::vector<synp::zip::Entry> entries;
    if (!synp::zip::read(zip, entries)) return false;
    size_t root = std::string::npos;
    for (auto& e : entries)
        if (fs::u8path(e.name).filename() == "pack.json") root = std::min(root, e.name.size() - 9);
    if (root == std::string::npos) return false;
    std::map<std::string, std::vector<synp::zip::Entry>> folders;
    bool raw = false;
    std::string why;
    synp::Patch p;
    for (auto& e : entries) {
        const std::string name = e.name.substr(std::min(root, e.name.size()));
        const size_t patch = lower(name).find(".synp/");
        if (patch != std::string::npos) folders[name.substr(0, patch + 5)].push_back({name.substr(patch + 6), std::move(e.data)});
        else if (lower(fs::u8path(name).extension().u8string()) != ".synp") raw |= isRaw(name), out.files[name] = std::move(e.data);
        else if (synp::read(e.data, p, why)) out.patches[name] = std::move(p);
    }
    for (auto& [name, files] : folders)
        if (synp::fromEntries(std::move(files), p, why)) out.patches[name] = std::move(p);
    return raw || !out.patches.empty();
}

// A bank's patch file: in its folder, or out of its pack.
struct PatchEntry {
    fs::directory_entry file;   // as the folder lists it: its size and time without opening it
    std::shared_ptr<const synp::Patch> packed;
    const fs::path& path() const { return file.path(); }
    bool read(synp::Patch& p) const {
        std::vector<uint8_t> raw;
        std::string why;
        if (packed) p = *packed;
        return packed || (readFile(path().u8string(), raw) && synp::read(raw, p, why));
    }
};

// A folder's patch files.
static std::vector<PatchEntry> patchFiles(const fs::path& folder) {
    std::vector<PatchEntry> out;
    std::error_code ec;
    for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec))
        if (lower(it->path().extension().u8string()) == ".synp") out.push_back({*it, nullptr});
    return out;
}

// Puts a file's items after a bank's, as if their sysex were one, which is as long as size says.
static void join(Bank& all, Bank b, const std::string& path, const std::string& kind, size_t size) {
    const size_t start = all.files.empty() ? 0 : all.files.back().end;
    const int voices = (int)all.voices.size(), fseqs = (int)all.fseqs.size();
    for (auto list : kLists)
        for (Item& it : b.*list) {
            it.at += start;
            it.amemAt += start;
            for (int& v : it.partVoice) if (v >= 0) v += voices;
            if (it.fseq >= 0) it.fseq += fseqs;
            (all.*list).push_back(std::move(it));
        }
    all.files.push_back({path, kind, start + size});
}

// As in a .syx, a voice has a performance of its own only in a bank without any.
static void dropMade(Bank& b) {
    auto made = [](const Item& it) { return it.ofVoice; };
    if (!std::all_of(b.perfs.begin(), b.perfs.end(), made)) b.perfs.erase(std::remove_if(b.perfs.begin(), b.perfs.end(), made), b.perfs.end());
}

// The bank of some patch files, by name.
static Bank bankOfPatches(std::vector<PatchEntry> entries, std::string& error) {
    std::sort(entries.begin(), entries.end(), [](const PatchEntry& a, const PatchEntry& b) { return before(a.path().stem().u8string(), b.path().stem().u8string()); });
    Bank all;
    std::vector<std::pair<std::string, std::string>> patches;   // each file's name and kind
    for (auto& f : entries) {
        synp::Patch p;
        if (!f.read(p)) {
            if (error.empty()) error = "Cannot read " + f.path().u8string();
            continue;
        }
        const auto riff = riffOf(p);
        const std::vector<uint8_t> syx = synp::sysex(p);
        Bank b = readPatches(syx, "");   // empty for another synth's patch
        // The patch itself: its performance, or else its voice or Fseq, and the performance made for that voice.
        const int file = (int)all.files.size() + 1;
        if (b.perfs.empty() || b.perfs[0].ofVoice)
            if (auto& items = b.voices.empty() ? b.fseqs : b.voices; !items.empty()) items[0].program = file;
        if (!b.perfs.empty()) b.perfs[0].program = file;
        const std::string uid = p.text("uid");
        int entry = 0;   // of what the file holds: the first stands for the file
        for (auto kind : kLists)
            for (Item& it : b.*kind) {
                it.riff = riff;
                if (!uid.empty() && !it.ofVoice) it.key = synp::uidKey(uid, entry ? entry : -1), ++entry;
            }
        join(all, std::move(b), f.path().u8string(), p.text("kind"), syx.size());
        patches.push_back({f.path().filename().u8string(), all.files.back().kind});
    }
    const std::vector<int> programs = synp::programNumbers(patches);
    for (auto kind : kLists)
        for (Item& it : all.*kind)
            if (it.program) it.program = programs[(size_t)it.program - 1];
    dropMade(all);
    return all;
}

static Bank readFolder(const fs::path& folder, std::string& error) {
    Bank b = bankOfPatches(patchFiles(folder), error);
    b.name = folder.filename().u8string();
    b.path = folder.u8string();
    b.folder = true;
    return b;
}

// The categories in a pack's items.json, by <file>#<n>: a DX voice's sysex has no room for one.
static std::map<std::string, int> categoriesOf(const Files& files) {
    std::map<std::string, int> out;
    if (synp::json::Value about; files.count("items.json") && synp::json::parse(files.at("items.json"), about))
        for (auto& [entry, says] : about.members)
            if (const synp::json::Value* c = says.get("categoryNative")) out[entry] = std::max(0, synp::fs1rCategory(c->str()));
    return out;
}

// The bank of a pack's raw files, each read alone, so none plays another's internal voices. Every folder of them is a
// section, its presets a page of programs of their own, unless one holds more than a page or a kind also lies in none.
static Bank bankOfRaw(const Files& files) {
    std::vector<std::string> names, folders = {""};
    std::map<std::pair<size_t, int>, std::string> pictures;   // by section and kind
    for (auto& f : files)
        if (isRaw(f.first)) names.push_back(f.first);
    std::sort(names.begin(), names.end(), before);
    const auto categories = categoriesOf(files);
    Bank all;
    for (auto& name : names) {
        Bank b = readPatches(files.at(name), "");
        tieInternals(b);
        const auto first = std::count_if(b.perfs.begin(), b.perfs.end(), [](const Item& it) { return !it.ofVoice; });   // a file's performances are counted first
        for (size_t n = 0; n < b.voices.size() && !categories.empty(); ++n)
            if (const auto c = categories.find(name + "#" + std::to_string((size_t)first + n)); c != categories.end() && !b.voices[n].address) b.voices[n].category = c->second;
        const std::string folder = fs::u8path(name).parent_path().generic_u8string();
        const size_t section = (size_t)(std::find(folders.begin(), folders.end(), folder) - folders.begin());
        if (section == folders.size()) folders.push_back(folder);
        for (auto kind : kLists)
            for (Item& it : b.*kind) it.program = (int)section;
        const std::string picture = fs::u8path(name).replace_extension(".png").generic_u8string();   // a file's own, for its presets alone
        for (int kind = 0; kind < 3; ++kind)
            if (!(b.*kLists[kind]).empty() && files.count(picture)) pictures[{section, kind}] = picture;
        const size_t size = (b.rewrapped.empty() ? files.at(name) : b.rewrapped).size();
        join(all, std::move(b), name, "", size);
    }
    dropMade(all);
    bool paged = folders.size() > 1;
    for (auto kind : kLists) {
        std::vector<size_t> held(folders.size());
        for (Item& it : all.*kind) ++held[(size_t)it.program];
        paged = paged && (!held[0] || held[0] == (all.*kind).size()) && *std::max_element(held.begin(), held.end()) <= 128;
    }
    if (!paged) {
        numberByPlace(all);
        return all;
    }
    for (auto kind : kLists) {
        std::vector<int> held(folders.size());
        for (Item& it : all.*kind) {
            const int section = it.program;
            it.program = std::max(section - 1, 0) * 128 + ++held[(size_t)section];
        }
    }
    for (size_t k = 1; k < folders.size(); ++k) {
        const std::string place = std::to_string(k) + " ";   // a number there to sort it: "2 Popular"
        all.sections.push_back(folders[k].rfind(place, 0) == 0 ? folders[k].substr(place.size()) : folders[k]);
        for (int kind = 0; kind < 3; ++kind) {
            const auto own = pictures.find({k, kind});
            const auto cover = files.find(own == pictures.end() ? folders[k] + "/cover.png" : own->second);
            all.covers[kind].push_back(cover == files.end() ? nullptr : std::make_shared<const std::vector<uint8_t>>(cover->second));
        }
    }
    return all;
}

// A pack's bank: its patches, and after them its raw files.
static Bank bankOfPack(Pack& pack, const fs::path& at, std::string& error) {
    std::vector<PatchEntry> patches;
    std::error_code ec;
    for (auto& [name, p] : pack.patches) patches.push_back({fs::directory_entry(at / fs::u8path(name), ec), std::make_shared<const synp::Patch>(std::move(p))});
    Bank raw = bankOfRaw(pack.files);
    if (patches.empty()) return raw;
    Bank all = bankOfPatches(std::move(patches), error);
    if (raw.empty()) return all;
    for (auto kind : kLists) {
        int last = 0;
        for (Item& it : all.*kind) last = std::max(last, it.program);
        for (Item& it : raw.*kind) it.program = ++last;
    }
    const size_t size = raw.files.back().end;
    join(all, std::move(raw), at.u8string(), "", size);
    dropMade(all);
    return all;
}

Bank readPack(const std::vector<uint8_t>& zip, const std::string& name, Files& files) {
    Pack pack;
    Bank b;
    std::string error;
    if (readPack(zip, pack)) b = bankOfPack(pack, fs::path(), error);
    b.name = name;
    files = std::move(pack.files);
    return b;
}

std::string packTitle(const std::vector<uint8_t>& zip) {
    Pack pack;
    return readPack(zip, pack) ? pack.title() : "";
}

// A pack's bank, read once for every instance until its file, as stamp tells it, changes.
static Bank packBank(const fs::path& file, const std::string& stamp, std::string& error) {
    static std::mutex m;
    static std::map<std::string, std::pair<std::string, Bank>> read;
    std::lock_guard<std::mutex> g(m);
    auto& [was, bank] = read[file.u8string()];
    if (was != stamp) {
        was = stamp;
        bank = {};
        std::vector<uint8_t> zip;
        if (Pack pack; readFile(file.u8string(), zip) && readPack(zip, pack)) bank = bankOfPack(pack, file, error);
        bank.name = file.stem().u8string();
        bank.path = file.u8string();
    }
    return bank;
}

bool Library::rescan(bool force) {
    std::vector<fs::path> files;
    std::string stamp;
    std::error_code ec;
    error.clear();
    for (fs::directory_iterator it(fs::u8path(dir), ec), end; !ec && it != end; it.increment(ec)) {
        const std::string name = it->path().filename().u8string(), ext = lower(it->path().extension().u8string());
        if (it->is_directory(ec) ? name[0] == '.' || name == "Deleted" : !it->is_regular_file(ec) || (ext != ".syx" && ext != ".fs1" && ext != ".synpack")) continue;   // an .fs1 is a performance and its four voices
        files.push_back(it->path());
    }
    if (ec && ec != std::errc::no_such_file_or_directory) error = unreadable(dir, ec);   // no folder yet is an empty library
    std::sort(files.begin(), files.end(), [](const fs::path& a, const fs::path& b) { return lower(a.stem().u8string()) < lower(b.stem().u8string()); });
    auto look = [&](const fs::directory_entry& f) {
        const std::string one = f.path().u8string() + "|" + std::to_string(f.file_size(ec)) + "|" + std::to_string((long long)f.last_write_time(ec).time_since_epoch().count()) + "\n";
        stamp += one;
        return one;
    };
    std::vector<std::pair<fs::path, std::string>> packs;   // and their stamps
    for (auto& f : files) {
        const std::string one = look(fs::directory_entry(f, ec));
        if (isPack(f)) packs.push_back({f, one});
        else for (auto& p : patchFiles(f)) look(p.file);
    }
    if (!force && stamp == stamp_) return false;
    stamp_ = stamp;
    banks = builtin;
    for (auto& [f, one] : packs)
        if (Bank b = packBank(f, one, error); !b.files.empty()) banks.push_back(std::move(b));
        else if (error.empty()) error = "Cannot read " + f.u8string();
    own = (int)banks.size();
    for (auto& f : files) {
        if (isPack(f)) continue;
        if (fs::is_directory(f, ec)) { banks.push_back(readFolder(f, error)); continue; }
        std::vector<uint8_t> bytes;
        if (!readFile(f.u8string(), bytes)) {
            if (error.empty()) error = "Cannot read " + f.u8string();
            continue;
        }
        Bank b = readPatches(bytes, f.stem().u8string());
        if (b.empty()) continue;
        b.path = f.u8string();
        numberByPlace(b);
        banks.push_back(std::move(b));
    }
    perfs.clear();
    voices.clear();
    fseqs.clear();
    for (int j = 0; j < (int)banks.size(); ++j) {
        const int k = (j + own) % (int)banks.size();   // the user's, then the built-in ones and the packs
        for (int i = 0; i < (int)banks[(size_t)k].perfs.size(); ++i) perfs.push_back({k, i});
        for (int i = 0; i < (int)banks[(size_t)k].voices.size(); ++i) voices.push_back({k, i});
        for (int i = 0; i < (int)banks[(size_t)k].fseqs.size(); ++i) fseqs.push_back({k, i});
    }
    return true;
}

// A path in folder for a file of this name, or "name 2" ... when that is taken.
static fs::path newPath(const fs::path& folder, std::string stem, const std::string& ext) {
    for (char& c : stem)
        if (std::strchr("<>:\"/\\|?*", c) || (unsigned char)c < 32) c = '_';
    if (stem.empty()) stem = "Bank";
    std::error_code ec;
    fs::path path = folder / fs::u8path(stem + ext);
    for (int k = 2; fs::exists(path, ec); ++k) path = folder / fs::u8path(stem + " " + std::to_string(k) + ext);
    return path;
}

int Library::bankOf(const std::string& path) const {
    std::error_code ec;
    for (int k = 0; k < (int)banks.size(); ++k)
        if (fs::equivalent(fs::u8path(banks[(size_t)k].path), fs::u8path(path), ec)) return k;
    return -1;
}

int Library::add(const std::string& name, const std::vector<uint8_t>& bytes, std::string& err, const std::string& ext) {
    const std::string path = newPath(fs::u8path(dir), name, ext).u8string();
    if (!writeFile(path, bytes)) {
        err = "cannot write " + path;
        return -1;
    }
    rescan(true);
    const int k = bankOf(path);
    if (k < 0) err = error.empty() ? "cannot find " + path + " after writing it" : error;   // written, but the folder cannot be read back
    return k;
}

int Library::addFolder(const std::string& name, const std::vector<std::pair<std::string, std::vector<uint8_t>>>& presets, std::string& err) {
    const fs::path folder = newPath(fs::u8path(dir), name, "");
    for (auto& [file, syx] : presets) {
        PatchFile p;
        setSysex(p, syx);
        if (writeFile(newPath(folder, file, ".synp").u8string(), writePatchFile(p))) continue;
        std::error_code ec;
        err = "Cannot write in " + folder.u8string();
        fs::remove_all(folder, ec);
        return -1;
    }
    rescan(true);
    return bankOf(folder.u8string());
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
    if (Pack pack; isPack(fs::u8path(path)) && readPack(bytes, pack)) {   // as it is, named after its title
        const std::string title = pack.title();
        return add(title.empty() ? fs::u8path(path).stem().u8string() : title, bytes, err, ".synpack");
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
    return add(fs::u8path(path).stem().u8string(), kept, err);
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
std::vector<int> Library::importAll(const std::vector<std::string>& paths, std::string& err, Report* report, const std::string& name) {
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
        if (std::string e; isPack(fs::u8path(path))) {
            if (const int k = import(path, e, report); k >= 0) made.push_back(banks[(size_t)k].path);
            else fail(e);
            continue;
        }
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

static bool moveTo(const fs::path& folder, const std::string& path, std::string& err) {
    const fs::path from = fs::u8path(path), ext = from.extension();
    std::error_code ec;
    fs::create_directories(folder, ec);
    fs::rename(from, newPath(folder, from.stem().u8string(), ext.u8string()), ec);
    if (ec) err = "Cannot move " + path + ": " + ec.message();
    return !ec;
}

// The edits put into b, the bytes of path.
static bool putIn(std::vector<Library::Splice> edits, std::vector<uint8_t>& b, const std::string& path, std::string& err) {
    std::sort(edits.begin(), edits.end(), [](const auto& x, const auto& y) { return x.at > y.at; });   // back to front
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
    return true;
}

// The name for a new patch's file: in a bank that has program numbers, or nothing yet, the first free one leads it.
static std::string numberedName(const std::vector<Bank::File>& files, const PatchFile& p) {
    bool numbers = files.empty(), taken[1000] = {};
    for (auto& f : files) {
        const int n = synp::programNumber(fs::u8path(f.path).filename().u8string());
        if (n < 1) continue;
        numbers = true;
        if (f.kind == p.kind) taken[n] = true;
    }
    const int n = (int)(std::find(taken + 1, std::end(taken), false) - taken);
    return numbers && n < 1000 ? std::to_string(1000 + n).substr(1) + " " + p.name : p.name;
}

static void putDetails(synp::Patch& file, const Library::Details& d) {
    for (auto& [name, value] : d.set.members) {
        if (value.type == synp::json::Value::Array ? value.items.empty() : value.str().empty()) file.meta.erase(name);
        else file.meta.set(name, value);
    }
    if (d.gone.empty() && d.added.empty()) return;
    std::vector<std::string> tags = file.list("tags");
    for (auto& t : d.gone) tags.erase(std::remove(tags.begin(), tags.end(), t), tags.end());
    for (auto& t : d.added)
        if (std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t);
    if (tags.empty()) file.meta.erase("tags");
    else file.meta.set("tags", synp::json::Value::strings(tags));
}

static bool spliceFolder(const Bank& b, const std::vector<Library::Splice>& edits, const std::vector<Library::Note>& notes, const fs::path& deleted, std::string& err) {
    auto write = [&](const std::string& path, const PatchFile& p) {
        if (writeFile(path, writePatchFile(p))) return true;
        err = "Cannot write " + path;
        return false;
    };
    size_t start = 0;
    for (auto& f : b.files) {
        std::vector<Library::Splice> own;
        for (auto e : edits)
            if (e.len && e.at >= start && e.at < f.end) { e.at -= start; own.push_back(e); }
        std::vector<const Library::Details*> said;
        for (auto& n : notes)
            if (n.at >= start && n.at < f.end) said.push_back(&n.details);
        start = f.end;
        if (own.empty() && said.empty()) continue;
        std::vector<uint8_t> raw;
        PatchFile p;
        if (!readFile(f.path, raw) || !readPatchFile(raw, p)) { err = "Cannot read " + f.path; return false; }
        std::vector<uint8_t> syx = p.syx;
        if (!putIn(own, syx, f.path, err)) return false;
        if (readPatches(syx, "").empty()) {
            if (!moveTo(deleted, f.path, err)) return false;
            continue;
        }
        setSysex(p, syx);
        for (auto* d : said) putDetails(p.file, *d);
        if (!write(f.path, p)) return false;
    }
    std::vector<Bank::File> files = b.files;
    for (auto& e : edits) {
        if (e.len) continue;
        PatchFile p;
        setSysex(p, e.bytes);
        const std::string path = newPath(fs::u8path(b.path), numberedName(files, p), ".synp").u8string();
        if (!write(path, p)) return false;
        files.push_back({path, p.kind, 0});
    }
    return true;
}

synp::json::Value Library::meta(int bank, size_t at) const {
    if (bank < 0 || bank >= (int)banks.size()) return {};
    for (auto& f : banks[(size_t)bank].files) {
        if (at >= f.end) continue;
        std::vector<uint8_t> raw;
        PatchFile p;
        return readFile(f.path, raw) && readPatchFile(raw, p) ? p.file.meta : synp::json::Value();
    }
    return {};
}

bool Library::splice(int bank, const std::vector<Splice>& edits, std::string& err, bool look, const std::vector<Note>& notes) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].readonly()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    const bool ok = spliceFolder(banks[(size_t)bank], edits, notes, fs::u8path(dir) / "Deleted", err);
    if (look) rescan(true);
    return ok;
}

bool Library::remove(int bank, std::string& err) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].path.empty()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    if (!moveTo(fs::u8path(dir) / "Deleted", banks[(size_t)bank].path, err)) return false;
    rescan(true);
    return true;
}

bool Library::unpack(int bank, std::string& err, std::string& path) {
    if (bank < 0 || bank >= (int)banks.size() || !isPack(fs::u8path(banks[(size_t)bank].path))) return false;
    const fs::path file = fs::u8path(banks[(size_t)bank].path), folder = newPath(fs::u8path(dir), file.stem().u8string(), "");
    std::vector<uint8_t> zip;
    Pack pack;
    std::error_code ec;
    if (!readFile(file.u8string(), zip) || !readPack(zip, pack)) { err = "Cannot read " + file.u8string(); return false; }
    if (std::any_of(pack.files.begin(), pack.files.end(), [](auto& f) { return isRaw(f.first); })) {
        err = "\"" + banks[(size_t)bank].name + "\" holds SysEx files, so it stays a pack";
        return false;
    }
    bool ok = true;
    for (auto& [name, p] : pack.patches) ok = ok && writeFile(newPath(folder, fs::u8path(name).stem().u8string(), ".synp").u8string(), synp::write(p));
    for (auto& [name, bytes] : pack.files)
        if (name != "index.json" && fs::u8path(name).filename() == fs::u8path(name)) ok = ok && writeFile((folder / fs::u8path(name)).u8string(), bytes);
    if (!ok) {
        err = "Cannot write in " + folder.u8string();
        fs::remove_all(folder, ec);
        return false;
    }
    path = folder.u8string();
    return remove(bank, err);
}

bool Library::rename(int bank, const std::string& name, std::string& err, std::string* path) {
    if (bank < 0 || bank >= (int)banks.size()) return false;
    if (banks[(size_t)bank].path.empty()) { err = "\"" + banks[(size_t)bank].name + "\" is read only"; return false; }
    const fs::path from = fs::u8path(banks[(size_t)bank].path);
    std::error_code ec;
    const std::string ext = fs::is_directory(from, ec) ? "" : isPack(from) ? ".synpack" : ".syx";
    // Only the case changing keeps the name as it is; anything else is made unique like a new bank's.
    const fs::path to = lower(banks[(size_t)bank].name) == lower(name) ? fs::u8path(dir) / fs::u8path(name + ext) : newPath(fs::u8path(dir), name, ext);
    fs::rename(from, to, ec);
    if (ec) { err = "Cannot rename " + from.u8string() + ": " + ec.message(); return false; }
    if (path) *path = to.u8string();
    rescan(true);
    return true;
}

std::vector<std::string> sections(const Bank& b, std::vector<Item> Bank::*list) {
    int last = 0;
    for (const Item& it : b.*list) last = std::max(last, it.program);
    std::vector<std::string> out;
    for (int from = 1; last > 128 && from <= last; from += 128) {
        const int to = std::min(from + 127, last);
        out.push_back(out.size() < b.sections.size() ? b.sections[out.size()] : std::to_string(from) + (to > from ? "-" + std::to_string(to) : ""));
    }
    return out;
}

std::string bankRow(const Bank& b, const std::string& section) {
    std::error_code ec;
    const fs::path at = fs::u8path(b.path);
    const char* kind = b.path.empty() ? "\t\t\t" : lower(at.extension().u8string()) == ".synpack" ? "\tPack\t\t" : fs::is_directory(at, ec) ? "\t\tBank\t" : "\t\t\tSysEx";
    return (section.empty() ? b.name : "  " + section) + kind + "\t" + b.name + (b.readonly() ? "\t(read only)\t!" + b.name + " is read only" : "\t\t" + b.name) + "\n";
}

int Library::number(const std::vector<Ref>& list, int bank, int index) const {
    for (size_t k = 0; k < list.size(); ++k)
        if (list[k].bank == bank && list[k].index == index) return (int)k + 1;
    return 0;
}

} // namespace fsvr
