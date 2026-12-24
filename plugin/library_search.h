// The browser's search and its stars, both synp's library's (synp/cpp, spec/library.md): a catalog in SQLite of every
// preset in the library folder and the built-in banks, with its tags, author and notes, and the stars, in
// library-state.json beside it.
#pragma once
#include "patchfiles/patchfiles.h"
#include "synp/json.h"
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

namespace synp { class Library; }

namespace fsvr {

class Sounds;

class LibrarySearch {
public:
    ~LibrarySearch();   // sends the last change first
    // userData is the folder of the catalog and the stars, folder the user's banks, builtin the plug-in's own files by name.
    bool open(const std::string& userData, const std::string& folder, std::map<std::string, std::vector<uint8_t>> builtin, std::shared_ptr<Sounds> sounds,
              std::string& err);
    // Keeps the presets a query finds (synp's catalog.md, section 3) under a name; none for a query that is Null.
    void find(const std::string& name, synp::json::Value query);
    bool found(const std::string& name, const std::string& key) const;
    // A request that puts a preset among those found under a name, or takes it out.
    void change(synp::json::Value request, const std::string& name, const std::string& key, bool in);
    // Any other request of synp's library (spec/library.md, sections 7 and 8); done gets the answer in a later poll.
    void call(synp::json::Value request, std::function<void(const synp::json::Value&)> done);
    // Takes in what the library answered since the last poll: true when something else is found, or the library changed.
    bool poll();
    // How often the library changed: what a call got is then to be asked again.
    int changes() const { return changes_; }

private:
    struct Inbox;
    struct Query {
        synp::json::Value query;
        int asked = 0;       // the last request, the only one whose answer counts
        bool fresh = false;  // not answered yet
        std::set<std::string> keys, coming;
    };
    void ask(const std::string& name, size_t offset = 0);
    std::shared_ptr<synp::Library> lib_;
    std::shared_ptr<Inbox> inbox_;
    std::map<std::string, Query> queries_;
    bool wrote_ = false, news_ = false;
    int changes_ = 0;
};

} // namespace fsvr
