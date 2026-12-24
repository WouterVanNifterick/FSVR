#include "preset_features.h"

namespace fsvr {

std::vector<std::string> featuresOf(const Item& it, const std::vector<Item>& voices, const std::vector<Item>& presets) {
    enum { Fseq, Formant, Unvoiced, Mono, Poly };
    static const char* const tags[] = {"feature:fseq", "feature:formant", "feature:unvoiced", "feature:mono", "feature:poly"};
    bool uses[5] = {};
    auto voice = [&](const Item& v, bool fseq) {   // the Data List's: 112 common bytes, then 62 for each operator
        if (!v.address) return;                    // a DX voice has none of these
        const uint8_t* d = v.data();
        uses[Fseq] |= fseq && (d[40] | d[41] | d[42] | d[43]);   // the operators that follow the Fseq
        for (const uint8_t* op = d + 112; op < d + 608; op += 62) {
            const bool noise = op[46] > 0, frmt = op[22] > 0 && (op[4] & 7) == 7;   // the levels, and the voiced form
            uses[Unvoiced] |= noise;
            uses[Formant] |= noise || frmt;
        }
    };
    if (it.address == 0x10 || it.address == 0x11) {
        const uint8_t* d = it.data();
        for (int p = 0; p < 4; ++p) {
            const uint8_t* part = d + 192 + 52 * p;
            const size_t bank = part[1], preset = (bank - 2) * 128 + part[2];
            if (!bank || part[4] == 127) continue;   // off, or receiving on no channel
            uses[part[5] ? Poly : Mono] = true;
            const bool fseq = d[21] == p + 1;
            if (it.partVoice[p] >= 0) voice(voices[(size_t)it.partVoice[p]], fseq);
            else if (bank >= 2 && preset < presets.size()) voice(presets[preset], fseq);
        }
    } else if (it.address >= 0x40 && it.address < 0x60) {
        voice(it, true);
    }
    std::vector<std::string> out;
    for (int i = 0; i < 5; ++i)
        if (uses[i]) out.push_back(tags[i]);
    return out;
}

} // namespace fsvr
