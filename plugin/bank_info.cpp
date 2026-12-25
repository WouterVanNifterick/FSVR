#include "bank_info.h"
#include "library.h"
#include "synp/synp.h"
#include "synp/zip.h"
#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;
using synp::json::Value;

namespace fsvr {

std::string joined(const Value* list) {
    std::string out;
    if (list)
        for (auto& s : list->stringList()) out += (out.empty() ? "" : ", ") + s;
    return out;
}

BankInfo bankInfo(const Bank& b) {
    const fs::path at = fs::u8path(b.path);
    std::error_code ec;
    const bool folder = fs::is_directory(at, ec);
    std::vector<uint8_t> bytes;
    std::vector<synp::zip::Entry> files;   // a sound pack's, in the folder that holds its pack.json
    std::string root;
    if (!folder && at.extension() == ".synpack" && readFile(b.path, bytes) && synp::zip::read(bytes, files))
        for (auto& f : files)
            if (fs::u8path(f.name).filename() == "pack.json") root = f.name.substr(0, f.name.size() - 9);
    auto read = [&](const std::string& name) {
        if (folder) return readFile((at / fs::u8path(name)).u8string(), bytes);
        const auto f = std::find_if(files.begin(), files.end(), [&](const synp::zip::Entry& e) { return e.name == root + name; });
        if (f != files.end()) bytes = f->data;
        return f != files.end();
    };
    Value pack;
    if (!read("pack.json") || !synp::json::parse(bytes, pack)) pack = Value::object();
    auto text = [&](const char* key) { return pack.get(key) ? pack.get(key)->str() : std::string(); };

    BankInfo info{text("title"), "", ""};
    if (info.title.empty()) info.title = b.name;
    if (const std::string by = joined(pack.get("creators")); !by.empty()) info.text = "by " + by + "\n";
    auto count = [&](size_t n, const char* what) {
        if (n) info.text += std::to_string(n) + " " + what + (n == 1 ? "\n" : "s\n");
    };
    count((size_t)std::count_if(b.perfs.begin(), b.perfs.end(), [](const Item& it) { return !it.ofVoice; }), "performance");
    count(b.voices.size(), "voice");
    count(b.fseqs.size(), "Fseq");
    for (const char* key : {"description", "licence"})
        if (!text(key).empty()) info.text += "\n" + text(key) + "\n";

    const std::string image = fs::u8path(text("image")).filename().u8string();   // beside pack.json, wherever it says
    if (fs::u8path(image).extension() == ".png" && read(image)) {
        if (folder) return info.cover = (at / fs::u8path(image)).u8string(), info;
        info.cover = (fs::temp_directory_path(ec) / ("fsvr-" + synp::hashKey(bytes).substr(2) + ".png")).u8string();
        if (!fs::exists(fs::u8path(info.cover), ec)) writeFile(info.cover, bytes);
    }
    return info;
}

} // namespace fsvr
