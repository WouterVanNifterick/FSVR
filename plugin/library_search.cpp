#include "library_search.h"
#include "preset_features.h"
#include "sounds.h"
#include "synp/library.h"
#include "synp/synp.h"
#include <mutex>
#include <utility>

namespace fsvr {

using synp::json::Value;

namespace {

constexpr size_t kPage = 10000;   // the most synp answers at once

// Tells synp what a .syx holds, item by item, as readPatches reads it.
class Adapter final : public synp::Adapter {
    std::vector<fsvr::Item> presets;   // the voices a performance plays from PrA to PrK
    std::shared_ptr<Sounds> sounds;

public:
    Adapter(const std::vector<uint8_t>& voices, std::shared_ptr<Sounds> s) : presets(readPatches(voices, "").voices), sounds(std::move(s)) {}
    std::string id() const override { return "fsvr"; }
    std::string version() const override { return "2/" + sounds->stamp(); }
    std::vector<std::string> synths() const override { return {"fs1r", "dx7"}; }
    std::vector<std::string> extensions() const override { return {"syx", "fs1"}; }

    bool sniff(const std::string&, const std::vector<uint8_t>& bytes, Sniffed& out) const override {
        std::vector<Item> items;
        if (!contents(bytes, items)) return false;
        out.kind = items.size() == 1 ? items[0].kind : "bank";
        out.synth = items[0].synth;
        return true;
    }

    bool contents(const std::vector<uint8_t>& bytes, std::vector<Item>& out) const override {
        const Bank b = readPatches(bytes, "");
        auto add = [&](const std::vector<fsvr::Item>& items, const char* kind) {
            for (auto& it : items) {
                if (it.ofVoice) continue;   // made for a voice, not in the file
                Item one;
                one.name = it.name;
                one.kind = kind;
                one.synth = it.address ? "fs1r" : "dx7";
                if (it.address && it.category > 0 && it.category < 23) {
                    one.category = {synp::midiCategory(it.category)};
                    one.categoryNative = synp::kFs1rCodes[it.category];
                }
                one.generated = featuresOf(it, b.voices, presets);
                for (auto& tag : sounds->tags(synp::hashKey(it.syx))) one.generated.push_back(tag);
                one.bytes = it.syx;
                out.push_back(std::move(one));
            }
        };
        add(b.perfs, "performance");
        add(b.voices, "voice");
        add(b.fseqs, "fseq");
        return !out.empty();
    }
};

} // namespace

// The library answers on its own thread, into here.
struct LibrarySearch::Inbox {
    std::mutex m;
    bool changed = false;   // something in the catalog or the stars did: ask again
    std::vector<std::function<void()>> answers;
};

LibrarySearch::~LibrarySearch() {
    if (!lib_) return;
    lib_->onEvent(nullptr);
    if (wrote_) lib_->callNow(Value::object());   // the library drops what still waits when it closes: this waits behind the change
}

bool LibrarySearch::open(const std::string& userData, const std::string& folder, std::map<std::string, std::vector<uint8_t>> builtin, std::shared_ptr<Sounds> sounds,
                         std::string& err) {
    synp::LibraryConfig c;
    c.userData = userData;
    c.builder = "FSVR";
    c.raw = {"syx", "fs1"};
    c.adapters = {std::make_shared<Adapter>(builtin["Yamaha FS1R/fs1r_presets.syx"], std::move(sounds))};
    synp::LibrarySource factory, user;
    factory.id = "factory";
    factory.root = "packs";
    for (auto& f : builtin) factory.files.push_back(f.first);
    factory.read = [builtin = std::move(builtin)](const std::string& name, std::vector<uint8_t>& out) {
        const auto f = builtin.find(name);
        if (f == builtin.end()) return false;
        out = f->second;
        return true;
    };
    user.id = "user";
    user.path = folder;
    user.writable = true;
    user.ignore = {"Deleted"};
    c.sources = {factory, user};
    inbox_ = std::make_shared<Inbox>();
    lib_ = synp::Library::open(c, err);
    if (!lib_) return false;
    lib_->onEvent([box = inbox_](const Value& e) {
        const Value* name = e.get("event");
        if (!name || (name->str() != "changed" && name->str() != "ready")) return;
        std::lock_guard<std::mutex> g(box->m);
        box->changed = true;
    });
    for (auto& q : queries_) ask(q.first);
    return true;
}

void LibrarySearch::call(Value request, std::function<void(const Value&)> done) {
    if (!lib_) return;
    lib_->call(std::move(request), [box = inbox_, done = std::move(done)](Value answer) {
        std::lock_guard<std::mutex> g(box->m);
        box->answers.push_back([done, answer = std::move(answer)] { done(answer); });
    });
}

void LibrarySearch::ask(const std::string& name, size_t offset) {
    Query& q = queries_[name];
    if (!offset) ++q.asked, q.coming.clear();
    if (q.query.type != Value::Object) return;
    Value request = Value::object();
    request.set("op", Value::string("search"));
    request.set("query", q.query);
    request.set("fold", Value::boolean(false));
    request.set("offset", Value::number((double)offset));
    request.set("limit", Value::number((double)kPage));
    call(std::move(request), [this, name, asked = q.asked, offset](const Value& answer) {
        Query& q = queries_[name];
        const Value* ok = answer.get("ok");
        const Value* rows = ok ? ok->get("rows") : nullptr;
        if (!rows || asked != q.asked) return;
        for (auto& row : rows->items) q.coming.insert(row.get("key")->str());
        if (rows->items.size() == kPage) return ask(name, offset + kPage);
        news_ |= q.fresh || q.coming != q.keys;
        q.fresh = false;
        q.keys = std::move(q.coming);
    });
}

void LibrarySearch::find(const std::string& name, Value query) {
    Query& q = queries_[name];
    if (query.type == Value::Object) query.set("entries", Value::boolean(true));
    q.query = std::move(query);
    q.keys.clear();
    q.fresh = true;
    ask(name);
}

bool LibrarySearch::found(const std::string& name, const std::string& key) const {
    const auto q = queries_.find(name);
    return q != queries_.end() && q->second.keys.count(key);
}

void LibrarySearch::change(Value request, const std::string& name, const std::string& key, bool in) {
    if (in) queries_[name].keys.insert(key);
    else queries_[name].keys.erase(key);
    call(std::move(request), [](const Value&) {});
    wrote_ = true;
    ask(name);
}

bool LibrarySearch::poll() {
    if (!lib_) return false;
    bool changed;
    std::vector<std::function<void()>> answers;
    {
        std::lock_guard<std::mutex> g(inbox_->m);
        changed = std::exchange(inbox_->changed, false);
        answers.swap(inbox_->answers);
    }
    if (changed) ++changes_, news_ = true;
    for (auto& a : answers) a();
    for (auto& [name, q] : queries_) {
        if (changed) ask(name);
        if (q.query.type != Value::Object) news_ |= std::exchange(q.fresh, false);
    }
    return std::exchange(news_, false);
}

} // namespace fsvr
