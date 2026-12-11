#include "patchfile.h"
#include <algorithm>
#include <ctime>
#include <iterator>

namespace fsvr {

using synp::json::Value;

std::vector<std::string> splitTags(const std::string& s) {
    std::vector<std::string> tags;
    for (size_t a = 0; a <= s.size();) {
        const size_t e = std::min(s.find(',', a), s.size());
        size_t from = a, to = e;
        while (from < to && s[from] == ' ') ++from;
        while (to > from && s[to - 1] == ' ') --to;
        const std::string t = s.substr(from, to - from);
        if (!t.empty() && std::find(tags.begin(), tags.end(), t) == tags.end()) tags.push_back(t);
        a = e + 1;
    }
    return tags;
}

std::string joinTags(const std::vector<std::string>& tags) {
    std::string s;
    for (auto& t : tags) s += (s.empty() ? "" : ", ") + t;
    return s;
}

std::string today() {
    const std::time_t t = std::time(nullptr);
    std::tm tm{};
#ifdef _WIN32
    localtime_s(&tm, &t);
#else
    localtime_r(&t, &tm);
#endif
    char day[16];
    std::strftime(day, sizeof day, "%Y-%m-%d", &tm);
    return day;
}

bool patchFileOf(synp::Patch p, PatchFile& out) {
    out = PatchFile{};
    out.syx = synp::sysex(p);
    if (out.syx.empty()) {
        out.noSysex = true;
        return false;
    }
    out.kind = p.text("kind");
    out.name = p.text("name");
    out.category = std::max(0, synp::fs1rCategory(p.text("categoryNative")));
    out.meta.uid = p.text("uid");
    out.meta.creators = p.list("creators");
    out.meta.description = p.text("description");
    for (auto& t : p.list("tags"))
        if (!t.empty()) out.meta.tags.push_back(t);
    if (const Value* origin = p.meta.get("origin"); origin && origin->type == Value::Object) {
        if (const Value* f = origin->get("file")) out.meta.source = f->str();
        if (const Value* d = origin->get("imported")) out.meta.imported = d->str();
    }
    out.file = std::move(p);
    return true;
}

bool readPatchFile(const std::vector<uint8_t>& file, PatchFile& out) {
    synp::Patch p;
    std::string err;
    if (!synp::read(file, p, err)) {
        // Somebody else's meta.json beside a patch.syx: the sysex is read as the proof of concept read any zip with one.
        std::vector<synp::zip::Entry> entries;
        if (!synp::zip::is(file) || !synp::zip::read(file, entries)) return false;
        if (std::none_of(entries.begin(), entries.end(), [](const synp::zip::Entry& e) { return e.name == kPatchSysex; })) return false;
        p = synp::Patch{};
        p.meta.set("format", Value::string(synp::kFormat));
        p.meta.set("version", Value::number(0));
        p.meta.set("name", Value::string(""));
        for (auto& e : entries)
            if (e.name != kPatchMeta) p.put(e.name, std::move(e.data));
    }
    if (!patchFileOf(std::move(p), out)) return false;
    synp::fileContent(file, out.content);
    return true;
}

static std::string trimmedName(const std::string& s) {
    const size_t a = s.find_first_not_of(' '), e = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, e - a + 1);
}

// The performances a file holds, less those made for a voice of its own on every read, which are not in it.
static std::vector<const Item*> ownPerfs(const Bank& b) {
    std::vector<const Item*> out;
    for (auto& perf : b.perfs)
        if (!perf.ofVoice) out.push_back(&perf);
    return out;
}

// One performance and only the voices it plays on its parts.
static const Item* onePerformance(const Bank& b) {
    const std::vector<const Item*> perfs = ownPerfs(b);
    if (perfs.size() != 1) return nullptr;
    for (int v = 0; v < (int)b.voices.size(); ++v)
        if (std::find(std::begin(perfs[0]->partVoice), std::end(perfs[0]->partVoice), v) == std::end(perfs[0]->partVoice)) return nullptr;
    return perfs[0];
}

static bool dxOnly(const Bank& b) {
    return !b.voices.empty() && b.fseqs.empty() && ownPerfs(b).empty() && std::all_of(b.voices.begin(), b.voices.end(), [](const Item& it) { return !it.address; });
}

