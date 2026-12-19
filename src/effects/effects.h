// The FS1R's effect section: the effect host, the LFOs it programs, and the effect programs it loads (effects/programs.h), run as plain DSP. No chip is emulated: the host's register writes are read for what they mean to the programs. In: a performance's 192 common bytes and four stereo buses. Out: the main stereo pair.
#pragma once
#include <cstdint>
#include "modulators/modulators.h"
#include "effects/host/effect_host.h"
#include "effects/programs.h"

struct Effects final : fsvr::vop3host::WriteSink {
    fsvr::vop3host::EffectHost host;
    Modulators mod;                              // the LFOs the host programs
    fsvr::effects::State state;                  // what the programs share
    // the programs loaded: base, aux, reverb delay, variation, insertion
    fsvr::effects::Program stage[5] = {fsvr::effects::base, fsvr::effects::aux};

    Effects() { host.sink = this; host.init(); }
    Effects(const Effects&) = delete;             // the host writes to this section
    Effects& operator=(const Effects&) = delete;
    void write(uint32_t reg, uint32_t v) override;
    void load(int window, int program) override;
    void load(const uint8_t* common);             // a whole performance, from silence
    void sync(uint8_t* common);                  // what changed since; a new type's defaults are written back
    void control(int dest, int offset);          // controller destinations 1..16, offset -128..127
    void run(const double bus[8], double& l, double& r);   // buses: dry, insertion, variation send, reverb send; L then R each

    // Ours, for the bypass. runDry is run on a section loaded with No Effects (noEffects): the arithmetic of it that
    // still reaches the DAC (dry.cpp), which is the same output to the bit for a fraction of the work.
    void runDry(const double bus[8], double& l, double& r);
    static void noEffects(uint8_t* common);      // the three types to No Effect and the EQ's gains to 0 dB

    // Ours: the samples a performance load still has to fade in over, out of FADE_SAMPLES. A load steps
    // every mixer gain, return, pan and EQ word of the section at once, and a step on live audio is a
    // click however clean the state behind it is, so the section comes back up rather than straight in.
    // `level` is the output's peak over the last fifth of a second, which is how a load tells a change
    // under something sounding from a section that was silent anyway: a silent one needs no fade, and a
    // render that begins by loading its performance must not open with one.
    static constexpr int FADE_SAMPLES = 384;     // 8 ms at the hardware's 48 kHz
    int fade = 0;
    double level = 0;

private:
    void dac(double& l, double& r);              // the serial outputs to the DAC, and the load's fade
    uint16_t select = 0;                         // the register latch
    uint16_t slot[128][2] = {};                  // the delay slots' offsets as written, high and low
};

namespace fsvr::vop3host {
// Ours, for a plot (click.cpp): what the effect in one block (0 reverb, 1 variation, 2 insertion) of a performance's
// common bytes makes of a click, from its own program on its own two inputs, or for a reverb from the whole section. The first `ms` milliseconds as n points,
// each the sample nearest it that is furthest from zero, 1 the click itself: peaks[(2 * from + to) * n + i], from 0 the
// click in the left input, 1 in the right, 2 in both, to 0 the left output and 1 the right. A delay type's EQ, which
// comes before its taps and its dry sound alike, is flat. False for no effect.
bool clickResponse(const uint8_t* common, int block, double ms, int n, float* peaks);

// Ours, for a plot (click.cpp): how a reverb in block 0 or 1 dies away, from the same click in both inputs: of the sound
// in an octave around each of the hz, how much is still to come after each of n moments, evenly from the click until it
// is over, which is told in ms: db[band * n + i], in dB below all of it. It reaches -60 where the reverb time of that
// band is. False for any other type.
bool tailResponse(const uint8_t* common, int block, int n, const double* hz, int bands, double* db, double& ms);

// Ours, for the same plot: when the last of the insertion's early reflections comes, in ms. 0 for another type.
double reflectionsLast(const uint8_t* common);

// Ours, for a plot (sweep.cpp): what a modulation effect's LFO does over time, from the program of block 1 or 2 run on
// clicks let in at moments along the LFO. The first `ms` milliseconds after a load as columns, each row a level, 1 the
// sound as it goes in: levels[((2 * from + to) * rows + row) * columns + column], from and to as above. Row 0 is the
// lowest: of the delays between lo and hi ms (a sound's moment is when it comes out; the EQ is flat; hi 0 is set to
// what the delays need), of the tones between lo and hi Hz, or the one row there is, the level of a pink noise. False for a
// type no LFO moves. The distortion behind a wah is heard as it treats a quiet sound.
enum class Sweep { Delay, Tone, Level };
bool sweepResponse(const uint8_t* common, int block, Sweep show, double ms, int columns, int rows, double& lo, double& hi, float* levels);

// Ours, for a plot (filter.cpp): the level in dB one filter leaves each of n tones at. The filter is the one that follows
// the common byte `at` (the first of two when wide): an EQ band's gain, or a low-pass's, high-pass's or wah's cutoff. It is
// found by moving that byte a step and looking which of the host's designs moves, and read from that design's words. A
// wah is heard at rest, all wet, by itself. The Harmonic Enhancer's HPF gives the whole enhancer, from its own program:
// the sound with its highs driven and mixed in. False when no filter follows the byte.
bool filterResponse(const uint8_t* common, int at, bool wide, const double* hz, int n, double* db);

// Ours, for the plots (filter.cpp): sets the common bytes c so that the wah of block 1 or 2 is heard by itself: all wet,
// with no distortion, EQ or delay, and what sweeps it (an LFO's depth or the sensitivity) at 0 unless `moving`. False
// for a type with no wah.
bool wahAlone(uint8_t* c, int block, bool moving);

// Ours, for a plot (sweep.cpp): what a touch wah in block 1 or 2 does over the first `ms` of a 500 Hz tone at `db` that
// stops halfway, heard by itself (wahAlone): `columns` moments, each the level of `rows` tones from lo to hi Hz a click
// let in then leaves, laid out as sweepResponse's. False for any other type.
bool touchResponse(const uint8_t* common, int block, double db, double ms, int columns, int rows, double lo, double hi, float* levels);

// Ours, for a plot (drive.cpp): what a compressor, gate, distortion, amp simulator, Lo-Fi or a wah's distortion in block 1 or 2 makes of a 500 Hz
// sine held at each of n levels in dB, 0 a full-scale word's peak: the level that comes out of the left, and when wanted
// into `wave` two periods of the sine at level `at` as it goes in and then as it comes out, DRIVE_WAVE samples each, 1
// full scale. The delay some end in is left out, and an auto wah's LFO held still. False for any other type.
constexpr int DRIVE_PERIOD = 96, DRIVE_WAVE = 2 * DRIVE_PERIOD;
bool driveResponse(const uint8_t* common, int block, const double* db, int n, double* out, double at, float* wave);

// Ours, for a plot (drive.cpp): how fast the gain of the same types follows a tone that steps from far below any threshold
// to full scale, the first n of db, and back, the next n: the gain in dB, -60 at the least, over the first ms[0] and
// ms[1] milliseconds, which it chooses to show the change.
bool dynamicsResponse(const uint8_t* common, int block, int n, double ms[2], double* db);
}
