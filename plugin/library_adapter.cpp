#include "library_adapter.h"
#include "library.h"
#include "synp/synp.h"
#include <algorithm>

namespace fsvr {

int factoryVoice(int bank, int program) {
    program = std::clamp(program, 0, 127);
    if (bank == 2 || bank == 3) return (bank - 2) * 128 + program;
    if (bank >= 4 && bank <= 12) return 256 + (bank - 4) * 128 + program;
    return -1;
}

namespace {

constexpr size_t kBulkHead = 9, kBulkTail = 2;   // a native bulk: F0 43 0n 5E, its size, its address; its checksum, F7
constexpr size_t kPerformance = 400, kVoice = 608;

const uint8_t* dataOf(const Item& it, size_t size) {
    return it.address && it.syx.size() >= kBulkHead + size + kBulkTail ? it.data() : nullptr;
}

std::string trimmed(const std::string& s) {
    const size_t a = s.find_first_not_of(' '), e = s.find_last_not_of(' ');
    return a == std::string::npos ? std::string() : s.substr(a, e - a + 1);
}

struct Uses {
    bool fseq = false, formant = false, unvoiced = false, mono = false, poly = false;
};

void voiceUses(const FeatureFields& f, const uint8_t* v, Uses& u) {
    for (int op = 0; op < 8; ++op) {
        if (f.level[op].read(v) > 0 && f.form[op].read(v) == f.formant) u.formant = true;
        if (f.noise[op].read(v) > 0) u.formant = u.unvoiced = true;   // the unvoiced operators are formants too
    }
}

bool fseqSwitched(const FeatureFields& f, const uint8_t* v) {
    for (const Bits& b : f.fseqSwitch)
        if (b.read(v) > 0) return true;
    return false;
}

} // namespace

std::vector<std::string> featureTags(const FeatureFields& f, const Item& it, const std::vector<Item>& voices,
                                     const std::vector<Item>& presets) {
    Uses u;
    if (!f.ready()) return {};
    // The Data List's bulks: a performance at 10 or 11, a voice at 40 to 43 (a part's) or 51 (internal memory).
    const bool perf = it.address == 0x10 || it.address == 0x11, voice = (it.address >= 0x40 && it.address <= 0x43) || it.address == 0x51;
    if (const uint8_t* d = perf ? dataOf(it, kPerformance) : nullptr) {
        const uint8_t* voice[4] = {};
        bool plays[4] = {};
        for (int p = 0; p < 4; ++p) {
            const int bank = f.partBank[p].read(d);
            if (bank == f.bankOff || f.partRcv[p].read(d) == f.rcvOff) continue;
            plays[p] = true;
            (f.partPoly[p].read(d) == f.mono ? u.mono : u.poly) = true;
            const Item* v = nullptr;
            if (it.partVoice[p] >= 0 && it.partVoice[p] < (int)voices.size()) v = &voices[(size_t)it.partVoice[p]];
            else if (const int n = factoryVoice(bank, f.partProgram[p].read(d)); bank >= 2 && n >= 0 && n < (int)presets.size()) v = &presets[(size_t)n];
            if (v && (voice[p] = dataOf(*v, kVoice))) voiceUses(f, voice[p], u);
        }
        // Fseq Part is 1 in a performance nobody set it in, so the part says nothing until its voice uses the Fseq.
        const int part = f.fseqPart.read(d) - 1;
        u.fseq = part >= 0 && part < 4 && plays[part] && voice[part] && fseqSwitched(f, voice[part]);
    } else if (const uint8_t* v = voice ? dataOf(it, kVoice) : nullptr) {
        voiceUses(f, v, u);
        u.fseq = fseqSwitched(f, v);
    }
    std::vector<std::string> out;
    if (u.fseq) out.push_back("feature:fseq");
    if (u.formant) out.push_back("feature:formant");
    if (u.unvoiced) out.push_back("feature:unvoiced");
    if (u.mono) out.push_back("feature:mono");
    if (u.poly) out.push_back("feature:poly");
    return out;
}

namespace {

class Adapter final : public synp::Adapter {
public:
    Adapter(const FeatureFields& fields, std::shared_ptr<const std::vector<fsvr::Item>> presets, const std::vector<int>& categories,
            std::shared_ptr<const analysis::Store> analysed)
        : fields_(fields), presets_(std::move(presets)), analysed_(std::move(analysed)) {
        if (presets)
            for (size_t i = 0; i < presets->size() && i < categories.size(); ++i)
                if (categories[i] > 0 && categories[i] < 23 && !(*presets)[i].category)
                    listed_[synp::hashKey((*presets)[i].syx)] = categories[i];
    }
    std::string id() const override { return "fsvr"; }
    std::string version() const override { return "2" + (analysed_ ? "/" + analysed_->stamp() : std::string()); }
    std::vector<std::string> synths() const override { return {"fs1r", "dx7"}; }
    std::vector<std::string> extensions() const override { return {"syx", "fs1"}; }

