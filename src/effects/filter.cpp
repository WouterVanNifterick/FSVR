// effects/filter.cpp - how loud one filter of an effect leaves each tone, for the editor's plots. Ours: a filter the
// host designs is read from the words it writes for the chip, and a wah's or the enhancer's from its own program.
#include "effects/effects.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <vector>
#include "engine/tuning.h"
#include "fs1r/hardware.h"

namespace fsvr::vop3host {

namespace {
const double PI2 = 6.283185307179586;
const double SILENCE = 1e-6;                     // -120 dB, the least a level reads as
const int    WAH_SAMPLES = 4096;
const double CLICK = 1.0 / 1024;                 // quiet, so that a touch wah stays where it rests

// Every filter a host designs as it loads the common bytes, into a chip that takes nothing
std::vector<FilterDesign> designsOf(const uint8_t* common)
{
    struct Quiet : WriteSink { void write(uint32_t, uint32_t) override {} } quiet;
    std::vector<FilterDesign> all;
    auto h = std::make_unique<EffectHost>();
    h->sink = &quiet;
    h->init();
    h->designs = &all;
    h->load(common);
    return all;
}

// H(z) = (b0 + b1 z^-1 + b2 z^-2) / (1 + a1 z^-1 + a2 z^-2), each word over its scale, -a1 whole and the others sixteen bits
void respond(const FilterDesign& d, const double* hz, int n, double* db)
{
    const FilterWords f = designWords(d.order, d.scale, d.kind, d.freq, d.gain, d.q);
    const bool two = f.n == 5;
    const int whole = two ? 3 : 2;
    auto word = [&](int k) { return double(k == whole ? int(f.w[k]) : int16_t(int(f.w[k]))) / f.scale; };
    const double b0 = word(0), b1 = word(1), b2 = two ? word(2) : 0, a1 = -word(whole), a2 = two ? -word(4) : 0;
    for (int k = 0; k < n; k++) {
        const std::complex<double> z1 = std::polar(1.0, -PI2 * hz[k] / SR), z2 = z1 * z1;
        db[k] = 20 * std::log10(std::max(SILENCE, std::abs((b0 + b1 * z1 + b2 * z2) / (1.0 + a1 * z1 + a2 * z2))));
    }
}

// The wahs: the parameter of each one's cutoff, and of what sweeps it (an LFO's depth, or the sensitivity)
struct Wah { int block, type, cutoff, sweep; };
const Wah WAHS[] = {{1, 11, 2, 1}, {1, 12, 1, 0}, {2, 14, 2, 1}, {2, 15, 2, 1}, {2, 16, 1, 0}, {2, 17, 1, 0}, {2, 18, 11, 10}, {2, 19, 11, 10}};

// A click through one block's program, as loud at each tone
void programResponse(const uint8_t* c, int block, const double* hz, int n, double* db)
{
    const tuning::NoDenormals fast;
    auto fx = std::make_unique<Effects>();
    fx->load(c);
    const effects::Program program = fx->stage[block + 2];
    const int in = block == 1 ? 5 : 7, out = block == 1 ? 15 : 17;   // the registers of its inputs and outputs (effects/programs.h)
    effects::State& s = fx->state;
    std::vector<double> y(WAH_SAMPLES);
    for (int i = 0; i < WAH_SAMPLES; i++) {
        fx->mod.step();
        std::copy(fx->mod.lfoOut, fx->mod.lfoOut + 16, s.lfo);
        std::copy(s.lfo + 8, s.lfo + 13, s.m + 8);                       // the block before hands them on
        s.r[in] = s.r[in + 1] = i == 0 ? CLICK : 0;
        program(s);
        s.ptr = (s.ptr - 1) & (effects::State::RAM_WORDS - 1);
        y[i] = s.r[out] / CLICK;
    }
    for (int k = 0; k < n; k++) {
        const std::complex<double> turn = std::polar(1.0, -PI2 * hz[k] / SR);
        std::complex<double> sum = 0;
        for (int i = WAH_SAMPLES; i-- > 0;) sum = sum * turn + y[i];
        db[k] = 20 * std::log10(std::max(SILENCE, std::abs(sum)));
    }
}

// The Harmonic Enhancer as a whole, its HPF the plot's dot: the sound, and its highs driven and mixed in. What it adds
// besides is a second harmonic of the highs, which a click is too quiet to raise.
bool enhancerResponse(const uint8_t* common, int at, const double* hz, int n, double* db)
{
    for (int block : {1, 2}) {
        const int params = block == 1 ? VARIATION_PARAM_BYTES : INSERTION_PARAM_BYTES;
        if (common[block == 1 ? VARIATION_TYPE : INSERTION_TYPE] != (block == 1 ? 14 : 22) || at != params) continue;
        programResponse(common, block, hz, n, db);
        return true;
    }
    return false;
}

const Wah* wahIn(const uint8_t* common, int block)
{
    for (const Wah& w : WAHS)
        if (w.block == block && common[block == 1 ? VARIATION_TYPE : INSERTION_TYPE] == w.type) return &w;
    return nullptr;
}

// A wah at rest, all wet, with no distortion, delay or EQ
bool wahResponse(const uint8_t* common, int at, const double* hz, int n, double* db)
{
    for (int block : {1, 2}) {
        const Wah* w = wahIn(common, block);
        if (!w || at != (block == 1 ? VARIATION_PARAM_BYTES : INSERTION_PARAM_BYTES) + 2 * w->cutoff) continue;
        uint8_t c[COMMON_BYTES];
        std::copy(common, common + COMMON_BYTES, c);
        wahAlone(c, block, false);
        programResponse(c, block, hz, n, db);
        return true;
    }
    return false;
}
}

bool wahAlone(uint8_t* c, int block, bool moving)
{
    const Wah* w = wahIn(c, block);
    if (!w) return false;
    const int params = block == 1 ? VARIATION_PARAM_BYTES : INSERTION_PARAM_BYTES;
    auto put = [&](int p, int v) { c[params + 2 * p] = 0, c[params + 2 * p + 1] = uint8_t(v); };
    if (!moving) put(w->sweep, 0);
    put(9, 127);                                 // Dry/Wet
    if (w->type < 18 || block == 1) {
        put(6, 64), put(8, 64);                  // the EQ's gains
        if (block == 2) put(10, 0);              // Drive
    } else {
        put(1, 64), put(2, 0), put(3, 0);        // the delay's feedback and mix, Drive
    }
    return true;
}

bool filterResponse(const uint8_t* common, int at, bool wide, const double* hz, int n, double* db)
{
    const int low = at + (wide ? 1 : 0);
    if (at < 0 || low >= int(COMMON_BYTES) || n < 1) return false;
    if (wahResponse(common, at, hz, n, db) || enhancerResponse(common, at, hz, n, db)) return true;
    const auto now = designsOf(common);
    for (int step : {1, -1}) {                   // a value past its range's end designs the same
        uint8_t c[COMMON_BYTES];
        std::copy(common, common + COMMON_BYTES, c);
        c[low] = uint8_t((c[low] + step) & 0x7F);
        const auto moved = designsOf(c);
        if (moved.size() != now.size()) continue;
        for (size_t i = 0; i < now.size(); i++) {
            const FilterDesign &a = now[i], &b = moved[i];
            if (a.kind == GAIN_ONLY || a.kind != b.kind || (a.freq == b.freq && a.gain == b.gain)) continue;
            respond(a, hz, n, db);
            return true;
        }
    }
    return false;
}

}  // namespace fsvr::vop3host
