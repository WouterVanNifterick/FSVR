// One patch as a file: a .synp (src/patchfiles/synp.h), the patch library's file that the FS1x editor reads and
// writes too. It is a zip that holds
//
//   meta.json              what the sysex cannot say: its uid, creators, description, tags, categories, where it
//                          came from, and the payload list, which names the files below and what each holds
//   data/performance.syx   the sysex that loads it, a file for each thing, as an FS1R takes them: the performance,
//   data/voice-<n>.syx     the voice of each part it plays, sent to that part, and its Fseq; a voice and its
//   data/fseq.syx          Fseq as data/voice.syx and data/fseq.syx
//   patch.syx              or all of it in one file: a voice or an Fseq alone, a DX voice as a DX7 takes it
//
// and whatever another writer puts beside them, kept as it was. The name and the category are the sysex's own,
// and meta.json repeats them so the file can be read without knowing the FS1R's bytes. Nothing in it points at
// another file, so one file is one whole patch wherever it is copied. A save that would not change the file's
// content (synp::holds) writes nothing. An .fsvr, the proof of concept's file, is read as the same thing, and
// written as a .synp when FSVR edits it.
#pragma once
#include "patchfiles/patchfiles.h"
#include "synp/synp.h"
#include <cstdint>
#include <string>
#include <vector>

namespace fsvr {

constexpr const char* kPatchMeta = "meta.json";
constexpr const char* kPatchExt = ".synp";   // what FSVR writes; an .fsvr reads the same

struct PatchFile {
    std::string kind;        // "performance", "voice" or "fseq"
    std::string name;
    int category = 0;        // the FS1R's category byte, 0 for none
    Meta meta;
    std::vector<uint8_t> syx;
    std::string modified;    // the day to say it was changed, 2026-12-10; empty leaves meta.json's as it is
    // Everything as read, which this version writes back: meta.json's members, and the zip's other entries.
    synp::Patch file;
    std::string content;     // the file's content hash as read (synp::content), "" for one that is no zip or folder
    bool noSysex = false;    // a patch file that read, holding no sysex: another synth's (an FS1x-only sound)
};

// False when the file is no patch file, or holds no sysex (then noSysex says so). One with no meta.json reads, with
// nothing said about it.
bool readPatchFile(const std::vector<uint8_t>& file, PatchFile& out);
bool patchFileOf(synp::Patch p, PatchFile& out);   // the same from a patch read already (a folder's entries)
// The patch as written: meta.json from what p says over what was read, and a uid given once; and its zip, deflated.
synp::Patch patchOf(const PatchFile& p);
std::vector<uint8_t> writePatchFile(const PatchFile& p);
// Whether the file holds p's content already: saving p over it would change nothing, so it is not written.
bool holdsPatch(const std::vector<uint8_t>& file, const PatchFile& p);
// The sysex split as data/*.syx, a file for each thing it holds, in the order they are sent, each with every message
// of its thing and what it holds: for a performance, the performance, the voice of each part it plays and its Fseq;
// for a voice with its Fseq, the two. Empty, so that it stays patch.syx, for one voice or one Fseq alone, or a stream
// of anything but the FS1R's bulk dumps to its edit buffers, each thing once.
struct SplitFile {
    std::string file, holds;
    std::vector<uint8_t> syx;
};
std::vector<SplitFile> splitSysex(const std::vector<uint8_t>& syx);
// What a patch file's sysex holds as meta.json's contents lists it, as the FS1x editor lists it: for a file of one
// performance and the voices it plays, the voice of each part it plays (a part Bank Off or receiving nothing plays
// none; "" for a voice not in the file), with the part, 1 to 4, then its Fseq; for any other FS1R file every
// performance, voice and Fseq, a kind at a time. A file of DX voices lists nothing.
struct Content {
    const char* kind;
    std::string name;
    int part = 0;                  // 1 to 4, 0 for none
    const Item* item = nullptr;    // the item in the bank, when it is there
};
std::vector<Content> contentsOf(const Bank& b);
synp::json::Value contentsJson(const Bank& b);
// The item that is the patch itself: the performance of a file of one, or the one voice or Fseq a file holds. An
// item's key in the user's state (library.h) is the patch's when it is this one, else that of its place in contents.
const Item* patchItem(const Bank& b);

// "DX7, Fseq" to its tags and back: split at commas, trimmed, the empty ones dropped, each once. Creators the same.
std::vector<std::string> splitTags(const std::string& s);
std::string joinTags(const std::vector<std::string>& tags);
std::string today();   // 2026-12-10, the local day

} // namespace fsvr
