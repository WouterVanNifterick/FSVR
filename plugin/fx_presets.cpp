// The Effects page's preset menus; see fx_presets.h.
#include "fx_presets.h"
#include <hollow/hollow.h>
#include "core/core.h"
#include <cctype>
#include <cstdlib>
#include <initializer_list>

namespace fsvr {

using hollow::Json;
using Entry = FxPresets::Entry;

const char* const FxPresets::kBlock[kBlocks] = {"ins", "var", "rev"};

namespace {

std::vector<int> words(const Json& j) {
    std::vector<int> v;
    for (auto& x : j.items) v.push_back((int)x.integer());
    return v;
}

// A name as one menu line: no line break, no '>' (a submenu), not read as a heading or a separator.
std::string line(std::string s) {
    for (char& c : s)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
        else if (c == '>') c = '-';
    while (!s.empty() && (s[0] == '#' || s[0] == ' ')) s.erase(0, 1);
    return s == "-" || s.empty() ? "(unnamed)" : s;
}

std::string list(const std::vector<int>& v) {
    std::string s = "[";
    for (size_t i = 0; i < v.size(); ++i) s += (i ? ", " : "") + std::to_string(v[i]);
    return s + "]";
}

// Entries side by side in memory, a list of them or one alone, and the number the first has in its menu.
struct Entries {
    const Entry* at;
    size_t n, first;
    Entries(const std::vector<Entry>& v, size_t first) : at(v.data()), n(v.size()), first(first) {}
    Entries(const Entry& e, size_t first) : at(&e), n(1), first(first) {}
};

// The menu's number of the first entry `match` takes, the one last applied before any other; -1 when none is.
template <class Match>
int firstMatch(std::initializer_list<Entries> lists, const std::string& applied, Match match) {
    for (const bool onlyApplied : {true, false}) {
        if (onlyApplied && applied.empty()) continue;
        for (const Entries& es : lists)
            for (size_t i = 0; i < es.n; ++i)
                if ((!onlyApplied || es.at[i].name == applied) && match(es.at[i].values)) return int(es.first + i);
    }
    return -1;
}

}  // namespace

int FxPresets::blockOf(const std::string& menu) {
    for (int b = 0; b < kBlocks; ++b)
        if (menu == kBlock[b]) return b;
    return menu == "section" ? kSection : -1;
}

bool FxPresets::load(const std::string& generated) {
    Json j;
    if (!hollow::parseJson(generated, j)) return false;
    for (auto& p : j["sectionParams"].items) sectionParams_.push_back(p.str());
    for (size_t i = 0; i < sectionParams_.size(); ++i) {   // "fx.ins.p3" is the insertion's slot 3; "fx.ins.pan" is none
        std::array<int, 2> s{-1, -1};
        for (int b = 0; b < kBlocks; ++b) {
            const std::string blk = std::string("fx.") + kBlock[b] + ".";
            const std::string& id = sectionParams_[i];
            if (id == blk + "type") sectionType_[b] = (int)i;
            else if (id.size() > blk.size() + 1 && id.compare(0, blk.size() + 1, blk + "p") == 0 && std::isdigit((unsigned char)id[blk.size() + 1]))
                s = {b, std::atoi(id.c_str() + blk.size() + 1) - 1};
        }
        sectionSlot_.push_back(s);
    }
    for (int b = 0; b < kBlocks; ++b)
        for (auto& t : j["blocks"][kBlock[b]].items) {
            Type ty;
            ty.name = t["name"].str();
            ty.used = (int)t["used"].integer();
            ty.init = {"Init", words(t["init"])};
            for (auto& e : t["presets"].items) ty.presets.push_back({e["name"].str(), words(e["values"]), e["effect"].str()});
            types_[b].push_back(std::move(ty));
        }
    for (auto& s : j["sections"].items) sections_.push_back({s["name"].str(), words(s["values"]), s["chain"].str()});
    for (int b = 0; b < kBlocks; ++b)
        if (sectionType_[b] < 0) return false;
    return types_[0].size() > 1;
}

const std::string& FxPresets::typeName(int block, int type) const {
    static const std::string none;
    return type >= 0 && type < types(block) ? types_[block][(size_t)type].name : none;
}

bool FxPresets::used(int block, int type, int slot) const {
    return type > 0 && type < types(block) && (types_[block][(size_t)type].used >> slot & 1);
}

// ---- the user's -----------------------------------------------------------------------------------------

std::vector<Entry>* FxPresets::userOf(int block, int type) {
    if (block == kSection) return &userSections_;
    return block >= 0 && block < kBlocks && type > 0 && type < types(block) ? &types_[block][(size_t)type].user : nullptr;
}

void FxPresets::loadUser(const std::string& json) {
    for (auto& ts : types_)
        for (auto& t : ts) t.user.clear();
    userSections_.clear();
    Json j;
    if (!hollow::parseJson(json, j)) return;
    for (int b = 0; b < kBlocks; ++b)
        for (auto& m : j[kBlock[b]].members)
            for (auto& t : types_[b])
                if (t.name == m.first)
                    for (auto& e : m.second.items)
                        if (e["values"].items.size() == 16) t.user.push_back({e["name"].str(), words(e["values"])});
    for (auto& e : j["sections"].items)
        if (e["values"].items.size() == sectionParams_.size()) userSections_.push_back({e["name"].str(), words(e["values"])});
}

std::string FxPresets::userJson() const {
    std::string s = "{";
    bool first = true;
    auto entries = [&](const std::vector<Entry>& es, const char* indent) {
        std::string t = "[";
        for (size_t i = 0; i < es.size(); ++i)
            t += std::string(i ? "," : "") + "\n" + indent + "{\"name\": " + hollow::jsonQuote(es[i].name) + ", \"values\": " + list(es[i].values) + "}";
        return t + "\n" + std::string(indent).substr(2) + "]";
    };
    for (int b = 0; b < kBlocks; ++b) {
        std::string blk;
        for (auto& t : types_[b])
            if (!t.user.empty()) blk += std::string(blk.empty() ? "" : ",") + "\n    " + hollow::jsonQuote(t.name) + ": " + entries(t.user, "      ");
        if (blk.empty()) continue;
        s += std::string(first ? "" : ",") + "\n  \"" + kBlock[b] + "\": {" + blk + "\n  }";
        first = false;
    }
    if (!userSections_.empty()) s += std::string(first ? "" : ",") + "\n  \"sections\": " + entries(userSections_, "    ");
    return s + "\n}\n";
}

void FxPresets::addUser(int block, int type, const std::string& name, const std::vector<int>& values) {
    std::vector<Entry>* es = userOf(block, type);
    if (!es) return;
    for (auto& e : *es)
        if (e.name == name) { e.values = values; return; }   // a name saved again is that preset, replaced
    es->push_back({name, values});
}

std::string FxPresets::deleteUser(int block, int type, int index) {
    std::vector<Entry>* es = userOf(block, type);
    if (!es || index < 0 || index >= (int)es->size()) return "";
    const std::string name = (*es)[(size_t)index].name;
    es->erase(es->begin() + index);
    return name;
}

// ---- the menus ------------------------------------------------------------------------------------------

std::string FxPresets::menu(int block, int type) {
    std::vector<Entry>& cs = choices_[block];
    cs.clear();
    std::string m;
    auto add = [&](const std::string& text, const Entry& e) {
        m += text + "\n";
        cs.push_back(e);
    };
    const std::vector<Entry>* mine = userOf(block, type);
    if (block == kSection) {
        if (!mine->empty()) m += "#Mine\n";
        for (auto& e : *mine) add(line(e.name), e);
        if (!sections_.empty()) m += (mine->empty() ? "" : "-\n") + std::string("#From performances, by insertion type\n");
        for (auto& s : sections_) {
            const size_t a = s.group.find(" / ");
            add(line(s.group.substr(0, a)) + ">" + line(s.group.substr(a + 3)) + ">" + line(s.name), s);
        }
    } else {
        if (!mine) return "#No effect\n";
        const Type& t = types_[block][(size_t)type];
        add("Init (the FS1R's own)", t.init);
        // the Montage's presets under their effect's name: a heading each while they fit one column, else a submenu
        size_t effects = 0;
        for (size_t i = 0; i < t.presets.size(); ++i) effects += i == 0 || t.presets[i].group != t.presets[i - 1].group;
        const bool submenus = 1 + effects + t.presets.size() > kOneColumn;
        for (size_t i = 0; i < t.presets.size(); ++i) {
            const std::string effect = line(t.presets[i].group);
            if (!submenus && (i == 0 || t.presets[i].group != t.presets[i - 1].group)) m += "#" + effect + "\n";
            add((submenus ? effect + ">" : "") + line(t.presets[i].name), t.presets[i]);
        }
        if (!mine->empty()) m += "#Mine\n";
        for (auto& e : *mine) add(line(e.name), e);
    }
    // the commands: lines that set fxp.request rather than the menu's param, so the keys never step onto one
    const std::string blk = block == kSection ? "section" : kBlock[block];
    m += "-\n";
    m += std::string(block == kSection ? "Save the effects as..." : "Save as...") + "\tfxp.request=ask:" + blk + "\n";
    for (size_t i = 0; i < mine->size(); ++i) m += "Delete>" + line((*mine)[i].name) + "\tfxp.request=delete:" + blk + ":" + std::to_string(i) + "\n";
    return m;
}

const Entry* FxPresets::choice(int block, size_t n) const {
    return n < choices(block) ? &choices_[block][n] : nullptr;
}

// ---- naming what plays ----------------------------------------------------------------------------------

int FxPresets::find(int block, int type, const Words& w, const std::string& applied) const {
    if (type <= 0 || type >= types(block)) return -1;
    const Type& t = types_[block][(size_t)type];
    const auto same = [&](const std::vector<int>& v) {
        if (v.size() != 16) return false;
        for (int k = 0; k < 16; ++k)
            if (written(block, type, k) && w[(size_t)k] != v[(size_t)k]) return false;
        return true;
    };
    return firstMatch({{t.init, 0}, {t.user, 1 + t.presets.size()}, {t.presets, 1}}, applied, same);   // numbered as menu() lists them
}

// Alike in every byte the types they hold use: a slot the type has not got, or a send effect's Dry/Wet, is
// whatever the engine left there.
int FxPresets::findSection(const std::vector<int>& v, const std::string& applied) const {
    if (v.size() != sectionParams_.size()) return -1;
    std::vector<char> counts(v.size());
    for (size_t i = 0; i < v.size(); ++i) {
        const std::array<int, 2> s = sectionSlot_[i];
        counts[i] = s[0] < 0 || written(s[0], v[(size_t)sectionType_[s[0]]], s[1]);
    }
    const auto same = [&](const std::vector<int>& e) {
        if (e.size() != v.size()) return false;
        for (size_t i = 0; i < v.size(); ++i)
            if (counts[i] && v[i] != e[i]) return false;
        return true;
    };
    return firstMatch({{userSections_, 0}, {sections_, userSections_.size()}}, applied, same);   // numbered as menu() lists them
}

}  // namespace fsvr
