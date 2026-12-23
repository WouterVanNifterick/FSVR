// effects/sweep.cpp - what a modulation effect's LFO, or a touch wah's tone, does to the sound over time, for the editor's
// plots. Ours: it lets clicks into the block's own program, the one the section runs, at moments along the LFO or the
// tone, and reads the answers.
#include "effects/effects.h"
#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <future>
#include <memory>
#include <thread>
#include "engine/tuning.h"
#include "fs1r/hardware.h"

namespace fsvr::vop3host {

namespace {
using Complex = std::complex<float>;
const double PI2 = 6.283185307179586;

const double CLICK = 1.0 / 1024;                 // far below where a program clips: the wahs' distortion passes it unbent
const double SPANS[] = {2, 5, 10, 20, 50, 100};  // ms a delay view may hold
const int    FIT_COLUMNS = 32;                   // moments a delay view is fitted on
const double FIT = 0.25;                         // it holds all that is within 12 dB of the loudest
const int    TONE_SAMPLES = 2048, LEVEL_SAMPLES = 1024;
const int    LEVEL_TONES = 48;                   // a level is the power of this many tones, evenly spaced by octave: a pink noise's
const double LEVEL_LO = 40, LEVEL_HI = 5000;

// The types an LFO moves, the pitch changers' sawtooth among them
bool moves(int block, int type) { return block == 1 ? type >= 1 && type <= 11 : block == 2 && type >= 1 && type <= 15 && type != 13; }
// The parameters that hold the gains of its EQ, 0 for none
std::array<int, 3> gains(int block, int type)
{
    if (block == 2 && type == 7) return {};                                    // Pitch Change
    if (type == 6 + block) return {11, 13};                                    // Ensemble Detune
    return {6, 8, block == 2 && (type <= 4 || type == 9 || type == 11 || type == 12) ? 11 : 0};
}

// In place, a power of two long
void fft(std::vector<Complex>& a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        if (i < (j ^= bit)) std::swap(a[i], a[j]);
    }
    for (size_t half = 1; half < n; half *= 2) {
        const std::complex<double> turn = std::polar(1.0, -3.14159265358979323846 / double(half));
        std::complex<double> w = 1;
        for (size_t k = 0; k < half; k++, w *= turn)
            for (size_t i = k; i < n; i += 2 * half) {
                const Complex x = a[i + half] * Complex(w);
                a[i + half] = a[i] - x;
                a[i] += x;
            }
    }
}

// The block's program on a click let in `at` samples after the load
struct Probe {
    const Effects& rest;
    const int block;
    effects::State s;
    int ran = 0;                                 // samples the last click ran for
    std::vector<float> out[2][2];                // by input, by output

    Probe(const Effects& fx, int b) : rest(fx), block(b), s(fx.state) { std::fill(s.ram.begin(), s.ram.end(), 0.0); }

    // Takes the last click out of the delay memory again: its slots each wrote a word a sample, round the ring. The whole
    // ring is 2 MB, and clearing that took most of a plot's time.
    void forget()
    {
        for (int slot = block == 1 ? 0x56 : 0x68, end = block == 1 ? 0x68 : 0x80; slot < end; slot++)   // the window's steps, four a slot
            for (int i = 1; i <= ran; i++) s.ram[s.at(slot, i)] = 0;
        ran = 0;
    }

