// A note of a preset, on an engine beside the one that plays: what synp tells the preset's character: tags from
// (synp/character.h).
#pragma once
#include "patchfiles/patchfiles.h"
#include "synp/character.h"

namespace fsvr {

// What loads an item of a bank: its sysex, and behind a performance the voices and the Fseq it plays from that bank.
std::vector<uint8_t> loadsOf(const Item& it, const Bank& bank);

// Plays a performance or a voice, given as loadsOf or a .synp has it; factory holds the presets a performance names.
bool playNote(const Bank& factory, const synp::AnalyserItem& item, int key, int velocity, double seconds, synp::Sound& out);

} // namespace fsvr