std::vector<Content> contentsOf(const Bank& b) {
    constexpr int kParts = 192, kPartSize = 52, kPartBank = 1, kPartChannel = 4, kBankOff = 0, kChannelOff = 0x7F;
    std::vector<Content> out;
    if (dxOnly(b)) return out;
    if (const Item* perf = onePerformance(b)) {
        for (int part = 0; part < 4; ++part) {
            const uint8_t* p = perf->data() + kParts + kPartSize * part;
            if (perf->syx.size() < 9 + kParts + kPartSize * 4 || p[kPartBank] == kBankOff || p[kPartChannel] == kChannelOff) continue;
            const int v = perf->partVoice[part];
            const Item* voice = v >= 0 && v < (int)b.voices.size() ? &b.voices[(size_t)v] : nullptr;
            out.push_back({"voice", voice ? trimmedName(voice->name) : std::string(), part + 1, voice});
        }
        if (perf->fseq >= 0 && perf->fseq < (int)b.fseqs.size()) out.push_back({"fseq", trimmedName(b.fseqs[(size_t)perf->fseq].name), 0, &b.fseqs[(size_t)perf->fseq]});
        return out;
    }
    for (const Item* perf : ownPerfs(b)) out.push_back({"performance", trimmedName(perf->name), 0, perf});
    for (auto& v : b.voices) out.push_back({"voice", trimmedName(v.name), 0, &v});
    for (auto& f : b.fseqs) out.push_back({"fseq", trimmedName(f.name), 0, &f});
    return out;
}

Value contentsJson(const Bank& b) {
    Value out = Value::array();
    for (auto& one : contentsOf(b)) {
        Value c = Value::object();
        c.set("kind", Value::string(one.kind));
        c.set("name", Value::string(one.name));
        if (one.part) c.set("part", Value::number(one.part));
        out.items.push_back(std::move(c));
    }
    return out;
}

const Item* patchItem(const Bank& b) {
    if (const Item* perf = onePerformance(b)) return perf;
    if (!ownPerfs(b).empty() || b.voices.size() + b.fseqs.size() != 1) return nullptr;
    return b.voices.empty() ? &b.fseqs[0] : &b.voices[0];
}

// Over meta.json as read, what FSVR knows: the members its sysex says, and those its editor edits. A member it
// has no name for stays as it was, and a writer's own spelling of one it knows (a category list that starts with
// the same main one) is kept.
synp::Patch patchOf(const PatchFile& p) {
    synp::Patch out = p.file;
    Value& m = out.meta;
    if (m.type != Value::Object) m = Value::object();
    const bool fresh = !m.get("format");   // a patch no file held before
    if (fresh) {
        m.set("format", Value::string(synp::kFormat));
        m.set("version", Value::number(synp::kVersion));
    }
    std::string uid = p.meta.uid.empty() ? out.text("uid") : p.meta.uid;
    if (uid.empty()) uid = synp::newUid();
    m.set("uid", Value::string(uid));
    m.set("name", Value::string(p.name));
    if (!p.kind.empty()) m.set("kind", Value::string(p.kind));
    const Bank b = readPatches(p.syx, "");
    const bool dx = !b.voices.empty() && b.fseqs.empty() && std::all_of(b.perfs.begin(), b.perfs.end(), [](const Item& it) { return it.ofVoice; }) &&
                    std::all_of(b.voices.begin(), b.voices.end(), [](const Item& it) { return !it.address; });
    m.set("synth", Value::string(dx ? "dx7" : "fs1r"));
    // The category list starts with the one the FS1R's category maps onto; the one the file's said before goes,
    // and any other a writer added stays after it.
    std::vector<std::string> categories = out.list("category");
    const int was = synp::fs1rCategory(out.text("categoryNative"));
    for (const int k : {was, p.category})
        if (k > 0 && k < 23) categories.erase(std::remove(categories.begin(), categories.end(), std::string(synp::midiCategory(k))), categories.end());
    if (p.category > 0 && p.category < 23) {
        categories.insert(categories.begin(), synp::midiCategory(p.category));
        m.set("categoryNative", Value::string(synp::kFs1rCodes[p.category]));
    } else {
        m.erase("categoryNative");
    }
    if (!categories.empty()) m.set("category", Value::strings(categories));
    else m.erase("category");
    auto text = [&](const char* key, const std::string& v) {
        if (v.empty()) m.erase(key);
        else m.set(key, Value::string(v));
    };
    auto list = [&](const char* key, const std::vector<std::string>& v) {
        if (v.empty()) m.erase(key);
        else m.set(key, Value::strings(v));
    };
    list("creators", p.meta.creators);
    text("description", p.meta.description);
    if (fresh) m.set("created", Value::string(today()));
    if (!p.modified.empty()) m.set("modified", Value::string(p.modified));
    list("tags", p.meta.tags);
    if (!p.meta.source.empty() || !p.meta.imported.empty()) {
        const Value* was = m.get("origin");
        Value origin = was && was->type == Value::Object ? *was : Value::object();
        if (!p.meta.source.empty()) origin.set("file", Value::string(p.meta.source));
        if (!p.meta.imported.empty()) origin.set("imported", Value::string(p.meta.imported));
        m.set("origin", std::move(origin));
    }
    const Value contents = contentsJson(b);
    if (!contents.items.empty()) m.set("contents", contents);
    else m.erase("contents");

    // The sysex: split as data/*.syx (splitSysex), or else patch.syx, holding what the patch is when that is one
    // voice or one Fseq. What the file kept as sysex before (patch.syx, data/*.syx, what its payload list names as
    // sysex) goes. The payload list is always written: the payloads it named, or the ones a reader found without
    // it, with these files in the first sysex one's place.
    std::vector<Value> before;
    if (const Value* listed = m.get("payload"); listed && listed->type == Value::Array) {
        before = listed->items;
    } else {
        for (auto& payload : synp::payloads(out)) {
            Value one = Value::object();
            one.set("file", Value::string(payload.file));
            one.set("type", Value::string(payload.type));
            before.push_back(std::move(one));
        }
    }
    auto isSysex = [](const Value& item) { const Value* type = item.get("type"); return type && type->type == Value::String && type->s == "sysex"; };
    std::vector<std::string> gone = {kPatchSysex};
    for (auto& item : before)
        if (const Value* file = item.get("file"); isSysex(item) && file && file->type == Value::String) gone.push_back(file->s);
    out.entries.erase(std::remove_if(out.entries.begin(), out.entries.end(),
                                     [&](const synp::zip::Entry& e) { return synp::isSplitSysex(e.name) || std::find(gone.begin(), gone.end(), e.name) != gone.end(); }),
                      out.entries.end());
    std::vector<Value> mine;
    auto payload = [&](const std::string& file, const std::string& holds) {
        Value one = Value::object();
        one.set("file", Value::string(file));
        one.set("type", Value::string("sysex"));
        if (!holds.empty()) one.set("holds", Value::strings({holds}));
        mine.push_back(std::move(one));
    };
    const std::vector<SplitFile> split = splitSysex(p.syx);
    if (split.empty()) {
        out.put(kPatchSysex, p.syx);
        payload(kPatchSysex, p.kind != "performance" && patchItem(b) ? p.kind : std::string());
    }
    for (auto& s : split) {
        out.put(s.file, s.syx);
        payload(s.file, s.holds);
    }
    Value payloads = Value::array();
    bool placed = false;
    for (auto& item : before) {
        if (!isSysex(item)) { payloads.items.push_back(item); continue; }
        if (!placed) payloads.items.insert(payloads.items.end(), mine.begin(), mine.end());
        placed = true;
    }
    if (!placed) payloads.items.insert(payloads.items.end(), mine.begin(), mine.end());
    m.set("payload", std::move(payloads));
    return out;
}

