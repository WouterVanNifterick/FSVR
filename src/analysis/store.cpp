#include "analysis/store.h"
#include "synp/synp.h"
#include <filesystem>
#include <fstream>
#include <iterator>

namespace fs = std::filesystem;

namespace fsvr::analysis {

synp::json::Value toJson(const Character& c) {
    using synp::json::Value;
    Value out = Value::object(), descriptors = Value::object();
    out.set("version", Value::number(kVersion));
    out.set("renderer", Value::string(kRenderer));
    descriptors.set("centroidHz", Value::number(c.centroidHz));
    descriptors.set("attackMs", Value::number(c.attackMs));
    if (c.silent) descriptors.set("silent", Value::boolean(true));
    out.set("descriptors", std::move(descriptors));
    out.set("tags", Value::strings(c.tags));
    return out;
}

bool current(const synp::json::Value* a) {
    if (!a || a->type != synp::json::Value::Object) return false;
    const synp::json::Value *v = a->get("version"), *r = a->get("renderer");
    return v && v->type == synp::json::Value::Number && v->n == kVersion && r && r->str() == kRenderer;
}

std::vector<std::string> tagsIn(const synp::json::Value* a) {
    const synp::json::Value* t = a && a->type == synp::json::Value::Object ? a->get("tags") : nullptr;
    return t ? t->stringList() : std::vector<std::string>{};
}

bool Store::load() {
    std::lock_guard<std::mutex> g(m_);
    items_.clear();
    readable_ = true;
    std::ifstream f(fs::u8path(path_), std::ios::binary);
    if (!f) return true;   // none yet
    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    synp::json::Value v;
    const synp::json::Value* items = synp::json::parse(bytes, v) ? v.get("items") : nullptr;
    if (!items || items->type != synp::json::Value::Object) return readable_ = false;
    for (auto& [key, a] : items->members)
        if (a.type == synp::json::Value::Object) items_[key] = a;
    stamp_ = synp::sha256(bytes.data(), bytes.size()).substr(0, 16);
    ++revision_;
    return true;
}

bool Store::save() {
    std::lock_guard<std::mutex> g(m_);
    if (!readable_ || path_.empty()) return false;
    synp::json::Value v = synp::json::Value::object(), items = synp::json::Value::object();
    v.set("schema", synp::json::Value::number(1));
    for (auto& [key, a] : items_) items.set(key, a);
    v.set("items", std::move(items));
    const std::string text = synp::json::stringify(v) + "\n";
    std::error_code ec;
    fs::create_directories(fs::u8path(path_).parent_path(), ec);
    const fs::path tmp = fs::u8path(path_ + ".tmp");
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.write(text.data(), (std::streamsize)text.size())) return false;
    }
    fs::rename(tmp, fs::u8path(path_), ec);
    if (ec) {
        fs::remove(tmp, ec);
        return false;
    }
    stamp_ = synp::sha256((const uint8_t*)text.data(), text.size()).substr(0, 16);
    return true;
}

bool Store::has(const std::string& key) const {
    std::lock_guard<std::mutex> g(m_);
    auto it = items_.find(key);
    return it != items_.end() && current(&it->second);
}

synp::json::Value Store::get(const std::string& key) const {
    std::lock_guard<std::mutex> g(m_);
    auto it = items_.find(key);
    return it == items_.end() ? synp::json::Value() : it->second;
}

void Store::set(const std::string& key, synp::json::Value analysis) {
    std::lock_guard<std::mutex> g(m_);
    items_[key] = std::move(analysis);
    ++revision_;
}

int Store::revision() const {
    std::lock_guard<std::mutex> g(m_);
    return revision_;
}

size_t Store::size() const {
    std::lock_guard<std::mutex> g(m_);
    return items_.size();
}

std::string Store::stamp() const {
    std::lock_guard<std::mutex> g(m_);
    return stamp_;
}

} // namespace fsvr::analysis
