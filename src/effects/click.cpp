// effects/click.cpp - what one block's effect makes of a click, for the editor's plots. Ours: it runs the
// block's own program, the one the section runs, with nothing of the mixer around it. Two kinds of type need
// the programs before theirs too: the reverbs, which run in the base program, and the insertion's early
// reflections, which hear half their taps through cells the other windows fill.
#include "effects/effects.h"
#include <algorithm>
#include <cmath>
#include <future>
#include <memory>
#include <vector>
#include "engine/tuning.h"
#include "fs1r/cal.h"
#include "fs1r/hardware.h"
#include "fs1r/rom_tables.h"

namespace fsvr::vop3host {

namespace {
// Each block's program, the registers it reads its two inputs from and leaves its two outputs in (effects/programs.h)
struct Place { int stage, in, out; };
const Place PLACE[3] = {{2, 3, 13}, {3, 5, 15}, {4, 7, 17}};   // reverb, variation, insertion
const double NOTE = cal::OUT_GAIN / cal::FX_DRY_GAIN * cal::WORD;   // 1.0 on a bus, a carrier at full level, as the base program hands it to a block
const double CLICK = NOTE * 32;
const int SETTLE = SR;                           // a second of silence before the click: a compressor's detector takes that to settle
const int SMOOTHED = SR / 10;                    // and what the aux program's send levels take
const int PASSED = 64;                           // samples after which a click has gone through all that does not delay it
const int TYPE_BYTE[3] = {REVERB_TYPE, VARIATION_TYPE, INSERTION_TYPE};

// One block ready for a click: the section loaded with its effect alone
struct Probe {
    std::unique_ptr<Effects> fx;
    Place p{};
    bool reverb = false, whole = false, still = false;   // runs in the base program; needs every stage; has no LFO
    double click = CLICK;

    // False when there is no effect
    bool load(const uint8_t* common, int block) {
        if (block < 0 || block > 2) return false;
        uint8_t c[COMMON_BYTES];
        std::copy(common, common + COMMON_BYTES, c);
        const int type = c[TYPE_BYTE[block]];
        const int delay = type - (block == 0 ? 13 : block == 1 ? 20 : 33);   // Delay LCR, Delay LR, Echo, Cross Delay
        if (type == 0) return false;
        p = PLACE[block];
        still = delay >= 0 && delay < 4;
        reverb = block == 0 && !still;
        whole = reverb || (block == 2 && type >= 37);
        if (still) {                                   // their EQ is ahead of the delay and the dry sound alike: flat here
            const int at = block == 0 ? REVERB_PARAM_BYTES_9 + 5 : (block == 1 ? VARIATION_PARAM_BYTES : INSERTION_PARAM_BYTES) + 2 * 13;
            const int step = block == 0 ? 2 : 4;
            for (int gain : {at, at + step}) {
                if (block != 0) c[gain] = 0;
                c[gain + (block != 0)] = 64;
            }
        }
        if (whole)
            for (int b = 0; b < 3; b++)
                if (b != block) c[TYPE_BYTE[b]] = 0;
        if (reverb) {                                  // heard at the section's own output, through a mixer that changes nothing
            click = NOTE;                              // louder than a note, and some reverbs clip inside
            c[VOLUME] = 127;
            c[REVERB_PAN] = c[REVERB_RETURN] = c[EQ_LOW_GAIN] = c[EQ_MID_GAIN] = c[EQ_HIGH_GAIN] = 64;
        }
        fx = std::make_unique<Effects>();
        fx->load(c);
        if (!fx->stage[p.stage]) return false;
        double out[2];
        for (int i = whole ? SMOOTHED : block == 2 && !still ? SETTLE : 0; i > 0; i--) sample(fx->state, fx->mod, 0, 0, out);
        return true;
    }

