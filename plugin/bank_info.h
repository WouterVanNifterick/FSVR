// What the browser shows and edits of a bank: its pack as synp's library has it (LibrarySearch::pack).
#pragma once
#include "patchfiles/patchfiles.h"
#include "synp/json.h"

namespace fsvr {

struct BankInfo {
    std::string slug;                                  // the pack's name in the library, "" when it lists none
    std::string title, author, description, licence;   // author: the names, commas between them
    std::string cover;                                 // the picture's file name
    bool theirs = false;                               // another's pack, which an edit takes over
};
BankInfo bankInfo(const synp::json::Value& pack);
std::string coverPath(const std::vector<uint8_t>& png);   // a cover as a file to show, "" when it is not a PNG
// The library's request that writes these details, a cover that is a path being a PNG to copy; Null when it is not one.
synp::json::Value editBank(const BankInfo& d);

std::string countsOf(const Bank& b);                  // "2 performances\n1 voice\n"
std::string joined(const synp::json::Value* list);   // its texts, a comma between them

} // namespace fsvr
