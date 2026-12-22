// effects/drive.cpp - what a compressor, gate, distortion or amp simulator makes of a tone: how loud it comes out at each
// level, its wave, and how fast the gain follows, for the editor's plots. Ours: it plays the tone into the block's own
// program, the one the section runs.
#include "effects/effects.h"
#include <algorithm>
#include <cmath>
#include <complex>
#include <memory>
#include <thread>
#include <vector>
#include "engine/tuning.h"
#include "fs1r/cal.h"
#include "fs1r/hardware.h"

namespace fsvr::vop3host {

namespace {
const double PI2     = 6.283185307179586;
const int    PERIODS = 8;                        // what a level is the mean of
const int    SETTLE  = SR / 2;                   // what a detector gets before that, at the most:
const int    STILL   = 4;                        // it has settled when so many means in a row
const double SAME_DB = 0.002;                    // are within this of the one before

// The types with such a curve, the wahs' distortions and the Lo-Fi among them, those that end in a delay, and the auto wahs
bool bends(int block, int type) { return block == 1 ? type >= 15 && type <= 19 : block == 2 && ((type >= 14 && type <= 20) || (type >= 23 && type <= 32)); }
bool delays(int type) { return type == 18 || type == 19 || type == 26 || type == 27 || type == 29 || type == 31; }
bool sweeps(int block, int type) { return block == 2 && (type == 14 || type == 15); }

// One block alone, with a tone going in at both inputs
class Bench {
public:
    Bench(const uint8_t* common, int block) : fx(std::make_unique<Effects>()), s(std::make_unique<effects::State>())
    {
        const int type = common[block == 1 ? VARIATION_TYPE : INSERTION_TYPE];
        if (!bends(block, type)) return;
        uint8_t c[COMMON_BYTES];
        std::copy(common, common + COMMON_BYTES, c);
        if (block == 2 && delays(type)) {        // the delay has a plot of its own: its mix and its feedback none
            uint8_t* const feedback = c + INSERTION_PARAM_BYTES + 2 * (type < 28 ? 1 : 3), * const mix = feedback + 2;
            feedback[0] = mix[0] = 0, feedback[1] = 64, mix[1] = 0;
        }
        if (sweeps(block, type)) {               // an auto wah's filter held still, as a touch wah's rests where a held tone puts it
            uint8_t* const depth = c + INSERTION_PARAM_BYTES + 2;
            depth[0] = depth[1] = 0;
        }
        fx->load(c);
        program = fx->stage[block + 2];
        in = block == 1 ? 5 : 7, ret = block == 1 ? 15 : 17;   // the registers of its inputs and outputs (effects/programs.h)
    }
    Bench(const Bench& b) : fx(b.fx), s(std::make_unique<effects::State>()), program(b.program), in(b.in), ret(b.ret) {}
    explicit operator bool() const { return program != nullptr; }
    void silence() { *s = fx->state, mod = fx->mod; }
    double play(double x)                        // 1 is full scale
    {
        mod.step();
        std::copy(mod.lfoOut, mod.lfoOut + 16, s->lfo);
        std::copy(s->lfo + 8, s->lfo + 13, s->m + 8);          // the block before hands them on
        s->r[in] = s->r[in + 1] = cal::WORD * x;
        program(*s);
        s->ptr = (s->ptr - 1) & (effects::State::RAM_WORDS - 1);
        return s->r[ret] / cal::WORD;
    }

private:
    std::shared_ptr<Effects> fx;
    std::unique_ptr<effects::State> s;
    Modulators mod;
    effects::Program program = nullptr;
    int in = 0, ret = 0;
};

double tone(int i, int period) { return std::sin(PI2 * (i % period) / period); }
double gain(double db) { return std::pow(10, db / 20); }
double decibels(double power) { return 10 * std::log10(std::max(1e-16, power)); }
}

bool driveResponse(const uint8_t* common, int block, const double* db, int n, double* out, double at, float* wave)
{
    const Bench first(common, block);
    if (!first) return false;
    // The tone at one level, from silence: the level that comes out, and into `keep` the last periods of both
    auto play = [](Bench& b, double level, float* keep) {
        const int mean = PERIODS * DRIVE_PERIOD, kept = mean - DRIVE_WAVE;
        double was = 0, now = 0;
        b.silence();
        for (int k = 0, still = 0; k <= SETTLE / mean && still < STILL; k++, was = now) {
            double power = 0;
            for (int i = 0; i < mean; i++) {
                const double x = gain(level) * tone(i, DRIVE_PERIOD), y = b.play(x);
                power += y * y;
                if (keep && i >= kept) keep[i - kept] = float(x), keep[DRIVE_WAVE + i - kept] = float(y);
            }
            now = decibels(2 * power / mean);
            still = k && std::fabs(now - was) < SAME_DB ? still + 1 : 0;
        }
        return now;
    };
    const int jobs = n + (wave ? 1 : 0), threads = std::min(jobs, std::clamp(int(std::thread::hardware_concurrency()), 1, 8));
    auto work = [&](int from) {
        const tuning::NoDenormals fast;
        Bench b(first);
        for (int i = from; i < jobs; i += threads)
            if (i < n) out[i] = play(b, db[i], nullptr);
            else play(b, at, wave);
    };
    std::vector<std::thread> pool;
    for (int t = 1; t < threads; t++) pool.emplace_back(work, t);
    if (threads) work(0);
    for (auto& t : pool) t.join();
    return true;
}

bool dynamicsResponse(const uint8_t* common, int block, int n, double ms[2], double* db)
{
    Bench b(common, block);
    if (!b || n < 1) return false;
    const tuning::NoDenormals fast;
    const int PERIOD = 24, HOP = 12, WINDOW = 48;   // 2 kHz, its level every quarter millisecond over the next one
    const bool gate = common[block == 1 ? VARIATION_TYPE : INSERTION_TYPE] == (block == 1 ? 15 : 23);
    const int HOPS[2] = {4 * 250, 4 * (gate ? 5000 : 2500)};   // how long each level is held at the most: past the slowest attack and release
    const int HOLDS = 4 * 400;                      // and until the gain has moved, then held still this long
    const double LEVEL[2] = {0, -80};               // above every threshold, and below
    const double FLOOR = -60, SAME = 0.5, STILL = 0.01, NICE[] = {5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000};
    int t = 0;
    std::vector<float> y;
    auto hold = [&](double level, int samples) {
        for (int i = 0; i < samples; i++, t++) y.push_back(float(b.play(gain(level) * tone(t, PERIOD))));
    };
    b.silence();
    hold(LEVEL[1], SETTLE / PERIOD * PERIOD);
    for (int k = 0; k < 2; k++) {
        y.clear();
        hold(LEVEL[k], WINDOW);
        std::vector<double> g;
        std::complex<double> before;
        for (int h = 0, since = 0; h <= HOPS[k] && since < HOLDS; h++) {   // a raised cosine, and the mean of two half a period apart, keep out
            hold(LEVEL[k], HOP);
            std::complex<double> now;               // the tail a step leaves in the filters
            for (int i = 0, at = h * HOP; i < WINDOW; i++, at++)
                now += y[size_t(at)] * (1 - std::cos(PI2 * i / WINDOW)) * std::polar(1.0, PI2 * (at % PERIOD) / PERIOD);
            if (h) g.push_back(std::max(FLOOR, decibels(std::norm(now + before) / (WINDOW * WINDOW)) - LEVEL[k]));
            before = now;
            if (h && std::abs(g.back() - g[g.size() - 1 - size_t(since)]) > STILL) since = 0;
            else if (since || (h && std::abs(g.back() - g.front()) > SAME)) since++;
        }
        size_t end = g.size();                      // when it has arrived
        while (end > 1 && std::abs(g[end - 1] - g.back()) < SAME) end--;
        ms[k] = *std::lower_bound(std::begin(NICE), std::end(NICE) - 1, 1.1 * end / 4);
        for (int i = 0; i < n; i++) db[k * n + i] = g[std::min(g.size() - 1, size_t(i * ms[k] * 4 / n))];
    }
    return true;
}

}  // namespace fsvr::vop3host