std::vector<SplitFile> splitSysex(const std::vector<uint8_t>& syx) {
    constexpr uint8_t kYamaha = 0x43, kFs1r = 0x5E;
    constexpr int kPerfBulk = 0x10, kVoiceBulk = 0x40, kFseqBulk = 0x60;   // the edit buffers' addresses
    std::vector<SplitFile> out;
    bool perf = false;
    int voices = 0;
    for (size_t at = 0; at < syx.size();) {
        const size_t end = (size_t)(std::find(syx.begin() + (long)at, syx.end(), (uint8_t)0xF7) - syx.begin());
        if (syx[at] != 0xF0 || end == syx.size() || end - at < 10 || syx[at + 1] != kYamaha || (syx[at + 2] & 0xF0) != 0 || syx[at + 3] != kFs1r) return {};
        const int address = syx[at + 6];
        SplitFile one;
        if (address == kPerfBulk) {
            one = {"data/performance.syx", "performance", {}};
            perf = true;
        } else if (address >= kVoiceBulk && address < kVoiceBulk + 4) {
            one = {"data/voice-" + std::to_string(address - kVoiceBulk + 1) + ".syx", "voice", {}};
            ++voices;
        } else if (address == kFseqBulk) {
            one = {"data/fseq.syx", "fseq", {}};
        } else {
            return {};
        }
        if (std::any_of(out.begin(), out.end(), [&](const SplitFile& f) { return f.file == one.file; })) return {};
        one.syx.assign(syx.begin() + (long)at, syx.begin() + (long)end + 1);
        out.push_back(std::move(one));
        at = end + 1;
    }
    if (!perf && out.size() < 2) return {};
    if (!perf && voices == 1)   // a voice, with its Fseq: the voice of a patch of one voice
        for (auto& f : out)
            if (f.holds == "voice") f.file = "data/voice.syx";
    return out;
}

std::vector<uint8_t> writePatchFile(const PatchFile& p) { return synp::write(patchOf(p)); }

bool holdsPatch(const std::vector<uint8_t>& file, const PatchFile& p) { return synp::holds(file, patchOf(p)); }

} // namespace fsvr
