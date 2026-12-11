// analysis/store.h - where an analysis goes (analysis.h): into a .synp's meta.analysis when FSVR may write the file,
// else into analysis.json beside library-state.json, by the h: key of the item's sysex (synp::hashKey), for a .syx
// bank's items, the factory's and a read-only pack's. Both hold the same object, synp's format.md section 4:
//
//   { "version": 1, "renderer": "fsvr probe C4", "descriptors": { "centroidHz": 812, "attackMs": 4 },
//     "tags": ["character:Fast"] }
//
// with "silent": true among the descriptors of a probe that made no sound. analysis.json is
//
//   { "schema": 1, "items": { "h:0123456789abcdef": <analysis>, ... } }
#pragma once
#include "analysis/analysis.h"
#include "synp/json.h"
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace fsvr::analysis {

// A character as an analysis object, and whether an analysis object is FSVR's of this version (made again when not).
synp::json::Value toJson(const Character& c);
bool current(const synp::json::Value* analysis);
// Its generated tags: the strings of its "tags".
std::vector<std::string> tagsIn(const synp::json::Value* analysis);

// analysis.json, read once and written whole after each change. Safe to share between threads.
class Store {
public:
    explicit Store(std::string path = {}) : path_(std::move(path)) {}
    const std::string& path() const { return path_; }
    bool load();                                    // false when it is there and is no such file (it is then left as it is)
    bool save();                                    // written beside and moved over it
    bool has(const std::string& key) const;         // an analysis of this version for the key
    synp::json::Value get(const std::string& key) const;   // Null when none
    void set(const std::string& key, synp::json::Value analysis);
    int revision() const;                           // counts the changes, so a reader knows its copy is old
    size_t size() const;
    // What was last read or written, as 16 hex digits of its SHA-256 ("" for none): it changes when the file does,
    // and is the same in every process that reads it.
    std::string stamp() const;

private:
    std::string path_;
    mutable std::mutex m_;
    std::map<std::string, synp::json::Value> items_;
    bool readable_ = true;
    int revision_ = 0;
    std::string stamp_;
};

} // namespace fsvr::analysis
