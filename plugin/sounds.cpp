#include "sounds.h"
#include "fsvr.h"
#include "library.h"

namespace fsvr {

std::vector<uint8_t> loadsOf(const Item& it, const Bank& bank) {
    std::vector<uint8_t> out = it.syx;
    if (it.address != 0x10 && it.address != 0x11) return out;
    const auto add = [&](const Item& one, int ah) {
        const std::vector<uint8_t> m = readdress(one.syx, ah, 0, 0);
        out.insert(out.end(), m.begin(), m.end());
    };
    for (int p = 0; p < 4; ++p)
        if (it.partVoice[p] >= 0) add(bank.voices[(size_t)it.partVoice[p]], 0x40 + p);
    const uint8_t* d = it.data();
    if (const Item* f = it.fseq >= 0 ? &bank.fseqs[(size_t)it.fseq] : d[0x16] & 1 ? nullptr : internal(&bank, &Bank::fseqs, d[0x17])) add(*f, 0x60);
    return out;
}

bool playNote(const Bank& factory, const synp::AnalyserItem& item, int key, int velocity, double seconds, synp::Sound& out) {
    std::vector<uint8_t> syx;
    for (auto& load : item.loads)
        if (!load.bytes.empty() && load.bytes[0] == 0xF0) syx.insert(syx.end(), load.bytes.begin(), load.bytes.end());
    const Bank b = readPatches(syx, "");
    if (b.voices.empty() && b.perfs.empty()) return false;   // an Fseq alone
    Device dev;
    dev.setSampleRate(out.rate = 48000);
    const auto load = [&](const Item& it, int ah, int part) {
        const std::vector<uint8_t> m = readdress(it.syx, ah, 0, 0);
        dev.loadSyx(m.data(), m.size(), 0, part);
    };
    if (b.perfs.empty() || b.perfs[0].ofVoice) {
        load(b.voices[0], 0x40, 0);
    } else {
        const Item& perf = b.perfs[0];
        const uint8_t* d = perf.data();
        dev.loadSyx(perf.syx.data(), perf.syx.size(), 0, 0);
        for (int p = 0; p < 4; ++p) {
            const uint8_t* part = d + 192 + 52 * p;
            const int preset = (part[1] - 2) * 128 + part[2];
            if (perf.partVoice[p] >= 0) load(b.voices[(size_t)perf.partVoice[p]], 0x40 + p, p);
            else if (preset >= 0 && preset < (int)factory.voices.size()) load(factory.voices[(size_t)preset], 0x40 + p, p);
        }
        // With no part on the Fseq, loading one would put part 1 on it.
        if (d[0x15] && perf.fseq >= 0) load(b.fseqs[(size_t)perf.fseq], 0x60, 0);
        else if (d[0x15] && d[0x16] & 1 && d[0x17] < factory.fseqs.size()) load(factory.fseqs[d[0x17]], 0x60, 0);
    }
    dev.forceChannel(0);
    const uint8_t on[] = {0x90, (uint8_t)key, (uint8_t)velocity};
    dev.sendMidi(on, 3);
    out.left.resize((size_t)(seconds * out.rate));
    out.right.resize(out.left.size());
    dev.process(out.left.data(), out.right.data(), (int)out.left.size());
    return true;
}

} // namespace fsvr
