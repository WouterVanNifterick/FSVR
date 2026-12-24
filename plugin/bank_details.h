// What a bank that is a folder says of itself, in its pack.json (synp's format.md, 7.1), and the sound pack made of it.
#pragma once
#include <string>

namespace fsvr {

struct BankDetails {
    std::string title, author, description, licence;   // author: the names, commas between them
    std::string cover;                                 // the picture's file name
};

BankDetails readBankDetails(const std::string& folder);
// Into pack.json, which keeps what else it says. A cover that is a path is a PNG to copy into the folder.
bool writeBankDetails(const std::string& folder, const BankDetails& d, std::string& err);
// The folder as a .synpack at file.
bool writeSoundPack(const std::string& folder, const std::string& file, std::string& err);

} // namespace fsvr
