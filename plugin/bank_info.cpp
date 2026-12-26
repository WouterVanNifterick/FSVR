#include "bank_info.h"
#include "library.h"
#include "library_search.h"
#include "synp/synp.h"
#include <algorithm>
#include <filesystem>

namespace fs = std::filesystem;
using synp::json::Value;

namespace fsvr {

static bool isPng(const std::vector<uint8_t>& bytes) {
    const std::string head = "\x89PNG";
    return bytes.size() >= head.size() && std::equal(head.begin(), head.end(), (const char*)bytes.data());
}

std::string joined(const Value* list) {
    std::string out;
    if (list)
        for (auto& s : list->stringList()) out += (out.empty() ? "" : ", ") + s;
    return out;
}

std::string countsOf(const Bank& b) {
    std::string out;
    auto count = [&](size_t n, const char* what) {
        if (n) out += std::to_string(n) + " " + what + (n == 1 ? "\n" : "s\n");
    };
    count((size_t)std::count_if(b.perfs.begin(), b.perfs.end(), [](const Item& it) { return !it.ofVoice; }), "performance");
    count(b.voices.size(), "voice");
    count(b.fseqs.size(), "Fseq");
    return out;
}

BankInfo bankInfo(const Value& answer) {
    const Value *pack = answer.get("pack"), *cover = answer.get("cover");
    if (!pack) return {};
    auto text = [&](const char* key) { return pack->get(key) ? pack->get(key)->str() : std::string(); };
    return {text("slug"), text("title"), joined(pack->get("creators")), text("description"), text("licence"),
            cover ? cover->get("file")->str() : "", text("reason") == "owner"};
}

std::string coverPath(const Value& answer) {
    const Value* cover = answer.get("cover");
    if (!cover || !isPng(cover->get("bytes")->bytes)) return "";
    const std::vector<uint8_t>& png = cover->get("bytes")->bytes;
    std::error_code ec;
    const fs::path file = fs::temp_directory_path(ec) / ("fsvr-" + synp::hashKey(png).substr(2) + ".png");
    if (!fs::exists(file, ec)) writeFile(file.u8string(), png);
    return file.u8string();
}

Value editBank(const BankInfo& d) {
    Value set = Value::object(), remove = Value::array(), creators = Value::array();
    for (size_t a = 0; a < d.author.size();) {
        const size_t e = std::min(d.author.find(',', a), d.author.size()), from = d.author.find_first_not_of(' ', a);
        if (from < e) creators.items.push_back(Value::string(d.author.substr(from, e - from)));
        a = e + 1;
    }
    auto put = [&](const char* key, bool empty, Value v) {
        if (empty) remove.items.push_back(Value::string(key));
        else set.set(key, std::move(v));
    };
    put("title", d.title.empty(), Value::string(d.title));
    put("creators", creators.items.empty(), creators);
    put("description", d.description.empty(), Value::string(d.description));
    put("licence", d.licence.empty(), Value::string(d.licence));
    Value request = valueOf({{"op", Value::string("editPack")}, {"pack", Value::string(d.slug)}, {"set", set}, {"remove", remove}});
    if (fs::u8path(d.cover).is_absolute()) {
        std::vector<uint8_t> png;
        if (!readFile(d.cover, png) || !isPng(png)) return Value();
        request.set("cover", valueOf({{"file", Value::string("cover.png")}, {"bytes", Value::binary(std::move(png))}}));
    }
    return request;
}

} // namespace fsvr