    void run(int64_t at, int samples)
    {
        const int in = block == 1 ? 5 : 7, ret = block == 1 ? 15 : 17;   // the registers of its inputs and outputs (effects/programs.h)
        const effects::Program program = rest.stage[block + 2];
        for (int from = 0; from < 2; from++) {
            std::copy(rest.state.r, rest.state.r + 128, s.r);
            std::copy(rest.state.m, rest.state.m + 64, s.m);
            std::copy(rest.state.t, rest.state.t + 16, s.t);
            forget();
            ran = samples;
            Modulators mod = rest.mod;
            for (int n = 0; n < 16; n++) mod.phase[n] += uint32_t(at) * (uint32_t(mod.lfoReg[n][0] & 0x3ff) << 12);   // Modulators::step, `at` times
            for (auto& o : out[from]) o.resize(samples);
            for (int i = 0; i < samples; i++) {
                mod.step();
                std::copy(mod.lfoOut, mod.lfoOut + 16, s.lfo);
                std::copy(s.lfo + 8, s.lfo + 13, s.m + 8);   // the block before hands them on
                s.r[in] = i == 0 && from == 0 ? CLICK : 0, s.r[in + 1] = i == 0 && from == 1 ? CLICK : 0;
                program(s);
                s.ptr = (s.ptr - 1) & (effects::State::RAM_WORDS - 1);
                for (int to = 0; to < 2; to++) out[from][to][i] = float(s.r[ret + to] / CLICK);
            }
        }
    }
};

// What the runs of a click by each input left at each output, as tones: into at(from, to, row), from 2 both inputs, the
// level of each of `tones` tones from lo to hi Hz, or with !tone in row 0 the power of them all
template <class Cell>
void hear(const std::vector<float> (&out)[2][2], int samples, bool tone, int tones, double lo, double hi, Cell at)
{
    std::vector<Complex> z[2];
    for (int from = 0; from < 2; from++) {       // both outputs in one transform, the right as its imaginary part
        z[from].resize(samples);
        for (int i = 0; i < samples; i++) z[from][i] = {out[from][0][i], out[from][1][i]};
        fft(z[from]);
    }
    double power[3][2] = {};
    for (int r = 0; r < tones; r++) {
        const double bin = lo * std::pow(hi / lo, (r + 0.5) / tones) * samples / SR;
        const int b = std::clamp(int(bin), 1, samples / 2 - 2);
        const float part = float(std::clamp(bin - b, 0.0, 1.0));
        auto read2 = [&](int from, int to) {     // between the two bins around it
            auto read = [&](int i) {
                const Complex x = z[from][i], y = std::conj(z[from][samples - i]);
                return to == 0 ? (x + y) * 0.5f : (x - y) * Complex(0, -0.5f);
            };
            return read(b) * (1 - part) + read(b + 1) * part;
        };
        for (int to = 0; to < 2; to++) {
            const Complex h[3] = {read2(0, to), read2(1, to), read2(0, to) + read2(1, to)};
            for (int from = 0; from < 3; from++) {
                if (tone) at(from, to, r) = std::abs(h[from]);
                else power[from][to] += std::norm(h[from]) / tones;
            }
        }
    }
    if (!tone)
        for (int from = 0; from < 3; from++)
            for (int to = 0; to < 2; to++) at(from, to, 0) = float(std::sqrt(power[from][to]));
}

// work(i, probe) for i from 0 up to count, over a few threads
template <class Work>
void each(const Effects& fx, int block, int count, Work work)
{
    const int threads = std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 16);   // the other half is the synth's
    std::vector<std::future<void>> all;
    for (int t = 0; t < threads; t++)
        all.push_back(std::async(std::launch::async, [&, t] {
            const tuning::NoDenormals fast;
            auto probe = std::make_unique<Probe>(fx, block);
            for (int i = t; i < count; i += threads) work(i, *probe);
        }));
    for (auto& f : all) f.get();
}
}

