// The browser's side of the patch library (synp/library.h): the library FSVR opens on its user folder and its
// built-in banks, the requests the browser makes of it, and the queries those carry, following synp's spec/browse.md
// (docs/editor.md, The browser). The library answers on its own thread; the processor's worker takes the answers.
#pragma once
#include "synp/json.h"
#include "synp/library.h"
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace fsvr {

// An open library and the answers waiting for the worker. A request is asked under a tag, and only the newest
// request of a tag is answered to the worker: a search typed over by the next key is dropped. Answers and events are
// kept in an inbox the library's thread shares, so one that comes after the processor has gone touches nothing of it.
class LibraryLink {
public:
    ~LibraryLink();
    bool open(const synp::LibraryConfig& config, std::string& err);
    bool isOpen() const { return lib_ != nullptr; }
    void ask(const std::string& tag, synp::json::Value request);
    // The newest answer to the tag's newest request, once; false while it has none.
    bool take(const std::string& tag, synp::json::Value& answer);
    // Whether the library said something it shows changed (its changed event, or ready once its first look is done)
    // since the last look.
    bool changed();
    // A request answered, waiting for it: for the worker's own writes (the user's state), which are quick.
    synp::json::Value now(synp::json::Value request);

private:
    struct Inbox {
        std::mutex m;
        std::map<std::string, int> asked;                                // the newest request of each tag
        std::map<std::string, std::pair<int, synp::json::Value>> answers;
        bool changed = false;
    };
    std::shared_ptr<Inbox> inbox_ = std::make_shared<Inbox>();
    std::shared_ptr<synp::Library> lib_;
};

// What the browser shows, as the library's query (spec/library.md, section 7): a kind, the search box's text, a bank
// (its items' keys) or every bank, a category, a view (starred, a colour mark, junk) and the filters' tags. Entries
// are listed, since a bank's items are its entries; with them, the kind leaves the banks' rows out.
struct BrowseQuery {
    std::string kind = "performance";       // performance, voice or fseq
    std::string text;
    bool scoped = false;                    // one bank's items, keys; else every bank's
    std::vector<std::string> keys;
    std::string category;                   // an FS1R category code (synp's kFs1rCodes), "" every one
    bool starred = false;
    int mark = 0;                           // 1..7 one colour's items, 0 any
    std::string junk = "hide";              // hide, show or only
    std::vector<std::string> tags;          // the filters': feature:fseq, character:Bright
    std::vector<std::string> userTags;      // the user's own tags an item must have
    synp::json::Value value() const;
};

// The browser's filters, in the order the page draws them: what each adds to the query's tags.
struct BrowseFilter {
    const char* param;   // its button's param, on while it filters
    const char* tag;
};
extern const BrowseFilter kBrowseFilters[9];

// The views the View list had past the categories (browse.category, before the Filters column took them as browse.show):
// Starred, the seven colour marks, Junk. A session that kept one is read into browse.show.
constexpr int kViewStarred = 30, kViewMark = 31, kViewJunk = 38;
// The colours' names, 1 to 7 (spec/browse.md 6).
extern const char* const kMarkNames[8];

} // namespace fsvr
