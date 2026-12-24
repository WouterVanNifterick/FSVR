// What the browser's right column says of a bank, from the pack.json of a folder or a sound pack (synp/spec/format.md, 7.1).
#pragma once
#include "patchfiles/patchfiles.h"
#include "synp/json.h"

namespace fsvr {

struct BankInfo {
    std::string title, text;
    std::string cover;   // a PNG's path, "" for none
};
BankInfo bankInfo(const Bank& b);
std::string joined(const synp::json::Value* list);   // its texts, a comma between them

} // namespace fsvr
