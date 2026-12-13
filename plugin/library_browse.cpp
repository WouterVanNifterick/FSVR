#include "library_browse.h"

namespace fsvr {

using synp::json::Value;

const BrowseFilter kBrowseFilters[9] = {
    {"browse.f.fseq", "feature:fseq"},         {"browse.f.formant", "feature:formant"},
    {"browse.f.unvoiced", "feature:unvoiced"}, {"browse.f.mono", "feature:mono"},
    {"browse.f.poly", "feature:poly"},         {"browse.f.bright", "character:Bright"},
    {"browse.f.dark", "character:Dark"},       {"browse.f.fast", "character:Fast"},
    {"browse.f.slow", "character:Slow"},
};

const char* const kMarkNames[8] = {"", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple"};

LibraryLink::~LibraryLink() {
    if (lib_) lib_->onEvent(nullptr);
}

bool LibraryLink::open(const synp::LibraryConfig& config, std::string& err) {
    lib_ = synp::Library::open(config, err);
    if (!lib_) return false;
    std::weak_ptr<Inbox> box = inbox_;
    lib_->onEvent([box](const Value& event) {
        const Value* name = event.get("event");
        // ready too: what was read while its first look ran was answered from the catalog as it stood then
        if (!name || (name->str() != "changed" && name->str() != "ready")) return;
        if (auto in = box.lock()) {
            std::lock_guard<std::mutex> g(in->m);
            in->changed = true;
        }
    });
    return true;
}

void LibraryLink::ask(const std::string& tag, Value request) {
    if (!lib_) return;
    int n;
    {
        std::lock_guard<std::mutex> g(inbox_->m);
        n = ++inbox_->asked[tag];
    }
    std::weak_ptr<Inbox> box = inbox_;
    lib_->call(std::move(request), [box, tag, n](Value answer) {
        auto in = box.lock();
        if (!in) return;
        std::lock_guard<std::mutex> g(in->m);
        if (in->asked[tag] == n) in->answers[tag] = {n, std::move(answer)};
    });
}

bool LibraryLink::take(const std::string& tag, Value& answer) {
    std::lock_guard<std::mutex> g(inbox_->m);
    auto it = inbox_->answers.find(tag);
    if (it == inbox_->answers.end()) return false;
    const bool newest = it->second.first == inbox_->asked[tag];
    if (newest) answer = std::move(it->second.second);
    inbox_->answers.erase(it);
    return newest;
}

bool LibraryLink::changed() {
    std::lock_guard<std::mutex> g(inbox_->m);
    const bool was = inbox_->changed;
    inbox_->changed = false;
    return was;
}

Value LibraryLink::now(Value request) {
    if (!lib_) return Value::object();
    return lib_->callNow(std::move(request));
}

Value BrowseQuery::value() const {
    Value q = Value::object();
    q.set("kind", Value::string(kind));
    q.set("entries", Value::boolean(true));
    if (!text.empty()) q.set("text", Value::string(text));
    if (scoped) q.set("keys", Value::strings(keys));
    if (!category.empty()) q.set("category", Value::string(category));
    if (starred) q.set("starred", Value::boolean(true));
    if (mark > 0) {
        Value marks = Value::array();
        marks.items.push_back(Value::number(mark));
        q.set("marks", std::move(marks));
    }
    q.set("junk", Value::string(junk));
    if (!tags.empty()) q.set("tags", Value::strings(tags));
    if (!userTags.empty()) q.set("userTags", Value::strings(userTags));
    return q;
}

} // namespace fsvr
