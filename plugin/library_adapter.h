// FSVR's adapter for the patch library (synp/library.h, spec/library.md 11.1): how the library reads the files FSVR
// reads, .syx banks, .fs1 performances and a patch's SysEx, into items, each with its name, kind, category and the
// generated feature: tags of what it uses (synp's format.md, section 5), and the character: tags FSVR's analyser
// gave it (src/analysis, kept in analysis.json by the h: key of its sysex). It reads with readPatches, as the bank
// manager does, so an item's h: key is that of the sysex FSVR keeps (itemKey) and the user's state is one.
#pragma once
#include "analysis/store.h"
#include "synp/library.h"
#include "patchfiles/patchfiles.h"
#include <cstdint>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace fsvr {

// A field of a bulk's data: its offset, and the bits it takes (width 0: the whole byte).
struct Bits {
    int off = -1, shift = 0, width = 0;
    int read(const uint8_t* d) const { return off < 0 ? 0 : width ? d[off] >> shift & ((1 << width) - 1) : d[off]; }
};

// Where in a performance's and a voice's data the features are read from, and the values that mean off, mono and
// the formant form: what data/fs1r_sysex.json and the params say, which the processor reads (featureFields there).
struct FeatureFields {
    Bits fseqPart;                         // fseq.part: the part 1..4 the Fseq plays on, 0 none
    Bits partBank[4], partProgram[4], partRcv[4], partPoly[4];
    int bankOff = 0, rcvOff = 127, mono = 0;
    Bits fseqSwitch[4];                    // voice common: the operators switched to the Fseq, voiced and unvoiced
    Bits level[8], form[8], noise[8];      // each operator's voiced level and form, and its unvoiced level
    int formant = 7;                       // the voiced form that is a formant
    bool ready() const { return fseqPart.off >= 0 && level[0].off >= 0; }
};

// The factory voice (the EPROM's order: PrA, PrB native, PrC..PrK DX) of a part's bank and program bytes; -1 for off
// and Int.
int factoryVoice(int bank, int program);

// The feature: tags an item earns, in synp's order (fseq, formant, unvoiced, mono, poly). A performance counts the
// parts that play: its voices those of its own file (voices, by partVoice), else the factory's presets by bank and
// number; a part playing a voice neither has (an Int voice the file left out) counts for mono and poly alone. A voice
// alone has fseq when it switches an operator to the Fseq, and formant and unvoiced as a part would.
std::vector<std::string> featureTags(const FeatureFields& f, const Item& it, const std::vector<Item>& voices,
                                     const std::vector<Item>& presets);

// The adapter. presets are the factory voices; categories the Data List category of each of them that has none of
// its own (the DX banks, PrC..PrK), by the voice's index, 0 for none: a copy of one anywhere gets it too. analysed
// is the store of the analyser's results: an item it holds one of this version for takes its tags, and the adapter's
// version follows the store's stamp, so the library reads its files again when an analysis changed it. It keeps
// what it is given: a library several instances share outlives the instance that opened it.
std::shared_ptr<synp::Adapter> makeAdapter(const FeatureFields& fields, std::shared_ptr<const std::vector<Item>> presets,
                                           const std::vector<int>& categories, std::shared_ptr<const analysis::Store> analysed = nullptr);

} // namespace fsvr