bool sweepResponse(const uint8_t* common, int block, Sweep show, double ms, int columns, int rows, double& lo, double& hi, float* levels)
{
    uint8_t c[COMMON_BYTES];
    std::copy(common, common + COMMON_BYTES, c);
    const int type = c[block == 1 ? VARIATION_TYPE : INSERTION_TYPE];
    if (!moves(block, type) || columns < 1 || rows < 1 || ms <= 0) return false;
    if (show == Sweep::Delay)                    // an EQ would smear the clicks: flat
        for (int gain : gains(block, type))
            if (gain) {
                uint8_t* p = c + (block == 1 ? VARIATION_PARAM_BYTES : INSERTION_PARAM_BYTES) + 2 * gain;
                p[0] = 0, p[1] = 64;
            }
    auto fx = std::make_unique<Effects>();
    fx->load(c);
    if (!fx->stage[block + 2]) return false;

    const double column = ms * SR / 1000 / columns;      // in samples
    auto moment = [&](int k) { return int64_t(std::floor((k + 0.5) * column)); };
    auto cell = [&](int from, int to, int row, int k) -> float& { return levels[((2 * from + to) * rows + row) * columns + k]; };

    if (show == Sweep::Delay) {
        // A delay line shares a click between two samples: the two together are its level
        auto level = [](const Probe& p, int from, int to, int i) {
            auto at = [&](int f) { return p.out[f][to][i] + p.out[f][to][i + 1]; };
            return std::fabs(from < 2 ? at(from) : at(0) + at(1));
        };
        lo = 0;
        if (hi <= 0) {
            const int all = int(SPANS[std::size(SPANS) - 1] * SR / 1000);
            std::vector<std::vector<float>> most(FIT_COLUMNS, std::vector<float>(all));
            each(*fx, block, FIT_COLUMNS, [&](int k, Probe& p) {
                p.run(int64_t((k + 0.5) * ms * SR / 1000 / FIT_COLUMNS), all + 1);
                for (int i = 0; i < all; i++) most[k][i] = std::max(level(p, 2, 0, i), level(p, 2, 1, i));
            });
            float loudest = 0;
            for (auto& m : most) loudest = std::max(loudest, *std::max_element(m.begin(), m.end()));
            int end = 0;
            for (auto& m : most)
                for (int i = 0; i < all; i++)
                    if (m[i] > FIT * loudest) end = std::max(end, i + 1);
            for (double span : SPANS)
                if (hi = span; end <= span * SR / 1000) break;
        }
        // A column is a moment at the outputs: what comes out late went in earlier
        const double samples = hi * SR / 1000, row = samples / rows;
        auto late = [&](int r) { return int(std::lround((r + 0.5) * row / column)); };
        const int before = late(rows - 1);
        each(*fx, block, columns + before, [&](int j, Probe& p) {
            p.run(moment(j - before), int(samples) + 2);
            for (int r = 0; r < rows; r++) {
                const int k = j - before + late(r);
                if (k < 0 || k >= columns) continue;
                const int first = std::min(int(r * row), int(samples)), last = std::clamp(int(std::ceil((r + 1) * row)) - 1, first, int(samples));
                for (int from = 0; from < 3; from++)
                    for (int to = 0; to < 2; to++) {
                        float most = 0;
                        for (int i = first; i <= last; i++) most = std::max(most, level(p, from, to, i));
                        cell(from, to, r, k) = most;
                    }
            }
        });
        return true;
    }

    const bool tone = show == Sweep::Tone;
    if (!tone) rows = 1, lo = LEVEL_LO, hi = LEVEL_HI;
    if (lo <= 0 || hi <= lo) return false;
    const int samples = tone ? TONE_SAMPLES : LEVEL_SAMPLES;
    each(*fx, block, columns, [&](int k, Probe& p) {
        p.run(moment(k), samples);
        hear(p.out, samples, tone, tone ? rows : LEVEL_TONES, lo, hi, [&](int from, int to, int r) -> float& { return cell(from, to, r, k); });
    });
    return true;
}

