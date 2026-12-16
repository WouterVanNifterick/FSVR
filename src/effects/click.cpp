// effects/click.cpp - what one block's effect makes of a click, for the editor's plots. Ours: it runs the
// block's own program, the one the section runs, with nothing of the mixer around it.
#include "effects/effects.h"
#include <algorithm>
#include <cmath>
#include <future>
#include <memory>
#include "engine/tuning.h"
#include "fs1r/cal.h"
#include "fs1r/hardware.h"

namespace fsvr::vop3host {

namespace {
// Each block's program, the registers it reads its two inputs from and leaves its two outputs in (effects/programs.h)
struct Place { int stage, in, out; };
const Place PLACE[3] = {{2, 3, 13}, {3, 5, 15}, {4, 7, 17}};   // reverb, variation, insertion
const double CLICK = cal::OUT_GAIN / cal::FX_DRY_GAIN * cal::WORD * 32;   // 1.0 on a bus, a carrier at full level, as the base program hands it to a block
const int SETTLE = SR;                           // a second of silence before the click: a compressor's detector takes that to settle
}

bool clickResponse(const uint8_t* common, int block, double ms, int n, float* peaks)
{
    if (block < 0 || block > 2 || n < 1 || ms <= 0) return false;
    const tuning::NoDenormals fast;
    uint8_t c[COMMON_BYTES];
    std::copy(common, common + COMMON_BYTES, c);
    const int type = c[block == 0 ? REVERB_TYPE : block == 1 ? VARIATION_TYPE : INSERTION_TYPE];
    const int delay = type - (block == 0 ? 13 : block == 1 ? 20 : 33);   // Delay LCR, Delay LR, Echo, Cross Delay
    const bool still = delay >= 0 && delay < 4;                          // a plain delay: no LFO
    if (type == 0 || (block == 0 && delay < 0)) return false;            // the reverbs run in the base program too
    if (still) {                                       // their EQ is ahead of the delay and the dry sound alike: flat here
        const int at = block == 0 ? REVERB_PARAM_BYTES_9 + 5 : (block == 1 ? VARIATION_PARAM_BYTES : INSERTION_PARAM_BYTES) + 2 * 13;
        const int step = block == 0 ? 2 : 4;
        for (int gain : {at, at + step}) {
            if (block != 0) c[gain] = 0;
            c[gain + (block != 0)] = 64;
        }
    }
    const Place p = PLACE[block];
    auto fx = std::make_unique<Effects>();
    fx->load(c);
    const effects::Program program = fx->stage[p.stage];
    if (!program) return false;
    auto sample = [&](effects::State& s, Modulators& mod, double l, double r) {
        if (!still) {
            mod.step();
            std::copy(mod.lfoOut, mod.lfoOut + 16, s.lfo);
        }
        s.r[p.in] = l, s.r[p.in + 1] = r;
        program(s);
        s.ptr = (s.ptr - 1) & (effects::State::RAM_WORDS - 1);
    };
    if (block == 2 && delay < 0)
        for (int i = 0; i < SETTLE; i++) sample(fx->state, fx->mod, 0, 0);

    const int total = std::max(1, int(ms * SR / 1000));
    auto run = [&](int from) {                   // 0 the click in the left input, 1 in the right, 2 in both
        const tuning::NoDenormals fastHere;
        auto s = std::make_unique<effects::State>(fx->state);
        Modulators mod = fx->mod;
        float* out = peaks + 2 * n * from;
        std::fill_n(out, 2 * n, 0.0f);
        for (int i = 0; i < total; i++) {
            sample(*s, mod, i == 0 && from != 1 ? CLICK : 0, i == 0 && from != 0 ? CLICK : 0);
            const int at = int(double(i) / total * (n - 1) + 0.5);
            for (int ch = 0; ch < 2; ch++) {
                const float v = float(s->r[p.out + ch] / CLICK);
                if (std::fabs(v) > std::fabs(out[n * ch + at])) out[n * ch + at] = v;
            }
        }
    };
    auto left = std::async(std::launch::async, run, 0), right = std::async(std::launch::async, run, 1);
    run(2);
    left.get(), right.get();
    return true;
}

}  // namespace fsvr::vop3host
