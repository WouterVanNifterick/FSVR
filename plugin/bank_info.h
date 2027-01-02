// What the browser shows and edits of a bank: its pack as synp's library has it (LibrarySearch::pack); and of its
// presets, what their patch files say besides the sysex.
#pragma once
#include "patchfiles/patchfiles.h"
#include "synp/json.h"
#include <string>
#include <vector>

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
std::vector<std::string> splitAtCommas(const std::string& line);   // and back, each once

struct PresetInfo {
    static constexpr const char* kMembers[3] = {"creators", "description", "licence"};   // of meta.json
    std::string text[3];                  // each as a field shows it: the creators with commas between them
    bool various[3] = {};                 // several presets differ there, and text is empty
    std::vector<std::string> tags;        // those every preset has
    bool variousTags = false;             // some have others
};
PresetInfo presetInfo(const std::vector<const synp::json::Value*>& metas);   // of one preset or several, null for one that says nothing
synp::json::Value memberOf(int field, const std::string& text);              // a field's text as its member of meta.json

} // namespace fsvr
