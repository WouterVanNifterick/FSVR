// display/egview.h
//
// Calculates the shape of an EG curve for the editor's envelope plots.
// It uses the engine's constants and tables, but solves each stage directly instead of stepping.
// It is an approximation: selftest.cpp checks it against the engine's own EGs.
//
// FS1R envelope times and levels are small integers, so a handle has few valid positions.
// Snapping to those would make dragging jagged.
// So the inputs here are doubles: the plot draws in-between values during a drag,
// and the editor sends the rounded values to the engine.
//
// Contributed by Wouter van Nifterick (GitHub: WouterVanNifterick).

#pragma once
#include <algorithm>
#include <cmath>
#include <vector>
#include "fs1r/hardware.h"
#include "fs1r/cal.h"
#include "fs1r/tables.h"
#include "fs1r/rom_tables.h"

namespace egview {

enum EgKind { AMP, PITCH, FILTER, FREQ };   // FREQ: an operator's frequency EG

struct Input {
    int egKind = AMP;
    double L[4] = {}, T[4] = {};   // levels and times 1-4, 0..99 (pitch, filter and frequency levels 0..100; frequency: L1 the attack level, T1 and T2 attack and decay)
    double init = 50, hold = 0;    // pitch level 0 and frequency initial level (0..100), amplitude hold (0..99)
    int timeScale = 0, velSens = 0, range = 0;
    int part[4] = {64, 64, 64, 64};   // part offsets. Amp and filter: attack, decay, release. Pitch: init, attack, release level, release time
    int note = 60, vel = 64;          // the note we assume: middle C, medium velocity
};

// The curve as vertices: time in seconds, level in the EG's own unit.
// Vertices [0, keyOff) run from key on. The rest is the release, with time starting at 0 again.
// corner[i] is the vertex where point i is reached, -1 if never.
// Each has 5 points, the first where it starts: amp the end of the hold, pitch level 0, filter level 4
// (where it also ends). Then levels 1-4. The frequency EG has 3: its initial level, its attack level, 0.
struct EgCurve {
    std::vector<float> t, v;
    int keyOff = 0;
    std::vector<int> corner;
    double lo = 0, hi = 1;
};

inline int ci(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

// f at a fractional x, interpolated between the two whole values around it.
template <class F> double between(double x, F f) {
    int i = static_cast<int>(std::floor(x));
    double u = x - i;
    return u == 0 ? f(i) : f(i) + u * (f(i + 1) - f(i));
}
template <class F> double between(double x, double y, F f) {
    return between(x, [&](int i) { return between(y, [&](int j) { return f(i, j); }); });
}
template <class F> double between(double x, double y, double z, F f) {
    return between(x, [&](int i) { return between(y, z, [&](int j, int k) { return f(i, j, k); }); });
}

// Copies from tonegen/envelope.h (egrate, rate_secs, eg_ratescale, EG::lvl_db, FreqEG). Keep them in step.
inline int eg_rate(int t) { return ((99 - ci(t, 0, 99)) * 0xA4) >> 8; }
inline double rate_secs(int q) { q = ci(q, 0, 63); return std::pow(2.0, 26 - (q >> 2)) / (4 + (q & 3)) / SR; }
inline int rate_scale(int tscale, int c0) {
    static constexpr signed char KEYOFF[37] = {-13, -13, -13, -13, -13, -12, -12, -10, -10, -8, -8, -5, -5, -4, -4, -2, -2, -2, -1,
                                           1, 2, 2, 2, 4, 4, 5, 5, 8, 8, 10, 10, 12, 12, 13, 13, 13, 13};
    int x = (tscale & 7) * KEYOFF[ci(c0 - 77, 0, 36)];
    return x < 0 ? -((-x) >> 3) : x >> 3;
}
inline double lvl_db(int a) { return a >= 63 ? -200.0 : -cal::EG_LEVEL_DB * a; }

struct Path {
    EgCurve c;
    double t = 0;
    void put(double v) { c.t.push_back(static_cast<float>(t)), c.v.push_back(static_cast<float>(v)); }
    void corner(int i) { c.corner[(size_t)i] = static_cast<int>(c.t.size()) - 1; }
    void keyOff(double v) { c.keyOff = static_cast<int>(c.t.size()), t = 0, put(v); }
    // Adds n vertices over d seconds, following f(u) for u in (0, 1) and ending on `end`.
    template <class F> void along(double d, int n, F f, double end) {
        for (int k = 1; k < n; ++k) t += d / n, put(f(static_cast<double>(k) / n));
        t += d / n, put(end);
    }
    // A stepped ramp from w to `to` over n steps of `hz`: whole steps of k while they fit, the last onto `to`. Drawn
    // through `unit`, w left on `to`.
    template <class U> void ramp(double& w, double to, double k, double n, double hz, U unit) {
        const double steps = std::min(n - 1, std::abs(to - w) / k);
        auto flat = [](double) { return 0.0; };
        if (steps > 0) along(steps / hz, 1, flat, unit(w += (to > w ? steps : -steps) * k));
        along((n - steps) / hz, 1, flat, unit(w = to));
    }
};

// Amplitude EG, after struct EG in engine/synth.h. Levels in dB.
// A decay is a straight line in dB, 96 dB per rate_secs.
// A rise starts at the attack floor and approaches EG_OVERSHOOT exponentially, stopping at its target.
// A stage lasts at least one sample. Level 3 is the sustain, and below -120 dB the note is over.
inline EgCurve amp(const Input& in) {
    Path p;
    p.c.lo = -120, p.c.hi = 0, p.c.corner.assign(5, -1);
    const int rs = rate_scale(in.timeScale, (NOTETAB[ci(in.note, 0, 127)] >> 8) + 10);
    auto db = [&](int i) { return between(in.L[i], [](int l) { return lvl_db(LEVTAB[ci(l, 0, 99)] >> 1); }); };
    auto secs = [&](int i) {
        const int off = (i == 0 ? in.part[0] : i == 3 ? in.part[2] : in.part[1]) - 64;   // the part's decay offset applies to T2 and T3
        return between(in.T[i], [&](int t) { return rate_secs(eg_rate(t + off) + rs); });
    };
    const double hold = between(in.hold, [](int h) {   // +4, except at 0x3F which means no hold
        int hr = eg_rate(h);
        if (hr < 0x3F) hr = std::min(hr + 4, 0x3E);
        return hr < 0x3F ? (rate_secs(hr) * cal::EG_HOLD_FRAC + cal::EG_HOLD_LAG) * SR : 0.0;
    });
    double cur = db(3);
    auto segment = [&](double to, double sec, double stop) {
        if (to > cur) {
            if (cur < cal::EG_ATTACK_FLOOR) p.put(cur = std::min(to, cal::EG_ATTACK_FLOOR));
            const double r = 1 - std::exp(-1 / (sec * cal::EG_ATTACK_K * SR + 1)), ov = cal::EG_OVERSHOOT, c0 = cur;
            const double n = std::max(1.0, std::log((ov - to) / (ov - c0)) / std::log(1 - r));
            p.along(n / SR, 16, [&](double u) { return std::min(to, ov - (ov - c0) * std::pow(1 - r, n * u)); }, cur = to);
        } else {
            const double end = std::max(to, stop), c0 = cur, n = std::max(1.0, (c0 - end) * (sec * SR + 1) / 96);
            p.along(n / SR, 8, [&](double u) { return c0 + (end - c0) * u; }, cur = end);
        }
    };
    p.put(cur);
    if (hold >= 1) p.t = hold / SR, p.put(cur);
    p.corner(0);
    for (int s = 0; s < 3; ++s) segment(db(s), secs(s), s == 2 ? -120 : -1e9), p.corner(s + 1);
    p.keyOff(cur);
    segment(db(3), secs(3), -120);
    p.corner(4);
    return p.c;
}

// Pitch EG, after Synth::setup_peg and peg_tick, tick for tick. Levels in semitones.
// Each stage moves its rate every tick, a straight line, and ends on tick floor(swing / rate) + 1: that tick takes
// what is left of the swing, or waits on the level if the steps landed on it. Rate 255 (time 0) jumps there in one.
// A rate of 0 (time 99 at a low velocity) never moves: the EG stays where it is until the key comes up.
// While a value is dragged it is between whole ones, and a stage's length is then blended from those of the whole
// values around it, so the points glide and land where the engine puts them.
inline EgCurve pitch(const Input& in) {
    Path p;
    const int velP = in.velSens ? in.vel + 1 : 128, range = in.range & 3, kf = KEYFACT[ci(in.note, 0, 127)] >> 2;
    const double span = (((128 << 7) >> (range ? range + 1 : 0)) >> 2) * 12.0 / 1024;
    p.c.lo = -span, p.c.hi = span, p.c.corner.assign(5, -1);
    const double Lp[5] = {std::clamp(in.init + in.part[0] - 64, 0.0, 100.0), in.L[0], in.L[1], in.L[2], std::clamp(in.L[3] + in.part[2] - 64, 0.0, 100.0)};
    const double Tp[5] = {0, std::clamp(in.T[0] + in.part[1] - 64, 0.0, 99.0), in.T[1], in.T[2], std::clamp(in.T[3] + in.part[3] - 64, 0.0, 99.0)};
    auto wordAt = [&](int l) {
        int w = (((int)PEGLVL[ci(l, 0, 100)] - 128) << 7) * velP >> 7;
        return double(range ? w >> (range + 1) : w);
    };
    auto rateAt = [&](int t) {
        int r = PEGTIME[ci(t, 0, 99)];
        return double(r == 255 ? 255 : std::min(254, ((r * (velP + 1)) >> 7) + std::min(255, in.timeScale * kf)));
    };
    auto word = [&](int i) { return between(Lp[i], wordAt); };
    auto rate = [&](int i) { return between(Tp[i], rateAt); };
    // Ticks a stage takes from word a to word b at rate r; endless at rate 0.
    auto ticks = [](double a, double b, double r) { return r >= 255 || a == b ? 1.0 : r <= 0 ? HUGE_VAL : std::floor(std::abs(b - a) / r) + 1; };
    auto semis = [](double w) { return w / 4 * 12 / 1024; };   // the register takes word >> 2, at 1024 per octave
    int from = rate(1) >= 255 ? 1 : 0;   // the level the stage starts from
    bool stuck = false;                  // a stage never ended: the EG is where it stopped
    double w = word(from);
    auto segment = [&](int i) {
        const double to = word(i), r = rate(i);
        // its length at each whole value around the ones it has, blended
        const double n = stuck ? ticks(w, to, r) : between(Lp[from], Lp[i], Tp[i], [&](int a, int b, int t) { return ticks(wordAt(a), wordAt(b), rateAt(t)); });
        if (!std::isfinite(n)) return !(stuck = true);
        p.ramp(w, to, r, n, TICK_HZ, semis);   // the last tick takes what is left of the swing, or waits on the level
        from = i, stuck = false;
        return true;
    };
    p.put(semis(w));
    if (from == 0) p.corner(0);   // at time 0 the attack skips level 0
    p.along(1 / TICK_HZ, 1, [](double) { return 0.0; }, semis(w));   // the note-on's own tick moves nothing (Synth::peg_tick)
    if (from == 1) p.corner(1);
    for (int s = from + 1; s <= 3 && !stuck; ++s)
        if (segment(s)) p.corner(s);
    p.keyOff(semis(w));
    if (segment(4)) p.corner(4);   // the release, from wherever the EG is
    return p.c;
}

// Filter EG, the filter host's segments (filters/filter_host.cpp, from the firmware) as the chip model runs
// them (modulators/modulators.cpp), solved per segment rather than stepped. Levels -50..50.
// Each segment is what the host writes: a rate, a target where the chip reports the segment over, and an aim it
// heads for, one sample at a time by the factor k. The note on puts the EG at level 4 at once, from where the
// last release left it. The attack and decay 1 aim half their swing past their level and end, to the sample, when
// they cross it; where two levels are equal the host nudges the target 2 and the aim 3 units on, and a segment
// that starts within 2 units of its target holds FEG_FLAT_S and then lands on it. Decay 2 and the release have
// a target the EG never reaches, so they never end: each is drawn until it is within a unit of its aim.
inline EgCurve filter(const Input& in) {
    Path p;
    p.c.lo = -50, p.c.hi = 50, p.c.corner.assign(5, -1);
    // The host's arithmetic on whole bytes, taken linearly between them while a value is dragged.
    auto word = [&](double l) { return between(l, [](int b) { return static_cast<double>((b - 50) * 256 / 50); }); };
    auto onSwing = [](double s, double same, double past) {   // same if the levels are equal, past times the swing's half
        return between(s, [&](int d) { return d ? past * (d * 256 / 100) : same; });
    };
    // A segment's time: the part's offset, the key scaling, and on the attack the velocity.
    auto secs = [&](int i) {
        const int off = (i == 0 ? in.part[0] : i == 3 ? in.part[2] : in.part[1]) - 64;   // the part's decay offset applies to T2 and T3
        return between(in.T[i], [&](int t) {
            t = i == 3 ? t + off : ci(t + off, 0, 99);     // the release is scaled before it is clamped
            int t2 = t - (in.timeScale * t * (in.note - 60)) / 0x57F;
            if (i == 0) t2 -= (in.velSens * t * (in.vel - 127)) / 0x6F2;
            return cal::FEG_SEG_S * std::pow(2.0, fsvr::vop3host::rom::flt::EG_RATE[ci(t2, 0, 99)] / cal::FEG_RATE_OCT);
        });
    };
    // The chip's step per sample, rounded to float as Modulators::egWrite rounds it.
    auto factor = [](double s) { return static_cast<double>(static_cast<float>(1.0 - std::exp(-std::log(3.0) / (s * SR)))); };
    auto clampAim = [](double v) { return std::clamp(v, -511.0, 511.0); };
    auto shown = [](double w) { return w * 50 / 256; };
    double w = 0;
    auto heading = [&](double aim, double k, double n, double end) {   // n samples towards aim from w, ending on end
        const double c0 = w;
        p.along(n / SR, 32, [&](double u) { return shown(aim - (aim - c0) * std::pow(1 - k, n * u)); }, shown(w = end));
    };
    // A segment the chip ends: the first sample it crosses its target, or after FEG_FLAT_S if it starts within 2.
    auto ends = [&](double target, double aim, double s) {
        if (std::fabs(w - target) <= 2) {   // holds, then lands on the target
            p.along(static_cast<int>(cal::FEG_FLAT_S * SR) / static_cast<double>(SR), 1, [&](double) { return shown(w); }, shown(w));
            p.put(shown(w = target));
            return;
        }
        const double k = factor(s), r = (aim - target) / (aim - w);   // the part of the way to the aim still to go
        heading(aim, k, r > 0 && r < 1 ? std::max(1.0, std::ceil(std::log(r) / std::log(1 - k))) : 1.0, target);
    };
    // A segment that never ends, drawn until it is within a unit of its aim.
    auto approaches = [&](double aim, double s) {
        const double k = factor(s), n = std::log(std::max(1.0, std::fabs(aim - w))) / -std::log(1 - k);
        heading(aim, k, n, aim - (aim - w) * std::pow(1 - k, n));
    };
    const double L4 = word(in.L[3]), L1 = word(in.L[0]), L2 = word(in.L[1]), L3 = word(in.L[2]);
    const double rest = clampAim(L4 - onSwing(in.L[2] - in.L[3], 3, 0));   // where the release leaves it
    p.put(shown(rest));
    p.put(shown(w = L4)), p.corner(0);
    const double s1 = in.L[0] - in.L[3], s2 = in.L[1] - in.L[0];
    ends(std::clamp(L1 + onSwing(s1, 2, 0), -511.0, 511.0), clampAim(L1 + onSwing(s1, 3, 1)), secs(0)), p.corner(1);
    ends(std::clamp(L2 - onSwing(s2, 2, 0), -511.0, 511.0), clampAim(L2 + onSwing(s2, -3, 1)), secs(1)), p.corner(2);
    approaches(clampAim(L3 + onSwing(in.L[2] - in.L[1], 3, 0)), secs(2)), p.corner(3);
    p.keyOff(shown(w));
    approaches(rest, secs(3)), p.corner(4);
    return p.c;
}

// Operator frequency EG, after struct FreqEG in tonegen/envelope.h, sample for sample. Levels in semitones.
// It holds its initial level for FEG_LATCH samples, ramps in a straight line to the attack level and then to 0, where
// it stays: the key coming up does nothing to it. A ramp steps FEG_TRAVERSE semitones per rate_secs of its time,
// so a larger swing takes longer: whole steps while more than one is left, then one sample onto the level, so it
// lasts its swing over its step, rounded up, at least one sample. With both levels at 0 it never starts. While a
// value is dragged between whole ones a ramp's length is blended from those around it. Points: the initial level,
// the attack level, the end of the decay.
inline int feg_rate(int t) { const int q = eg_rate(t); return q == 57 ? 58 : q == 58 ? 57 : q == 61 ? 62 : q == 62 ? 61 : q; }
inline EgCurve freq(const Input& in) {
    Path p;
    p.c.lo = -cal::FEG_SEMIS, p.c.hi = cal::FEG_SEMIS, p.c.corner.assign(3, -1);
    auto semis = [](double l) { return between(l, [](int v) { return (FEGLVL[ci(v, 0, 100)] - 128) * cal::FEG_SEMIS / 128.0; }); };
    auto step = [](double t) { return between(t, [](int v) { return cal::FEG_TRAVERSE / (rate_secs(feg_rate(v)) * SR); }); };   // semitones a sample
    auto samples = [](double swing, double k) { return std::max(1.0, std::ceil(std::abs(swing) / k - 1e-9)); };
    auto same = [](double v) { return v; };
    double w = semis(in.init);
    p.put(w), p.corner(0);
    p.along(cal::FEG_LATCH / double(SR), 1, [](double) { return 0.0; }, w);
    if (in.init != 50 || in.L[0] != 50) {   // FreqEG::start: with both at 0 it never runs, and only its start has a handle
        // each ramp's length at the whole values around the ones it has, blended
        const double na = between(in.init, in.L[0], in.T[0], [&](int a, int b, int t) { return samples(semis(b) - semis(a), step(t)); });
        const double nd = between(in.L[0], in.T[1], [&](int b, int t) { return samples(semis(b), step(t)); });
        p.ramp(w, semis(in.L[0]), step(in.T[0]), na, SR, same), p.corner(1);
        p.ramp(w, 0, step(in.T[1]), nd, SR, same), p.corner(2);
    }
    p.keyOff(0);
    return p.c;
}

inline EgCurve curve(const Input& in) { return in.egKind == PITCH ? pitch(in) : in.egKind == FILTER ? filter(in) : in.egKind == FREQ ? freq(in) : amp(in); }

}  // namespace egview
