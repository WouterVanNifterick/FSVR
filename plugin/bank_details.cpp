#include "bank_details.h"
#include "library.h"
#include "synp/library.h"
#include "synp/synp.h"
#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;
using synp::json::Value;

namespace fsvr {

static Value manifestOf(const fs::path& folder) {
    std::vector<uint8_t> bytes;
    Value v;
    if (!readFile((folder / "pack.json").u8string(), bytes) || !synp::json::parse(bytes, v) || v.type != Value::Object) v = Value::object();
    return v;
}

BankDetails readBankDetails(const std::string& folder) {
    const Value v = manifestOf(fs::u8path(folder));
    auto text = [&](const char* key) { return v.get(key) ? v.get(key)->str() : std::string(); };
    BankDetails d{text("title"), "", text("description"), text("licence"), text("image")};
    if (d.title.empty()) d.title = fs::u8path(folder).filename().u8string();
    if (const Value* creators = v.get("creators"))
        for (auto& name : creators->stringList()) d.author += (d.author.empty() ? "" : ", ") + name;
    return d;
}

bool writeBankDetails(const std::string& folder, const BankDetails& d, std::string& err) {
    const fs::path at = fs::u8path(folder), cover = fs::u8path(d.cover);
    std::string image = d.cover;
    if (cover.is_absolute()) {
        std::vector<uint8_t> png;
        const std::string head = "\x89PNG";
        if (!readFile(d.cover, png) || png.size() < head.size() || !std::equal(head.begin(), head.end(), (const char*)png.data())) {
            err = cover.filename().u8string() + " is not a PNG";
            return false;
        }
        image = "cover.png";
        if (!writeFile((at / image).u8string(), png)) { err = "Cannot write in " + folder; return false; }
    }
    Value v = manifestOf(at), creators = Value::array();
    auto set = [&](const char* key, Value value, bool some) { some ? v.set(key, std::move(value)) : (void)v.erase(key); };
    for (size_t a = 0; a < d.author.size();) {
        const size_t e = std::min(d.author.find(',', a), d.author.size()), from = d.author.find_first_not_of(' ', a);
        if (from < e) creators.items.push_back(Value::string(d.author.substr(from, e - from)));
        a = e + 1;
    }
    if (!v.get("schema")) v.set("schema", Value::number(2));
    if (!v.get("id")) v.set("id", Value::string(synp::packId(at.filename().u8string())));
    if (!v.get("uid")) v.set("uid", Value::string(synp::newUid()));
    set("title", Value::string(d.title), !d.title.empty());
    set("description", Value::string(d.description), !d.description.empty());
    const bool some = !creators.items.empty();
    set("creators", std::move(creators), some);
    set("licence", Value::string(d.licence), !d.licence.empty());
    set("image", Value::string(image), !image.empty());
    const std::string text = synp::json::stringify(v) + "\n";
    if (writeFile((at / "pack.json").u8string(), {text.begin(), text.end()})) return true;
    err = "Cannot write in " + folder;
    return false;
}

bool writeSoundPack(const std::string& folder, const std::string& file, std::string& err) {
    synp::LibraryConfig c;   // synp's library, opened on this folder alone, makes the file and its index
    synp::LibrarySource source;
    source.id = "bank";
    source.path = folder;
    source.layout = "pack";
    c.userData = (fs::temp_directory_path() / fs::u8path("fsvr-" + synp::newUid())).u8string();
    c.watch = 0;
    c.sources = {source};
    std::vector<uint8_t> bytes;
    if (const auto lib = synp::Library::open(c, err)) {
        Value list = Value::object(), request = Value::object();
        list.set("op", Value::string("packs"));
        const Value packs = lib->callNow(list);
        const Value *ok = packs.get("ok"), *all = ok ? ok->get("packs") : nullptr;
        if (all && !all->items.empty()) {
            request.set("op", Value::string("export"));
            request.set("pack", *all->items[0].get("slug"));
            request.set("to", Value::string("synpack"));
            const Value made = lib->callNow(request);
            if (const Value* done = made.get("ok")) bytes = done->get("bytes")->bytes;
        }
    }
    std::error_code ec;
    fs::remove_all(fs::u8path(c.userData), ec);
    if (!bytes.empty() && writeFile(file, bytes)) return true;
    if (err.empty()) err = bytes.empty() ? "Cannot make a sound pack of " + folder : "Cannot write " + file;
    return false;
}

} // namespace fsvr