bool touchResponse(const uint8_t* common, int block, double db, double ms, int columns, int rows, double lo, double hi, float* levels)
{
    uint8_t c[COMMON_BYTES];
    std::copy(common, common + COMMON_BYTES, c);
    const int type = c[block == 1 ? VARIATION_TYPE : INSERTION_TYPE];
    if (!(block == 1 ? type == 12 : block == 2 && type >= 16 && type <= 19) || !wahAlone(c, block, true)) return false;
    if (columns < 1 || rows < 1 || ms <= 0 || lo <= 0 || hi <= lo) return false;
    const tuning::NoDenormals fast;
    auto fx = std::make_unique<Effects>();
    fx->load(c);
    const effects::Program program = fx->stage[block + 2];
    if (!program) return false;

    const int in = block == 1 ? 5 : 7, ret = block == 1 ? 15 : 17;   // the registers of its inputs and outputs (effects/programs.h)
    const int stop = int(ms * SR / 2000);
    const double level = std::pow(10.0, db / 20);
    auto tone = [&](int64_t i) { return i < stop ? level * std::sin(PI2 * double(i % DRIVE_PERIOD) / DRIVE_PERIOD) : 0.0; };
    auto step = [&](effects::State& s, Modulators& mod, double l, double r) {
        mod.step();
        std::copy(mod.lfoOut, mod.lfoOut + 16, s.lfo);
        std::copy(s.lfo + 8, s.lfo + 13, s.m + 8);   // the block before hands them on
        s.r[in] = l, s.r[in + 1] = r;
        program(s);
        s.ptr = (s.ptr - 1) & (effects::State::RAM_WORDS - 1);
    };

    // The delay memory the block's slots reach over a click's run: from each slot's offset back as far as the run goes,
    // as words past the ring pointer. The slots may stand far apart, so each stretch is kept and not all between them.
    const int samples = TONE_SAMPLES;
    std::vector<int32_t> reach;
    for (int slot = block == 1 ? 0x56 : 0x68, end = block == 1 ? 0x68 : 0x80; slot < end; slot++)
        for (int32_t w = int32_t(fx->state.offset[slot]) - samples - 2; w <= int32_t(fx->state.offset[slot]) + 4; w++) reach.push_back(w);
    std::sort(reach.begin(), reach.end());
    reach.erase(std::unique(reach.begin(), reach.end()), reach.end());
    const size_t words = reach.size();

    // The tone alone, kept at each column's moment: the registers, the LFOs and that memory
    struct Moment { double r[128], m[64], t[16]; int32_t ptr; Modulators mod; std::vector<double> ram; };
    std::vector<Moment> kept((size_t)columns);
    const double column = 2.0 * stop / columns;
    effects::State& s = fx->state;
    for (int64_t i = 0, k = 0; k < columns; i++) {
        for (; k < columns && int64_t(std::floor((k + 0.5) * column)) == i; k++) {
            Moment& o = kept[(size_t)k];
            std::copy(s.r, s.r + 128, o.r), std::copy(s.m, s.m + 64, o.m), std::copy(s.t, s.t + 16, o.t);
            o.ptr = s.ptr, o.mod = fx->mod, o.ram.resize(words);
            for (size_t w = 0; w < words; w++) o.ram[w] = s.ram[uint32_t(s.ptr + reach[w]) & (effects::State::RAM_WORDS - 1)];
        }
        step(s, fx->mod, tone(i), tone(i));
    }

    // From each, the tone with a click on top and without: what the click leaves is the wah as it stands then
    auto cell = [&](int from, int to, int row, int k) -> float& { return levels[((2 * from + to) * rows + row) * columns + k]; };
    const int threads = std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 16);
    std::vector<std::future<void>> all;
    for (int t = 0; t < threads; t++)
        all.push_back(std::async(std::launch::async, [&, t] {
            const tuning::NoDenormals quick;
            auto own = std::make_unique<effects::State>(fx->state);
            std::vector<float> out[2][2], alone[2];
            for (auto& o : alone) o.resize(samples);
            for (auto& o : out)
                for (auto& x : o) x.resize(samples);
            for (int k = t; k < columns; k += threads) {
                const Moment& o = kept[(size_t)k];
                const int64_t at = int64_t(std::floor((k + 0.5) * column));
                for (int run = 0; run < 3; run++) {      // alone, then a click by the left and by the right
                    effects::State& q = *own;
                    std::copy(o.r, o.r + 128, q.r), std::copy(o.m, o.m + 64, q.m), std::copy(o.t, o.t + 16, q.t);
                    q.ptr = o.ptr;
                    for (size_t w = 0; w < words; w++) q.ram[uint32_t(q.ptr + reach[w]) & (effects::State::RAM_WORDS - 1)] = o.ram[w];
                    Modulators mod = o.mod;
                    for (int i = 0; i < samples; i++) {
                        const double x = tone(at + i), click = i == 0 ? CLICK : 0;
                        step(q, mod, x + (run == 1 ? click : 0), x + (run == 2 ? click : 0));
                        for (int to = 0; to < 2; to++) {
                            const double y = q.r[ret + to];
                            if (run == 0) alone[to][i] = float(y);
                            else out[run - 1][to][i] = float((y - alone[to][i]) / CLICK);
                        }
                    }
                }
                hear(out, samples, true, rows, lo, hi, [&](int from, int to, int r) -> float& { return cell(from, to, r, k); });
            }
        }));
    for (auto& f : all) f.get();
    return true;
}

}  // namespace fsvr::vop3host