    bool sniff(const std::string& name, const std::vector<uint8_t>& bytes, Sniffed& out) const override {
        (void)name;
        const Bank b = readPatches(bytes, "");
        const auto items = listed(b);
        if (items.empty()) return false;
        out.kind = items.size() == 1 ? kKinds[items[0].first] : "bank";
        out.synth = items[0].second->address ? "fs1r" : "dx7";
        return true;
    }

    // A bank's items a kind at a time, performances, voices, Fseqs, each numbered among its kind, as the bank
    // manager lists them (library_catalog.cpp's addBank).
    bool contents(const std::vector<uint8_t>& bytes, std::vector<Item>& out) const override {
        const Bank b = readPatches(bytes, "");
        const auto items = listed(b);
        if (items.empty()) return false;
        int n[3] = {0, 0, 0};
        for (auto& [k, at] : items) {
            const fsvr::Item& it = *at;
            const std::string kind = kKinds[k];
            Item one;
            one.name = trimmed(it.name);
            one.kind = kind;
            one.synth = it.address ? "fs1r" : "dx7";
            int cat = it.address ? it.category : 0;
            if (kind == "voice" && !cat)
                if (auto c = listed_.find(synp::hashKey(it.syx)); c != listed_.end()) cat = c->second;
            if (cat > 0 && cat < 23) {
                one.category = {synp::midiCategory(cat)};
                one.categoryNative = synp::kFs1rCodes[cat];
            }
            one.program = ++n[k];
            one.generated = featureTags(fields_, it, b.voices, presets_ ? *presets_ : kNone);
            if (analysed_) {
                const synp::json::Value a = analysed_->get(synp::hashKey(it.syx));
                if (analysis::current(&a))
                    for (auto& t : analysis::tagsIn(&a)) one.generated.push_back(t);
            }
            one.bytes = it.syx;
            out.push_back(std::move(one));
        }
        return true;
    }

private:
    FeatureFields fields_;
    std::shared_ptr<const std::vector<fsvr::Item>> presets_;
    std::shared_ptr<const analysis::Store> analysed_;
    inline static const std::vector<fsvr::Item> kNone;
    std::map<std::string, int> listed_;   // a DX preset voice's category, by its key

    static constexpr const char* kKinds[3] = {"performance", "voice", "fseq"};

    // A bank's items, each with its kind (0 a performance, 1 a voice, 2 an Fseq).
    static std::vector<std::pair<int, const fsvr::Item*>> listed(const Bank& b) {
        std::vector<std::pair<int, const fsvr::Item*>> out;
        for (auto& it : b.perfs)
            if (!it.ofVoice) out.push_back({0, &it});   // a voice's own performance is not in the file
        for (auto& it : b.voices) out.push_back({1, &it});
        for (auto& it : b.fseqs) out.push_back({2, &it});
        return out;
    }
};

} // namespace

std::shared_ptr<synp::Adapter> makeAdapter(const FeatureFields& fields, std::shared_ptr<const std::vector<Item>> presets,
                                           const std::vector<int>& categories, std::shared_ptr<const analysis::Store> analysed) {
    return std::make_shared<Adapter>(fields, std::move(presets), categories, std::move(analysed));
}

} // namespace fsvr