    // One sample: l and r into the block's inputs, what it leaves in its outputs into out. `passed` once the click has
    // gone by: a reverb's other half of the section then only hands on silence, and is left out.
    void sample(effects::State& s, Modulators& mod, double l, double r, double out[2], bool passed = false) const {
        passed = passed && reverb;
        if (!still && !passed) {
            mod.step();
            std::copy(mod.lfoOut, mod.lfoOut + 16, s.lfo);
        }
        for (int i = 0; i < 2 && whole; i++) fx->stage[i](s);
        if (reverb) {                                  // the reverb's bus, as Effects::run lays it on the serial inputs
            s.in[0][14] = s.in[0][15] = l, s.in[0][6] = s.in[0][7] = r;
            for (int i = 2; i < (passed ? 3 : 5); i++) fx->stage[i](s);
            out[0] = s.out[0], out[1] = s.out[8];
        } else {
            s.r[p.in] = l, s.r[p.in + 1] = r;
            for (int i = whole ? 2 : p.stage; i <= p.stage; i++) fx->stage[i](s);
            out[0] = s.r[p.out], out[1] = s.r[p.out + 1];
        }
        s.ptr = (s.ptr - 1) & (effects::State::RAM_WORDS - 1);
    }
};

// An octave around hz, for the decay: a band-pass twice over
struct Octave {
    double a0, a1, a2, x[2][4] = {};
    explicit Octave(double hz) {
        const double w = 2 * 3.14159265358979323846 * hz / SR, k = std::sin(w) / std::sqrt(2.0) / 2;   // a Q of root two
        a0 = k / (1 + k), a1 = 2 * std::cos(w) / (1 + k), a2 = (1 - k) / (1 + k);
    }
    double run(double v) {
        for (auto& z : x) {
            const double y = a0 * (v - z[1]) + a1 * z[2] - a2 * z[3];
            z[1] = z[0], z[0] = v, z[3] = z[2], z[2] = y;
            v = y;
        }
        return v;
    }
};
}

bool clickResponse(const uint8_t* common, int block, double ms, int n, float* peaks)
{
    if (n < 1 || ms <= 0) return false;
    const tuning::NoDenormals fast;
    Probe probe;
    if (!probe.load(common, block)) return false;

    const int total = std::max(1, int(ms * SR / 1000));
    auto run = [&](int from) {                   // 0 the click in the left input, 1 in the right, 2 in both
        const tuning::NoDenormals fastHere;
        auto s = std::make_unique<effects::State>(probe.fx->state);
        Modulators mod = probe.fx->mod;
        float* out = peaks + 2 * n * from;
        std::fill_n(out, 2 * n, 0.0f);
        for (int i = 0; i < total; i++) {
            double heard[2];
            probe.sample(*s, mod, i == 0 && from != 1 ? probe.click : 0, i == 0 && from != 0 ? probe.click : 0, heard, i >= PASSED);
            const int at = int(double(i) / total * (n - 1) + 0.5);
            for (int ch = 0; ch < 2; ch++) {
                const float v = float(heard[ch] / probe.click);
                if (std::fabs(v) > std::fabs(out[n * ch + at])) out[n * ch + at] = v;
            }
        }
    };
    auto left = std::async(std::launch::async, run, 0), right = std::async(std::launch::async, run, 1);
    run(2);
    left.get(), right.get();
    return true;
}

double reflectionsLast(const uint8_t* common)
{
    if (common[INSERTION_TYPE] < 37) return 0;
    auto fx = std::make_unique<Effects>();
    fx->load(common);
    return fx->host.reflectionsLast() * 1000.0 / SR;
}

bool tailResponse(const uint8_t* common, int block, double ms, int n, const double* hz, int bands, double* db)
{
    if (n < 1 || ms <= 0 || (block == 0 ? common[REVERB_TYPE] > 12 : block != 1 || common[VARIATION_TYPE] < 25)) return false;
    const tuning::NoDenormals fast;
    Probe probe;
    if (!probe.load(common, block)) return false;
    // Until what is left is below -70 dB, a quarter again as long as the reverb time and its delays before that
    const int total = int((rom::RT60_SECONDS[probe.fx->host.param[block == 0 ? REVERB : VARIATION][0]] * 1.25 + 0.35) * SR);
    std::vector<Octave> filter;
    for (int b = 0; b < bands; b++)
        for (int ch = 0; ch < 2; ch++) filter.emplace_back(hz[b]);
    std::vector<double> energy(size_t(bands) * (n + 1));   // of each point's time, and after the last point
    for (int i = 0; i < total; i++) {
        double heard[2];
        const double in = i == 0 ? probe.click : 0;
        probe.sample(probe.fx->state, probe.fx->mod, in, in, heard, i >= PASSED);
        const int at = std::min(n, int(i * 1000.0 / SR / ms * n));
        for (int b = 0; b < bands; b++)
            for (int ch = 0; ch < 2; ch++) {
                const double v = filter[2 * b + ch].run(heard[ch]);
                energy[size_t(b) * (n + 1) + at] += v * v;
            }
    }
    for (int b = 0; b < bands; b++) {                      // what is still to come, from each point on
        double* e = energy.data() + size_t(b) * (n + 1);
        for (int i = n; i-- > 0;) e[i] += e[i + 1];
        for (int i = 0; i < n; i++) db[b * n + i] = e[0] > 0 ? 10 * std::log10(e[i] / e[0] + 1e-12) : -120;
    }
    return true;
}

}  // namespace fsvr::vop3host
