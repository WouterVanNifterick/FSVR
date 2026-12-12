// The bank manager's data: banks of performances, voices and Fseqs. The factory set is one bank, built into
// the plug-in; the user's library is a folder shared by every instance. A bank in it is a folder of patch
// files (patchfile.h), one patch a file, and folders nest; a folder in the library's own is a pack, which its
// pack.json describes. A .syx file beside them is a bank too, as every bank was before, and a .synpack (a pack
// zipped) is a pack of read-only banks. Nothing here knows how the engine stores a patch: an item is the sysex
// that loads it.
#pragma once
#include "patchfile.h"
#include "patchfiles/patchfiles.h"   // Item, Bank and readPatches, which reads every file the library takes
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <utility>
#include <vector>

namespace fsvr {

// A bulk's F0..F7 with a new address and its checksum redone (a voice bound for a given part).
std::vector<uint8_t> readdress(const std::vector<uint8_t>& syx, int ah, int am, int al);
// An item's sysex with a new name (cut to the format's length), or a new category byte (a DX voice has
// none: unchanged), its checksum redone. A VMEM voice's is its whole VMEM, the name written in its slot.
std::vector<uint8_t> renamed(const Item& it, const std::string& name);
std::vector<uint8_t> recategorized(const Item& it, int category);
int nameLength(const Item& it);   // 12 a performance, 10 a voice, 8 an Fseq
// One FS1R native bulk: F0 43 00 5E bc bc ah am al <data> cs F7.
std::vector<uint8_t> bulk(int ah, int am, int al, const uint8_t* data, size_t size);
// An item's key in the user's state (synp.h): u:<uid> for a patch file's patch (patchItem), u:<uid>/<n> for the
// n-th entry of its contents (contentsOf), h:<its sysex's SHA-256, 16 digits> for anything else (a factory preset,
// a .syx bank's, a file with no uid). Worked out once an item.
std::string itemKey(const Item& it);

extern const char* const kCategories[23];   // the Data List's names, "--" first

// The most patches a bank becomes a folder of files for. A merged DX7 .syx can hold 40,000 voices, and that
// many files in one folder is no library: such a bank stays one .syx.
constexpr size_t kFolderPatches = 1024;

// The user library: <Documents>/FSVR/Library (FSVR_LIBRARY overrides it). Its folders by name, each a bank of
// the patch files in it, with the folders inside it under it; and its own .syx files (and .fs1, which other
// editors write: one performance and its four voices, sysex as a .syx is), each a bank.
class Library {
public:
    Library();
    std::string dir;
    // New banks are folders of patch files. FSVR_LIBRARY_FORMAT=syx keeps them one .syx each, as they were.
    bool patchFiles = true;
    // The read-only banks built into the plug-in, set before the first rescan: they lead banks, ahead of the
    // folder's, and their items are numbered after the user's, so a U number already saved keeps its preset.
    std::vector<Bank> builtin;
    std::vector<Bank> banks;
    struct Ref { int bank, index; };
    struct Patch;   // one patch of a bank, on its way into a file
    std::vector<Ref> perfs, voices, fseqs;   // every item, the folder's banks first: U1, U2 ...
    // How many read-only banks lead banks: the built-in ones, then the pack files' (rescan puts them there).
    int readOnlyBanks() const {
        int n = 0;
        while (n < (int)banks.size() && banks[(size_t)n].readonly()) ++n;
        return n;
    }
    // Each pack's manifest as read (pack.json, else collection.json or the proof of concept's bank.json, as
    // schema 2), by its folder's or its .synpack's path.
    std::map<std::string, synp::json::Value> packs;
    // By a folder bank's path, the patch files in it that hold no sysex: another synth's (an FS1x-only sound), which
    // FSVR does not list. A folder of nothing else is no bank, but its count is kept here.
    std::map<std::string, int> others;
    // Keys of the user's state (itemKey) that an edit changed, from and to, for its owner to move what they held:
    // a patch file that had no uid given one as it is written again, a .syx bank's items in their new files.
    std::vector<std::pair<std::string, std::string>> rekeyed;
    // synp's library (LibraryLink::now): a pack file is written through it alone, which writes the file again whole
    // (library.md 8.5), FSVR writing no zip of its own; and its packs answer says which pack files may change. The
    // processor sets it once the library is open; without it every pack file's bank is read only.
    std::function<synp::json::Value(synp::json::Value)> synpCall;
    // Make It Mine: a third party's pack file taken over as the user's (editPack owner own), so that it may change.
    bool takeOver(int bank, std::string& err);
    // Reads the folder again when a file came, went or changed since the last look; true if it did.
    bool rescan(bool force = false);
    // What the last look found: every file's path, size and time, so it changes when one of them does.
    const std::string& stamp() const { return stamp_; }
    // A patch file of a folder bank as the last look read it, by its path in Bank::files: what it says (its sysex
    // aside), its own items, counted in its own sysex, and that sysex. All null for a path it did not read.
    struct FileRead {
        const PatchFile* file = nullptr;
        const Bank* bank = nullptr;
        const std::vector<uint8_t>* stream = nullptr;
    };
    FileRead fileRead(const std::string& path) const;
    // Why the last look could not read the folder or one of its files, for the status line; empty when it could.
    std::string error;
    // Copies a file into the folder as a new bank named after it ("Name", "Name 2" ...) and rescans: a .syx
    // or a .synpack as it is, anything else as the sysex it was read as. The new bank's index, or -1 (err says why: "Nothing
    // FSVR can read in <file>: <reason>"); report says what was skipped.
    int import(const std::string& path, std::string& err, Report* report = nullptr);
    // Several files as one new bank, named name or else after their folder, each performance keeping the voices and Fseq
    // that came with it. A file holding internal memory (an FS1R's dump, whose performances name their voices
    // by number) is a bank of its own, as import() makes it, since its numbers would meet another file's.
    // When every file reads on its own, the bank is a folder of banks instead: each file with several patches a
    // bank inside it, named after the file and under the folders it came in, and the files of one patch its own.
    // Otherwise the files are read as one stream, so a supplement in one pairs with the bank in the next. A file with no
    // FS1R performance (DX banks and their performances) is kept as it was, ahead of the rest; another
    // folder's such files make a bank of their own, since DX banks number per folder.
    // The new banks' indexes, the shared one first; err says what could not be read ("nothing FSVR can read in
    // <file> (<reason>)", or in how many files).
    std::vector<int> importAll(const std::vector<std::string>& paths, std::string& err, Report* report = nullptr, const std::string& name = "");
    // Writes bytes as a new bank called name (made unique the same way); its index, or -1. As patch files, each
    // performance takes the voices and the Fseq it plays into its own file, so no file needs another: those that
    // came with it, and those of the bank its Int parts name by number. source is the file they came from.
    int add(const std::string& name, const std::vector<uint8_t>& bytes, std::string& err, const std::string& source = "");
    // A .syx bank as a folder of patch files, its file moved to Deleted. The folder's index, or -1.
    int convert(int bank, std::string& err);
    // What a folder bank's file says about its patch, written into it.
    bool setMeta(int bank, int file, const Meta& meta, std::string& err);
    // The analyser's result (src/analysis/store.h's object) as a .synp's meta.analysis, the rest of the file as it
    // was; its modified day too, since no one edited the patch. False (err says why) for a path that is not a .synp
    // of a writable folder bank. The next rescan reads it.
    bool setAnalysis(const std::string& path, const synp::json::Value& analysis, std::string& err);
    // A picture (PNG, JPEG or SVG) as the cover of the pack a folder bank is in, the library's folder it is in: copied
    // in as cover.<ext>, its pack.json's image naming it (a pack.json written from the manifest it had, when it had
    // none). False (err says why) for a bank not in such a folder, and a picture of another kind.
    bool setCover(int bank, const std::string& picture, std::string& err);
    // A bank and the banks in the folders under it, in the library's order.
    std::vector<int> under(int bank) const;
    int bankOf(const std::string& path) const;
    // Edits a bank's file in place (a built-in bank refuses, as remove() and rename() do): each (at, len) range of it becomes the bytes given. A bank left with
    // nothing in it goes the way remove() sends it. False (err says why) when it cannot be written.
    // A folder's bytes are its files' sysex one after the other, so an edit lands in the file its range is in:
    // that file is written again, takes its patch's new name, or goes to Deleted when nothing is left of it.
    // Bytes past the end are new files.
    struct Splice { size_t at, len; std::vector<uint8_t> bytes; };
    bool splice(int bank, std::vector<Splice> edits, std::string& err);
    // A bank's file or folder moves into the library's Deleted folder, out of the library but not lost.
    bool remove(int bank, std::string& err);
    bool rename(int bank, const std::string& name, std::string& err, std::string* path = nullptr);   // its file or folder, so its name
    const Item* perf(int n) const { return n >= 1 && n <= (int)perfs.size() ? &banks[perfs[n - 1].bank].perfs[perfs[n - 1].index] : nullptr; }
    const Item* voice(int n) const { return n >= 1 && n <= (int)voices.size() ? &banks[voices[n - 1].bank].voices[voices[n - 1].index] : nullptr; }
    const Item* fseq(int n) const { return n >= 1 && n <= (int)fseqs.size() ? &banks[fseqs[n - 1].bank].fseqs[fseqs[n - 1].index] : nullptr; }
    int number(const std::vector<Ref>& list, int bank, int index) const;   // U number of a bank's item, 0 if none
private:
    std::string stamp_;
    // Each patch file as last read, by its path, so a rescan reads only the files that changed.
    struct Read {
        std::string stamp;
        bool seen = false;
        PatchFile file;                  // without its sysex, which is stream
        std::vector<uint8_t> stream;
        Bank bank;
        bool other = false;              // it read, and holds no sysex (PatchFile::noSysex)
    };
    std::map<std::string, Read> read_;
    // A patch file read into b, after the files read before it (end: where their streams end).
    void readInto(Bank& b, size_t& end, const std::string& path, const std::string& stamp, const std::function<bool(PatchFile&)>& load);
    void readPack(const std::string& path, const std::string& stamp);   // a .synpack's folders as banks
    bool writePatch(const std::string& path, const PatchFile& f, std::string& err);   // a file, or a folder of its entries
    void giveUid(PatchFile& f, const Bank& b, int file);   // a file with no uid one, its items' keys in rekeyed
    std::string uniqueName(std::string stem, const std::string& in = "", const std::string& ext = ".syx") const;
    int addFolder(const std::string& name, const Bank& b, std::string& err, const std::string& source);
    bool writePatches(const std::string& folder, const std::vector<Patch>& patches, const std::string& source, bool numbered, std::string& err);
    bool spliceFolder(int bank, std::vector<Splice> edits, std::string& err);
    bool splicePack(int bank, std::vector<Splice> edits, std::string& err);   // spliceFolder's edits through synp's library
    void markPacks();                                                     // the pack files' banks' locked, reason, pack, section
    bool packWrite(std::vector<synp::json::Value> requests, std::string& err);   // one request, or a batch: one undo step
    std::vector<int> importEach(const std::vector<std::string>& paths, std::string& err, Report* report, const std::string& name);
};

// The files an import is given: each path, a folder's files walked through its subfolders in name order, hidden
// ones passed over. False when the folders hold more than kImportFiles (err says so), so a whole disk is refused.
constexpr size_t kImportFiles = 2000;
bool importPaths(const std::vector<std::string>& paths, std::vector<std::string>& files, std::string& err);

bool readFile(const std::string& utf8Path, std::vector<uint8_t>& out);
bool writeFile(const std::string& utf8Path, const std::vector<uint8_t>& bytes);

} // namespace fsvr
