// How presets sound, measured from a note each: synp's character: tags (synp/spec/format.md, section 5), kept in a file by
// synp's key for the preset's sysex.
#pragma once
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

namespace fsvr {

using Loads = std::vector<std::pair<std::vector<uint8_t>, int>>;   // sysex, each with the part it goes to

// Bright or Dark, and Fast or Slow, of C4 held for 2 seconds; neither of a pair for a preset between them.
std::vector<std::string> characterOf(const Loads& loads);

// Sounds.json, which every instance writes to: read again whenever it changed. Safe to use from any thread.
class Sounds {
public:
    explicit Sounds(std::string path) : path_(std::move(path)) {}
    std::string stamp();   // another once the file changed, which it then reads
    bool has(const std::string& key);
    std::vector<std::string> tags(const std::string& key);
    void add(const std::map<std::string, std::vector<std::string>>& measured);

private:
    void read();
    std::string path_, stamp_;
    std::mutex m_;
    std::map<std::string, std::vector<std::string>> tags_;
};

} // namespace fsvr
