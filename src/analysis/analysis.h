// analysis/analysis.h - how a patch sounds, measured: Bright or Dark from where its power sits, Fast or Slow from how
// its note starts (the character: tags of synp's format.md, section 5), on one scale for every bank.
//
// The patch is played as FSVR's probe: C4 at velocity 100 held 2 s, then 2 s of release, at the engine's 48 kHz
// (tools/fsvr_render.cpp's note), both channels' mean. It is measured as the FS1x editor measures a pack's clip
// (Montage src/formats/packs/src/clipCharacter.ts), with the describe step's measures (Montage src/resynth/src/describe):
//
// - centroid: the power-weighted mean of the third-octave bands' centre frequencies (50 Hz up, analyseNoise's bands
//   through a 1024-point Hann window every 10 ms), over the frames within 30 dB of the loudest;
// - attack: from the onset (levelOf's level every millisecond, onsetOf's first millisecond within 40 dB of the loudest,
//   or the start of a swell) to the first millisecond within 3 dB of the loudest of the half second after it.
//
// A probe is not a clip: one held note, not a riff, so FSVR's thresholds are its own (kThresholds), set from the
// factory set's spread as FS1x set its from its clips' (docs/patch_store.md). A probe that stays silent gets no tags.
#pragma once
#include "patchfiles/patchfiles.h"
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace fsvr::analysis {

// Bumped when the probe, a measure or a threshold changes, so that an analysis made before is made again.
constexpr int kVersion = 1;
constexpr const char* kRenderer = "fsvr probe C4";
constexpr double kRate = 48000.0;

// Where the tags start: Bright at a centroid of brightHz or more, Dark at darkHz or less, Fast at an attack of fastMs
// or less, Slow at slowMs or more. In between, no tag of the pair.
struct Thresholds {
    double brightHz, darkHz, fastMs, slowMs;
};
extern const Thresholds kThresholds;

// A bulk dump to load, and the part it goes to (a voice's; 0 for the rest).
struct Dump {
    std::vector<uint8_t> syx;
    int part = 0;
};

// What to load to hear an item of a bank, as the plug-in loads it (plugin.cpp's followPerf): a performance, then the
// voice each of its parts plays (its file's, else the factory's preset by bank and number, else the bank's Int voice
// by number; a folder's files do not number each other's), sent to that part, then its Fseq when its Fseq part is set
// (its file's, else the preset or the bank's Int one by number). A voice alone, to part 1. Empty for an Fseq, and for
// a voice's own performance (Item::ofVoice). factory holds the factory's performances, voices and Fseqs.
std::vector<Dump> dumpsOf(const Item& it, const Bank* bank, const Bank& factory);
// Whether dumpsOf gives it any: a voice, or a performance of its own (not an Fseq, nor one made for a voice).
bool analysable(const Item& it);

// The probe: a device in its init performance, loaded with the dumps in their order (a performance, the voice of
// each part it plays, its Fseq; or one voice, which plays alone on part 1), every part that has a receive channel
// played. Mono, 4 s at kRate.
std::vector<float> probe(const std::vector<Dump>& dumps);

struct Character {
    int centroidHz = 0;
    int attackMs = 0;
    bool silent = false;               // nothing louder than -100 dBFS: measured as nothing, tagged nothing
    std::vector<std::string> tags;     // character:Bright or Dark, character:Fast or Slow, or neither of a pair
};

double centroidOf(const std::vector<float>& x, double rate = kRate);
int attackOf(const std::vector<float>& x, double rate = kRate);
std::vector<std::string> tagsOf(double centroidHz, int attackMs);
Character measure(const std::vector<float>& x, double rate = kRate);

} // namespace fsvr::analysis
