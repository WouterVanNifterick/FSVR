// What a preset uses, read from its sysex, as synp's feature: tags (synp/spec/format.md, section 5).
#pragma once
#include "patchfiles/patchfiles.h"

namespace fsvr {

// fseq, formant, unvoiced, mono, poly. A performance has what its playing parts use: the voices that came with it, by
// Item::partVoice, else the presets, PrA to PrK one after another.
std::vector<std::string> featuresOf(const Item& it, const std::vector<Item>& voices, const std::vector<Item>& presets);

} // namespace fsvr
