// FSVR on Hollow: the FS1R engine (fsvrLib) behind the FSVR skin. The processor is a controller for fsvr::Device and nothing more (AGENTS.md): every param is a sysex parameter change into the engine, as the skin's data/fs1r_sysex.json addresses it, and what the engine holds comes back out of its own bulk dumps. Around that sit the parts of the GUI the FS1R never had: the bank manager (factory banks and a user library of .syx files, library.h, and its Save, Import and right-click menus), the morph square (four corner voices per part, blended into the one voice the engine plays), Import Audio (audio_fseq.h) and the output monitor.
//
// Threads: the audio thread sends param changes and MIDI and renders; a worker loads patches, files and
// libraries and brings what the engine did back into the params. ctl guards what both touch (the model of
// the engine's bytes, the morph corners); the audio thread only ever try-locks it.
#include <hollow/hollow.h>
#include "core/core.h"
#include "embedded_skin.h"
#include "analysis/store.h"
#include "audio_fseq.h"
#include "fsvr.h"
#include "display/display.h"
#include "display/egview.h"
#include "engine/tuning.h"
#include "library.h"
#include "library_adapter.h"
#include "library_browse.h"
#include "library_catalog.h"
#include "library_covers.h"
#include "synp/riff.h"
#include "synp/zip.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <thread>

namespace hollow {   // the factory banks, embedded by plugin/CMakeLists.txt
extern const EmbeddedFile kFactoryFiles[];
extern const size_t kFactoryFileCount;
}

namespace fsvr {

using hollow::Json;
using hollow::State;

// ---- small helpers ---------------------------------------------------------------------------------

static const char kB64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

static std::string b64(const uint8_t* d, size_t n) {
    std::string s;
    for (size_t i = 0; i < n; i += 3) {
        uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < n ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        for (int k = 0; k < 4; ++k) s += k <= (int)std::min<size_t>(n - i, 3) ? kB64[v >> (18 - 6 * k) & 63] : '=';
    }
    return s;
}

static std::vector<uint8_t> unb64(const std::string& s) {
    std::vector<uint8_t> out;
    uint32_t v = 0;
    int bits = 0;
    for (char c : s) {
        const char* p = std::strchr(kB64, c);
        if (!p || !c) continue;
        v = v << 6 | (uint32_t)(p - kB64);
        if ((bits += 6) >= 8) out.push_back((uint8_t)(v >> (bits -= 8)));
    }
    return out;
}

static const hollow::EmbeddedFile* factoryFile(const char* name) {
    for (size_t i = 0; i < hollow::kFactoryFileCount; ++i)
        if (!std::strcmp(hollow::kFactoryFiles[i].path, name)) return &hollow::kFactoryFiles[i];
    return nullptr;
}

static std::vector<uint8_t> factoryBytes(const char* name) {
    const hollow::EmbeddedFile* f = factoryFile(name);
    return f ? std::vector<uint8_t>(f->data, f->data + f->size) : std::vector<uint8_t>();
}

// The category riffs (plugin/riffs, ours): what Play plays for a patch with no riff of its own, by the FS1R's
// category in synp::kFs1rCodes' order, as Montage's CATEGORY_PHRASE picks a preview clip's. None plays keys.
static const char* const kCategoryRiffs[23] = {"keys", "keys", "bells", "organ", "keys", "bass", "strings", "strings",
                                               "brass", "slow-lead", "slow-lead", "lead", "pad", "held", "bells", "hit",
                                               "held", "hit", "keys", "pad", "keys", "held", "held"};

// A category riff's name as the Play button's tooltip says it: "slow-lead" is "Slow Lead".
static std::string riffLabel(const std::string& name) {
    std::string s = name;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '-') s[i] = ' ';
        if (i == 0 || s[i - 1] == ' ') s[i] = (char)std::toupper((unsigned char)s[i]);
    }
    return s;
}

// The analyser's store at path (analysis.json beside library-state.json), one for every instance in the process, as the
// library and its adapter are one: read once, the first time an instance asks.
static std::shared_ptr<fsvr::analysis::Store> sharedStore(const std::string& path) {
    static std::mutex m;
    static std::map<std::string, std::weak_ptr<fsvr::analysis::Store>> open;
    std::lock_guard<std::mutex> g(m);
    if (auto s = open[path].lock()) return s;
    auto s = std::make_shared<fsvr::analysis::Store>(path);
    s->load();
    open[path] = s;
    return s;
}

// The skin's own copy of a data file: HOLLOW_SKIN_DIR's when set (live editing), else the embedded one.
static std::string skinFile(const std::string& path) {
#if defined(_MSC_VER)
#pragma warning(suppress : 4996)
#endif
    const char* dir = std::getenv("HOLLOW_SKIN_DIR");
    if (dir && *dir) {
        std::vector<uint8_t> b;
        if (readFile(std::string(dir) + "/" + path, b)) return std::string(b.begin(), b.end());
    }
    for (size_t i = 0; i < hollow::kSkinFileCount; ++i)
        if (path == hollow::kSkinFiles[i].path) return std::string((const char*)hollow::kSkinFiles[i].data, hollow::kSkinFiles[i].size);
    return {};
}

// ---- the engine's bytes, and where each param lives in them ----------------------------------------

enum Area { System, Performance, Voice };

struct Model {
    uint8_t sys[76] = {}, perf[400] = {}, voice[4][608] = {};
    uint8_t* area(int a, int part) { return a == System ? sys : a == Performance ? perf : voice[part]; }
    // The engine's bulk dumps (Device::getState) into these; false if one was missing.
    bool parse(const std::vector<uint8_t>& s, std::vector<uint8_t>* fseq = nullptr) {
        int seen = 0;
        for (size_t i = 0; i + 11 < s.size();) {
            if (s[i] != 0xF0) { ++i; continue; }
            size_t j = i + 1;
            while (j < s.size() && s[j] != 0xF7) ++j;
            if (j >= s.size()) break;
            const int ah = s[i + 6];
            const uint8_t* d = s.data() + i + 9;
            const size_t n = j - 1 - (i + 9);
            if (ah == 0x00 && n >= 76) { std::memcpy(sys, d, 76); seen |= 1; }
            if (ah == 0x10 && n >= 400) { std::memcpy(perf, d, 400); seen |= 2; }
            if (ah >= 0x40 && ah <= 0x43 && n >= 608) { std::memcpy(voice[ah - 0x40], d, 608); seen |= 4 << (ah - 0x40); }
            if (ah == 0x60 && fseq) fseq->assign(d, d + n);
            i = j + 1;
        }
        return seen == 63;
    }
};

struct Field {
    int h = 0, m = 0, l = 0, shift = 0, width = 0, k = 0;
    bool wide = false;
    double x = 0;                  // "x": the byte is the plain value times x
    std::vector<int> raw;          // "raw": the byte of each label
    int area = -1, part = 0, off = 0;
    bool morph = false;            // a voice field that blends between the morph corners
    double min = 0;                // the param's minimum (labels index from it)

    int word(const uint8_t* b) const {
        int v = wide ? b[off] << 7 | b[off + 1] : b[off];
        return width ? v >> shift & ((1 << width) - 1) : v;
    }
    void set(uint8_t* b, int raw7) const {
        int v = wide ? b[off] << 7 | b[off + 1] : b[off];
        if (width) {
            const int mask = ((1 << width) - 1) << shift;
            v = (v & ~mask) | (raw7 << shift & mask);
        } else {
            v = raw7;
        }
        if (wide) { b[off] = (uint8_t)(v >> 7 & 0x7F); b[off + 1] = (uint8_t)(v & 0x7F); }
        else b[off] = (uint8_t)(v & 0x7F);
    }
    int toRaw(double plain) const {
        if (!raw.empty()) return raw[(size_t)std::clamp((int)std::lround(plain - min), 0, (int)raw.size() - 1)];
        if (x) return (int)std::lround(plain * x);
        return (int)std::lround(plain) + k;
    }
    double toPlain(int r) const {
        if (!raw.empty()) {
            for (size_t i = 0; i < raw.size(); ++i)
                if (raw[i] == r) return min + (double)i;
            return min;
        }
        if (x) return r / x;
        return r - k;
    }
    bool locate() {   // area and offset from the address
        if (h == 0 && m == 0 && l < 76) { area = System; off = l; }
        else if (h == 0x10 && m == 0) { area = Performance; off = l < 0x50 ? l : 80 + l - 0x50; }
        else if (h == 0x10 && m == 1) { area = Performance; off = 128 + l; }
        else if (h >= 0x30 && h <= 0x33 && m == 0) { area = Performance; off = 192 + 52 * (h - 0x30) + l; }
        else if (h >= 0x40 && h <= 0x43 && m == 0) { area = Voice; part = h - 0x40; off = l; }
        else if (h >= 0x60 && h <= 0x63 && m < 8) { area = Voice; part = h - 0x60; off = 112 + 62 * m + l; }
        else return false;
        return off + (wide ? 1 : 0) < (area == System ? 76 : area == Performance ? 400 : 608);
    }
};

static const char* const kCorner[4] = {"tl", "tr", "bl", "br"};   // A to D, the morph_edit values 0..3

// ---- the EG plots' curves ---------------------------------------------------------------------------

// The models behind the envelope plots, see "The envelopes" in docs/editor.md.
// display/egview.h calculates the curves; nothing is rendered.
// Inputs are param values: amp levels 0..99, pitch and filter levels -50..50, part offsets -64..63.
static const bool kEgModels = [] {
    auto model = [](int kind) {
        return [kind](const std::map<std::string, double>& in) {
            auto get = [&](const std::string& k, double zero) { return (in.count(k) ? in.at(k) : 0) + zero; };
            egview::Input e;
            e.egKind = kind;
            for (int i = 0; i < 4; i++) {
                e.L[i] = get("L" + std::to_string(i + 1), kind == egview::AMP ? 0 : 50);
                e.T[i] = get("T" + std::to_string(i + 1), 0);
            }
            e.init = get("init", 50);
            e.hold = get("hold", 0);
            e.timeScale = (int)get("timeScale", 0), e.velSens = (int)get("velocity", 0), e.range = (int)get("range", 0);
            static const char* const kAmp[4] = {"attack", "decay", "release", ""};
            static const char* const kPitch[4] = {"initOffset", "attackOffset", "releaseLevelOffset", "releaseOffset"};
            for (int i = 0; i < 4; i++) e.part[i] = (int)get(kind == egview::PITCH ? kPitch[i] : kAmp[i], 64);
            egview::EgCurve c = egview::curve(e);
            hollow::StageCurve out;
            out.t = std::move(c.t), out.v = std::move(c.v), out.keyOff = c.keyOff, out.corner = std::move(c.corner);
            out.lo = c.lo, out.hi = c.hi, out.db = kind == egview::AMP;
            return out;
        };
    };
    hollow::registerStageModel("fsvr.aeg", model(egview::AMP));
    hollow::registerStageModel("fsvr.peg", model(egview::PITCH));
    hollow::registerStageModel("fsvr.feg", model(egview::FILTER));
    return true;
}();

// ---- the processor ---------------------------------------------------------------------------------

class Fsvr final : public hollow::Processor {
public:
    explicit Fsvr(State& s) : st(s), base(s.size(), 0), sel(s.size(), 0), fields(s.size()) {
        buildFields();
        factory = readPatches(factoryBytes("fs1r_performances.syx"), "Yamaha FS1R");
        factory.voices = readPatches(factoryBytes("fs1r_presets.syx"), "").voices;
        factory.fseqs = readPatches(factoryBytes("fs1r_fseqs.syx"), "").fseqs;
        lib.builtin = builtinBanks();
        dev.setSampleRate(fsvr::ENGINE_RATE);
        // A fresh instance is what its params say (FSVR's init performance and voice): the engine takes
        // them as whole bulks, over its own init images for the bytes no param names.
        std::vector<uint8_t> dump;
        dev.getState(dump);
        model.parse(dump);
        for (size_t i = 0; i < st.size(); ++i) {
            base[i] = sel[i] = st.get(i);
            if (fields[i].area >= 0) fields[i].set(model.area(fields[i].area, fields[i].part), fields[i].toRaw(base[i]));
        }
        for (int p = 0; p < 4; ++p)
            for (auto& c : corners[p]) std::memcpy(c.data(), model.voice[p], 608);
        pushModel();
        loadsSeen = st.loads();
        lib.rescan(true);
        libraryError();
        openLibrary();
        indexKeys();
        readOptions();
        readState();
        // What the LCD and the browser name is what plays: the worker's first look loads the Init Patch (Options), else
        // that factory performance (A001), unless a session arrives first. The standalone's app brings back the state
        // it closed with as a session: Load Last Patch keeps it, and otherwise the Init Patch plays over it (restore).
        if (const std::string init = initFile(); !init.empty()) startup = init;
        else sel[(size_t)perfProgram] = std::nan("");
        st.setData("library.dir", (std::filesystem::u8path(lib.dir) / "").u8string());
        st.setData("fsvr.version", FSVR_VERSION);   // the About box's header
        st.setData("fsvr.contributors", contributors());
        followParams();
        writeLists();
        names();
        worker = std::thread([this] { run(); });
    }

    ~Fsvr() override {
        {
            std::lock_guard<std::mutex> g(wakeLock);
            quit = true;
        }
        wake.notify_all();
        worker.join();
        delete riffIn.exchange(nullptr);
        delete riffCur;
        for (auto& d : riffDone) delete d.exchange(nullptr);
        analyseStop = true;
        if (analyseThread.joinable()) analyseThread.join();
        if (analysing && analysed) analysed->save();   // what was measured before the instance went
    }

    void prepare(double rate, int) override {
        dev.setSampleRate(rate);
        hostRate = rate;
    }

    void midi(int frame, const uint8_t* b, int n) override {
        if (n == 1 && b[0] == 0xF8) hostClock = true;   // a host that sends clock keeps it, and the transport makes none
        queue(frame, b, n);
    }

    // A host hands a plug-in its tempo and song position, not MIDI clock (VST3, CLAP, AU), so the transport
    // makes the clock a Formant Sequence on MIDI clock steps by: 24 a quarter note at the song position's own
    // quarter notes while the host plays, and a Start where it starts (#108).
    void transportClock(int frames) {
        const bool on = !hostClock && transport.valid && transport.playing && transport.tempo > 0;
        if (on && !playing) { const uint8_t s = 0xFA; queue(0, &s, 1); }
        playing = on;
        if (!on) return;
        const double perFrame = transport.tempo / 60.0 * 24.0 / hostRate, c0 = transport.beats * 24.0;
        const uint8_t c = 0xF8;
        for (double k = std::ceil(c0); k < c0 + perFrame * frames; k += 1) queue((int)((k - c0) / perFrame), &c, 1);
        std::stable_sort(ev, ev + events, [](const Event& a, const Event& b) { return a.frame < b.frame; });
    }

    void queue(int frame, const uint8_t* b, int n) {
        if (n <= 0 || events >= kEvents || used + (size_t)n > arena.size()) return;
        std::memcpy(arena.data() + used, b, (size_t)n);
        ev[events++] = {frame, used, n};
        used += (size_t)n;
    }

    // The riff Play plays (riffPlay), on the audio thread, which takes no lock for it: the messages due in this block
    // queued where they fall, at the host's rate, as transportClock queues the clock's. A stop, a riff that follows
    // and its end let go of every note it holds and of its sustain, on the channels it used. The keyboard shows its
    // notes as it shows the host's.
    void riffClock(int frames) {
        const int was = events;
        if (riffStopWanted.exchange(false)) riffRelease(0);
        if (RiffPlay* n = riffIn.exchange(nullptr)) {
            riffRelease(0);
            riffCur = n;
            riffUs = 0;
            riffNext = 0;
        }
        if (riffCur) {
            const double span = frames * 1e6 / hostRate;
            const std::vector<synp::RiffEvent>& e = riffCur->events;
            for (; riffNext < e.size() && (double)e[riffNext].us < riffUs + span; ++riffNext) {
                const synp::RiffEvent& m = e[riffNext];
                const int ch = m.bytes[0] & 0x0F, kind = m.bytes[0] & 0xF0, note = m.bytes[1] & 127;
                if (kind == 0x90 && m.size == 3 && m.bytes[2]) {
                    if (riffHeld[ch][note] < 255) ++riffHeld[ch][note];
                } else if ((kind == 0x80 || kind == 0x90) && riffHeld[ch][note]) {
                    --riffHeld[ch][note];
                }
                riffChannels |= 1u << ch;
                if (kind == 0x80 || kind == 0x90) st.midiIn(m.bytes, m.size);
                queue(std::clamp((int)(((double)m.us - riffUs) * hostRate / 1e6), 0, frames - 1), m.bytes, m.size);
            }
            riffUs += span;
            if (riffNext >= e.size() && riffUs >= (double)riffCur->length) {   // played out
                riffEnded = riffCur->gen;
                riffRelease(frames - 1);
            }
        }
        if (events != was) std::stable_sort(ev, ev + events, [](const Event& a, const Event& b) { return a.frame < b.frame; });
    }

    void riffRelease(int frame) {   // audio thread: the riff's held notes off, its channels' sustain off, the riff handed back
        if (!riffCur) return;
        for (int ch = 0; ch < 16; ++ch) {
            for (int n = 0; n < 128; ++n)
                for (; riffHeld[ch][n]; --riffHeld[ch][n]) {
                    const uint8_t off[3] = {(uint8_t)(0x80 | ch), (uint8_t)n, 0};
                    st.midiIn(off, 3);
                    queue(frame, off, 3);
                }
            if (riffChannels >> ch & 1) {
                const uint8_t sustain[3] = {(uint8_t)(0xB0 | ch), 64, 0};
                queue(frame, sustain, 3);
            }
        }
        riffChannels = 0;
        for (auto& d : riffDone) {   // the worker frees it (riffTick); with every slot taken it is left, never freed here
            RiffPlay* none = nullptr;
            if (d.compare_exchange_strong(none, riffCur)) break;
        }
        riffCur = nullptr;
    }

    void process(const float* const*, float* const* out, int frames) override {
        const tuning::NoDenormals flush;
        if (const int s = (int)std::lround(get(speed)); s != speedSent) dev.setSpeed(speedSent = s);
        if (const int f = (int)std::lround(get(filter32)); f != filter32Sent) dev.setFilterPoly32((filter32Sent = f) != 0);
        if (const int n = (int)std::lround(get(polyOpt)); n != polySent) dev.setPolyphony(kPoly[polySent = std::clamp(n, 0, 3)]);
        // Master Volume, ours: a level on FSVR's output, 64 unity and 24 dB down at 0 and up at 128 (#67).
        if (const double g = get(masterVol); g != gainSent) dev.setGain(std::pow(10.0, ((gainSent = g) - 64.0) * 24.0 / 64.0 / 20.0));
        std::unique_lock<std::mutex> lk(ctl, std::try_to_lock);
        const unsigned loads = st.loads();
        const bool live = lk.owns_lock() && !(loads & 1) && loads == loadsSeen;
        if (live) syncParams();
        transportClock(frames);
        riffClock(frames);
        int at = 0;
        for (int e = 0; e < events; ++e) {
            const int t = std::clamp(ev[e].frame, at, frames);
            if (t > at) dev.process(out[0] + at, out[1] + at, t - at);
            at = t;
            handle(arena.data() + ev[e].at, ev[e].n, live);
        }
        events = 0;
        used = 0;
        if (at < frames) dev.process(out[0] + at, out[1] + at, frames - at);
        lk = {};
        const size_t r = ringAt;
        for (int i = 0; i < frames; ++i) ring[(r + (size_t)i) % ring.size()] = 0.5f * (out[0][i] + out[1][i]);
        ringAt = (r + (size_t)frames) % ring.size();
        st.setVoices(dev.activeVoices());
        while (dev.nextMidiOut(outMsg))
            if (sendMidi) sendMidi(std::max(frames - 1, 0), outMsg.data(), (int)outMsg.size());
    }

    // The engine and the morph corners go into the saved instance as text data.
    void saving() override {
        std::lock_guard<std::mutex> g(ctl);
        step();   // a session or a program change the worker has not reached yet is part of what is saved
        std::vector<uint8_t> dump;
        dev.getState(dump);
        st.setData("fsvr.engine", b64(dump.data(), dump.size()));
        std::vector<uint8_t> c;
        for (auto& part : corners)
            for (auto& v : part) c.insert(c.end(), v.begin(), v.end());
        st.setData("fsvr.morph", b64(c.data(), c.size()));
    }

private:
    State& st;
    fsvr::Device dev;
    std::vector<double> base;          // each param's value as the engine last had it (the audio thread's)
    std::vector<double> sel;           // and as the worker last acted on it (loads, pages, requests)
    std::vector<Field> fields;
    std::vector<int> fieldParams;      // params with a field, in skin order
    std::vector<int> voiceParams[4];   // a part's voice params
    Model model;
    std::array<std::array<uint8_t, 608>, 4> corners[4];
    int lastCorner[4] = {0, 0, 0, 0};  // the corner the pages show with Edit All
    Bank factory;
    Library lib;
    std::mutex ctl;
    unsigned loadsSeen = 0;
    unsigned adopted = 0;               // adopt()s so far: a load of any kind (the browser's first-row load waits on none)
    double hostRate = fsvr::ENGINE_RATE;
    bool hostClock = false, playing = false;   // transportClock
    // The riff Play plays: the worker hands one over through riffIn and asks for a stop through riffStopWanted; the
    // audio thread plays it (riffCur), says through riffEnded which one it played out, and hands it back through
    // riffDone for the worker to free. riffAsked and riffStopped are the worker's, under ctl.
    struct RiffPlay {
        std::vector<synp::RiffEvent> events;   // by time, in us from the start
        int64_t length = 0;                    // us
        unsigned gen = 0;                      // the worker's count of riffs asked for, this one's
    };
    std::atomic<RiffPlay*> riffIn{nullptr};
    std::atomic<bool> riffStopWanted{false};
    std::atomic<unsigned> riffEnded{0};
    std::atomic<RiffPlay*> riffDone[8]{};
    unsigned riffAsked = 0, riffStopped = 0;
    RiffPlay* riffCur = nullptr;                // the audio thread's
    double riffUs = 0;                          // where it is, in us
    size_t riffNext = 0;                        // its next message
    uint8_t riffHeld[16][128] = {};             // the notes it holds, by channel: note ons less note offs
    uint32_t riffChannels = 0;                  // the channels it sent on, a bit each

    // params by id
    int P(const std::string& id) const { return st.indexOf(id); }
    int perfProgram = -1, perfBank = -1, perfUser = -1, fseqBank = -1, fseqNumber = -1, fseqUser = -1, fseqPart = -1, fseqPos = -1, panic = -1;
    int partBank[4], partProgram[4], partUser[4], morphX[4], morphY[4], jitterX[4], jitterY[4], morphSeed[4], morphEdit[4];
    int browseBank = -1, browseCategory = -1, browsePerf = -1, browseFseq = -1, browseVoice[4], knob[4];
    int browseFocus = -1, partOn[4];   // the Parts page's voice field (the part, from 1) and its lamps
    int perfCategory = -1, edited = -1, saveBank = -1, itemCategory = -1, itemReadonly = -1, itemKind = -1, itemFile = -1, bankReadonly = -1;
    int analyseOn = -1;   // an analysis runs: the menus offer Stop Analysing in place of their Analyse items
    // The user performance, each part's user voice and the user Fseq loaded, by U number: what the browser lights.
    // The params hold the same numbers up to their 16,384, a host's range; the library has no such limit.
    int userPerf = 0, userVoice[4] = {0, 0, 0, 0}, userFseq = 0;
    std::string voiceShown[4];         // each part's voice name as last published (part.voice.pN)
    std::string lcdShown;              // the LCD's performance line as last published (live.lcd.perf)
    // Options (page_options): kept for every instance, not with a session, in <Documents>/FSVR/Settings.json under
    // these keys, then "scale", the GUI scale a new window opens at
    static constexpr std::pair<const char*, const char*> kOptions[] = {
        {"keysTop", "gui.keys_top"}, {"egModern", "gui.eg_modern"}, {"loadLast", "opt.load_last"}, {"speed", "opt.speed"}, {"filter32", "opt.filter32"},
        {"poly", "opt.poly"}};
    static constexpr size_t kScale = sizeof kOptions / sizeof kOptions[0];
    static constexpr int kPoly[4] = {32, 64, 96, 128};   // opt.poly's steps, the voices Device::setPolyphony gets
    double options[kScale + 1] = {};   // as Settings.json has them
    int loadLast = -1, speed = -1, filter32 = -1, polyOpt = -1, masterVol = -1;
    int speedSent = -1, filter32Sent = -1, polySent = -1;   // the audio thread's: the speed, filter voices and polyphony the engine has
    double gainSent = -1;                                    // and the Master Volume it has
    bool standalone = st.data("live.standalone") == "1";   // the format layer says so before we start
    std::string startup;               // the Init Patch's file a fresh instance plays first, if not A001
    bool restoredOnce = false;         // a session has come back since we started
    const std::chrono::steady_clock::time_point created = std::chrono::steady_clock::now();

    // MIDI waiting for its place in the block
    static constexpr int kEvents = 1024;
    struct Event { int frame; size_t at; int n; };
    Event ev[kEvents];
    int events = 0;
    std::vector<uint8_t> arena = std::vector<uint8_t>(1 << 17);
    size_t used = 0;
    std::vector<uint8_t> outMsg = std::vector<uint8_t>(64);
    std::array<uint8_t, 619> voiceBulk;
    int bankMsb[16], bankLsb[16];
    int perfBankSel = -1;              // the performance bank a bank select chose (0x40 Int .. 0x43 PrC)
    uint32_t noise[4] = {1, 1, 1, 1};  // per part, the morph jitter's generator
    int seedSeen[4] = {-1, -1, -1, -1};
    std::atomic<int> lastNote{-1};
    std::atomic<bool> adoptWanted{false};
    std::atomic<int> hostVoices{0};    // parts whose voice the host sent since the worker last adopted, a bit each

    // the output, for the harmonic display
    std::vector<float> ring = std::vector<float>(8192);
    std::atomic<size_t> ringAt{0};

    std::thread worker;
    std::mutex wakeLock;
    std::condition_variable wake;
    bool quit = false;
    bool notify = false;               // the worker changed params; the host re-reads them
    std::vector<int> browsed[3];       // the browsed bank's rows as U numbers: performances, voices, Fseqs
    std::vector<uint8_t> fseqShown;    // the Fseq the page's display last had
    int messageTicks = 0;              // worker ticks until the status line clears
    std::string libError;              // the library's read error the status line last showed
    uint8_t waveVoice[4][608] = {};    // each part's voice as the operator panel's waves were last drawn from it
    bool waveDrawn[4] = {};
    float scopeShown[32] = {};         // the harmonics the monitor last published
    bool scopeDrawn = false;
    int levelShown[4][17] = {};        // each part's levels as last published, in hundredths: 16 operators, then the part
    std::atomic<int> userPerfs{0};     // lib.perfs.size() for the audio thread, which never touches the library itself

    // ---- setup -----------------------------------------------------------------------------------

    void buildFields() {
        Json table;
        std::string err;
        if (!hollow::parseJson(skinFile("data/fs1r_sysex.json"), table, &err)) std::fprintf(stderr, "FSVR: fs1r_sysex.json: %s\n", err.c_str());
        for (auto& m : table.members) {
            const int i = st.indexOf(m.first);
            if (i < 0) continue;
            const Json& j = m.second;
            Field f;
            f.h = j["a"][0].integer();
            f.m = j["a"][1].integer();
            f.l = j["a"][2].integer();
            f.shift = j["s"].integer();
            f.width = j["w"].integer();
            f.wide = j["wide"].flag();
            f.k = j["k"].integer();
            f.x = j["x"].num();
            for (auto& r : j["raw"].items) f.raw.push_back(r.integer());
            f.min = st.def((size_t)i).min;
            if (!f.locate()) continue;
            if (f.area == Voice) {
                // Switches and choices come from the nearest corner, amounts blend (docs/editor.md, The morph square).
                const std::string& id = m.first;
                const auto& labels = st.def((size_t)i).labels;
                const bool choice = (!labels.empty() && labels.size() <= 24) || id.find(".alg.") != std::string::npos ||
                                    id.find(".fseq_track.") != std::string::npos || id.find("_ctrl.") != std::string::npos && id.find(".op.") != std::string::npos;
                f.morph = !choice;
                voiceParams[f.part].push_back(i);
            }
            fields[(size_t)i] = f;
            fieldParams.push_back(i);
        }
        perfProgram = P("perf.program"); perfBank = P("perf.bank"); perfUser = P("perf.user");
        fseqBank = P("fseq.bank"); fseqNumber = P("fseq.number"); fseqUser = P("fseq.user"); fseqPart = P("fseq.part"); fseqPos = P("fseq.position");
        panic = P("gui.panic");
        perfCategory = P("perf.category"); edited = P("gui.edited"); saveBank = P("save.bank");
        loadLast = P("opt.load_last"); speed = P("opt.speed"); filter32 = P("opt.filter32"); polyOpt = P("opt.poly"); masterVol = P("master.volume");
        itemCategory = P("item.category"); itemReadonly = P("item.readonly"); itemKind = P("item.kind"); itemFile = P("item.file"); bankReadonly = P("bank.readonly");
        analyseOn = P("analyse.on");
        browseBank = P("browse.bank"); browseCategory = P("browse.category"); browsePerf = P("browse.perf"); browseFseq = P("browse.fseq");
        browseFocus = P("browse.focus");
        browseRow = P("browse.row"); quickRow = P("quick.row"); browseAll = P("browse.all"); browseQuick = P("browse.quick");
        browseShow = P("browse.show"); browseFold = P("browse.fold"); canPrev = P("browse.can_prev"); canNext = P("browse.can_next");
        browseSimilar = P("browse.similar");
        infoStar = P("info.star"); infoJunk = P("info.junk"); infoMark = P("info.mark"); infoKind = P("info.kind"); infoRiff = P("info.riff");
        for (int p = 0; p < 4; ++p) infoPartOn[p] = P(("info.part." + std::to_string(p + 1) + ".on").c_str());
        for (int k = 0; k < 9; ++k) browseFilter[k] = P(kBrowseFilters[k].param);
        for (int p = 0; p < 4; ++p) {
            const std::string s = "p" + std::to_string(p + 1);
            partBank[p] = P("part.bank." + s); partProgram[p] = P("part.program." + s); partUser[p] = P("part.user." + s);
            morphX[p] = P("part.morph_x." + s); morphY[p] = P("part.morph_y." + s);
            jitterX[p] = P("part.morph_jitter_x." + s); jitterY[p] = P("part.morph_jitter_y." + s);
            morphSeed[p] = P("part.morph_seed." + s); morphEdit[p] = P("part.morph_edit." + s);
            browseVoice[p] = P("browse.voice." + s);
            partOn[p] = P("part.on." + s);
            knob[p] = P("knob." + std::to_string(p + 1));
        }
        for (int c = 0; c < 16; ++c) bankMsb[c] = bankLsb[c] = -1;
    }

    double get(int i) const { return i >= 0 ? st.get((size_t)i) : 0; }
    void putUser(int param, int& loaded, int n) { loaded = n; put(param, n); }   // a U number, past the param's range too
    void put(int i, double v) {   // a value read back from the engine: it has it already, and no action follows
        if (i < 0) return;
        if (i == browseBank && v != get(i)) st.setData("live.browse.filter", "");   // a bank the processor opens (an import, a save) opens unfiltered too
        st.set((size_t)i, v);
        base[(size_t)i] = sel[(size_t)i] = st.get((size_t)i);
        notify = true;
    }
    void choose(int i, double v) {   // a value the processor picks as a user would: the engine hears it like any edit
        if (i < 0) return;
        st.set((size_t)i, v);
        sel[(size_t)i] = st.get((size_t)i);
        notify = true;
    }
    // The morph square is off until it works: every edit reaches all four corners (Edit All), so they stay
    // one voice and the blend is that voice wherever the position params sit.
    // int edit(int p) const { return std::clamp((int)std::lround(get(morphEdit[p])), 0, 4); }
    int edit(int) const { return 4; }

    // ---- to the engine ------------------------------------------------------------------------------

    // dev_ is the FS1R's device number, its own or 16 for all: the one the engine has, which for a change of the device number itself is the old one, since the engine refuses a message addressed to the new.
    void send(const Field& f, const uint8_t* bytes) { send(f, bytes, model.sys[0x49]); }
    void send(const Field& f, const uint8_t* bytes, int dev_) {
        const int v = f.wide ? bytes[f.off] << 7 | bytes[f.off + 1] : bytes[f.off];
        const uint8_t m[10] = {0xF0, 0x43, (uint8_t)(0x10 | (dev_ < 16 ? dev_ : 0)), 0x5E, (uint8_t)f.h, (uint8_t)f.m, (uint8_t)f.l,
                               (uint8_t)(v >> 7 & 0x7F), (uint8_t)(v & 0x7F), 0xF7};
        dev.sendMidi(m, 10);
    }

    void sendVoice(int p, const uint8_t* v) {   // one bulk to the part's voice: the engine decodes it once
        voiceBulk = {0xF0, 0x43, 0x00, 0x5E, 0x04, 0x60, (uint8_t)(0x40 + p), 0x00, 0x00};
        std::memcpy(voiceBulk.data() + 9, v, 608);
        int sum = 0;
        for (size_t i = 4; i < 617; ++i) sum += voiceBulk[i];
        voiceBulk[617] = (uint8_t)(-sum & 0x7F);
        voiceBulk[618] = 0xF7;
        dev.sendMidi(voiceBulk.data(), voiceBulk.size());
    }

    void pushModel() {   // the whole model as bulks
        for (auto& m : {bulk(0x00, 0, 0, model.sys, 76), bulk(0x10, 0, 0, model.perf, 400)}) dev.sendMidi(m.data(), m.size());
        for (int p = 0; p < 4; ++p) sendVoice(p, model.voice[p]);
    }

    // The morph corners of part p blended at (x, y) in 0..1, y up: amounts weighted by nearness to each
    // corner, everything else from the nearest.
    void blend(int p, double x, double y, uint8_t* out) const {
        x = std::clamp(x, 0.0, 1.0);
        y = std::clamp(y, 0.0, 1.0);
        const double w[4] = {(1 - x) * y, x * y, (1 - x) * (1 - y), x * (1 - y)};
        const int near = (int)(std::max_element(w, w + 4) - w);
        std::memcpy(out, corners[p][near].data(), 608);
        for (int i : voiceParams[p]) {
            const Field& f = fields[(size_t)i];
            if (!f.morph) continue;
            double v = 0;
            for (int c = 0; c < 4; ++c) v += w[c] * f.word(corners[p][c].data());
            f.set(out, (int)std::lround(v));
        }
    }
    void position(int p, double& x, double& y) const { x = get(morphX[p]) / 100; y = get(morphY[p]) / 100; }
    bool cornersDiffer(int p) const {
        for (int c = 1; c < 4; ++c)
            if (corners[p][c] != corners[p][0]) return true;
        return false;
    }

    // The part's blended voice to the engine, when it differs from what the engine has.
    void remorph(int p) {
        uint8_t v[608];
        double x, y;
        position(p, x, y);
        blend(p, x, y, v);
        if (std::memcmp(v, model.voice[p], 608) == 0) return;
        std::memcpy(model.voice[p], v, 608);
        sendVoice(p, v);
    }

    // Audio thread: every param that moved since the engine last heard of it.
    void syncParams() {
        bool morphed[4] = {false, false, false, false};
        for (int i : fieldParams) {
            const double v = st.get((size_t)i);
            if (v == base[(size_t)i]) continue;
            base[(size_t)i] = v;
            if (edited >= 0) st.set((size_t)edited, 1);   // the performance differs from what was loaded or saved
            const Field& f = fields[(size_t)i];
            const int raw = f.toRaw(v);
            if (f.area != Voice) {
                uint8_t* b = model.area(f.area, 0);
                const int heard = model.sys[0x49];
                f.set(b, raw);
                send(f, b, heard);
                continue;
            }
            const int p = f.part, e = edit(p);
            for (int c = 0; c < 4; ++c)
                if (e == 4 || e == c) f.set(corners[p][c].data(), raw);
            if (!f.morph) {   // a choice: the nearest corner's, the rest by the blend
                morphed[p] = true;
                continue;
            }
            double x, y;
            position(p, x, y);
            const double w[4] = {(1 - x) * y, x * y, (1 - x) * (1 - y), x * (1 - y)};
            double b = 0;
            for (int c = 0; c < 4; ++c) b += w[c] * f.word(corners[p][c].data());
            if ((int)std::lround(b) == f.word(model.voice[p])) continue;
            f.set(model.voice[p], (int)std::lround(b));
            send(f, model.voice[p]);
        }
        for (int p = 0; p < 4; ++p) {
            // the morph square is off: a position change moves nothing
            // for (int i : {morphX[p], morphY[p]})
            //     if (i >= 0 && st.get((size_t)i) != base[(size_t)i]) {
            //         base[(size_t)i] = st.get((size_t)i);
            //         morphed[p] = true;
            //     }
            if (morphed[p]) remorph(p);
            if (knob[p] >= 0 && st.get((size_t)knob[p]) != base[(size_t)knob[p]]) {   // KN1..KN4 on their control numbers
                base[(size_t)knob[p]] = st.get((size_t)knob[p]);
                const int cc = model.sys[0x16 + p], v = std::clamp((int)std::lround(base[(size_t)knob[p]]), 0, 127);
                for (int ch : listeningChannels()) {
                    const uint8_t m[3] = {(uint8_t)(0xB0 | ch), (uint8_t)cc, (uint8_t)v};
                    dev.sendMidi(m, 3);
                }
            }
        }
    }

    // ---- MIDI --------------------------------------------------------------------------------------

    int perfChannel() const { return model.sys[0x09]; }   // 0..15, 16 all, 127 off
    bool listens(int p, int ch) const {                    // Synth::part_listens
        const int rc = model.perf[192 + 52 * p + 4], mx = model.perf[192 + 52 * p + 3], pc = perfChannel();
        if (rc == 0x7F) return false;
        if (rc == 0x10) return pc == 0x10 || (pc != 0x7F && ch == pc);
        if (p < 2 && rc <= 0x0F && mx <= 0x0F && mx > rc) return ch >= rc && ch <= mx;   // Rcv Max, parts 1 and 2 (Part::rcvMax)
        return rc == ch;
    }
    std::vector<int> listeningChannels() const {
        std::vector<int> out;
        for (int ch = 0; ch < 16; ++ch)
            for (int p = 0; p < 4; ++p)
                if (listens(p, ch)) { out.push_back(ch); break; }
        return out;
    }

    void handle(const uint8_t* b, int n, bool live) {
        const int st8 = b[0] & 0xF0, ch = b[0] & 0x0F;
        if (b[0] == 0xF0) {                       // a patch or parameter change from an editor
            if (n >= 9 && b[1] == 0x43 && b[3] == 0x5E) {   // a part's voice, bulk or parameter change, at address high 40..43
                const int ah = (b[2] & 0xF0) == 0x10 ? b[4] : b[6];
                if (ah >= 0x40 && ah <= 0x43) hostVoices.fetch_or(1 << (ah - 0x40));
            }
            dev.sendMidi(b, (size_t)n);
            adoptWanted = true;
            return;
        }
        if (st8 == 0x90 && n >= 3 && b[2]) {
            lastNote = b[1];
            // for (int p = 0; p < 4 && live; ++p) jitter(p, ch);   // the morph square is off
        }
        if (st8 == 0xB0 && n >= 3) {
            const int cc = b[1], v = b[2];
            if (cc == 0) bankMsb[ch] = v;
            if (cc == 32) {                        // the engine's own rule (midi.cpp control_change)
                bankLsb[ch] = v;
                if (model.sys[0x12] && bankMsb[ch] == 0x3F) {
                    if (v >= 0x40 && v <= 0x43) perfBankSel = v;
                    for (int p = 0; p < 4; ++p)
                        if (v <= 0x0B && listens(p, ch)) st.set((size_t)partBank[p], v + 1);
                }
            }
            if (cc != 64 && cc != 11) adoptWanted = true;   // most write a part byte; the wheel moves the bytes its sets edit
        }
        // A controller source moves the part bytes its sets edit (destinations 17 to 33, Synth::ctrl_write), which
        // the editor then shows: the wheel above, and the bend and aftertouch here.
        if (st8 == 0xE0 || st8 == 0xD0 || st8 == 0xA0) adoptWanted = true;
        if (st8 == 0xC0 && n >= 2) {
            programChange(ch, b[1]);
            return;                               // the engine loads programs only out of an EPROM
        }
        dev.sendMidi(b, (size_t)n);
    }

    // Program change as the FS1R takes it, out of the factory banks and the user library: on the performance channel in Performance mode a performance of the bank selected (Int = the user's), in Multi mode a voice for each part on the channel, from its bank.
    void programChange(int ch, int prog) {
        if (!model.sys[0x13]) return;              // program change receive off
        const int pc = perfChannel();
        if (model.sys[0x08] == 0) {
            if (!(pc == 0x10 || (pc != 0x7F && ch == pc))) return;
            int bank = perfBankSel;
            if (bank < 0x40) bank = get(perfBank) == 1 ? 0x40 : 0x41 + (int)get(perfProgram) / 128;
            if (bank == 0x40) {
                if (prog + 1 <= userPerfs.load()) { st.set((size_t)perfUser, prog + 1); st.set((size_t)perfBank, 1); }
            } else {
                st.set((size_t)perfProgram, (bank - 0x41) * 128 + prog);
                st.set((size_t)perfBank, 0);
            }
            return;
        }
        for (int p = 0; p < 4; ++p) {
            if (!listens(p, ch) || get(partBank[p]) == 0) continue;
            if (get(partBank[p]) == 1) st.set((size_t)partUser[p], prog + 1);
            else st.set((size_t)partProgram[p], prog + 1);
        }
    }

    // Morph random: each note nudges the part's position by up to the random amounts, from its seed.
    void jitter(int p, int ch) {
        const double jx = get(jitterX[p]) / 100, jy = get(jitterY[p]) / 100;
        if ((jx <= 0 && jy <= 0) || !listens(p, ch) || !cornersDiffer(p)) return;
        const int seed = (int)get(morphSeed[p]);
        if (seed != seedSeen[p]) { seedSeen[p] = seed; noise[p] = 2654435761u * (uint32_t)(seed + 1); }
        auto rnd = [&] { noise[p] = noise[p] * 1664525u + 1013904223u; return (noise[p] >> 8) / double(1 << 24) * 2 - 1; };
        double x, y;
        position(p, x, y);
        const double dx = rnd() * jx, dy = rnd() * jy;
        uint8_t v[608];
        blend(p, x + dx, y + dy, v);
        if (std::memcmp(v, model.voice[p], 608) == 0) return;
        std::memcpy(model.voice[p], v, 608);
        sendVoice(p, v);
    }

    // ---- the worker --------------------------------------------------------------------------------

    void run() {
        auto tick = std::chrono::steady_clock::now();
        int n = 0;
        for (;;) {
            {
                std::unique_lock<std::mutex> w(wakeLock);
                if (wake.wait_until(w, tick += std::chrono::milliseconds(33), [this] { return quit; })) return;
            }
            {
                std::lock_guard<std::mutex> g(ctl);
                step();
            }
            requests();
            analyseTick();
            if (fseqPos >= 0) st.set((size_t)fseqPos, dev.fseqPosition());   // the Fseq page's playback line
            if (++n % 30 == 0) {   // under ctl: a rescan rebuilds the banks a host's save reads
                std::lock_guard<std::mutex> g(ctl);
                if (lib.rescan()) writeLists();
                libraryError();
                catalog();
            }
            if (n % 10 == 0) watchOptions();
            {
                std::lock_guard<std::mutex> g(ctl);
                browse();
                riffTick();
            }
            if (n % 2 == 0) harmonics();
            if (n % 3 == 1) waves();
            levels();
            if (messageTicks && --messageTicks == 0) st.setData("live.message", "");
            if (notify && n % 8 == 0) {   // at most four times a second: a rescan of 3,000 params is not free for a host
                notify = false;
                if (paramsChanged) paramsChanged();
            }
        }
    }

    void step() {   // under ctl: a session that arrived, what the engine did, what the params ask for
        const unsigned loads = st.loads();
        if (!(loads & 1) && loads != loadsSeen) restore(loads);
        if (!startup.empty()) {
            // A performance the host chose before this first tick is what the instance plays; the Init Patch
            // would put the user bank under it, and the selectors below would then look for the host's
            // number among the user's performances.
            bool chosen = false;
            for (int i : {perfProgram, perfBank, perfUser}) chosen |= i >= 0 && st.get((size_t)i) != sel[(size_t)i];
            if (!chosen) playInit(startup);
            startup.clear();
        }
        if (adoptWanted.exchange(false)) adopt(true);
        selectors();
        voiceNames();
        lcdPerf();
    }

    // The LCD's performance line: the preset it was loaded as while the engine still holds that name, else the
    // engine's own name, so a performance bulk from the host or a rename shows what plays.
    void lcdPerf() {
        const std::string n = perfName(), user = st.data("perf.user.name");
        std::string s = n;
        if (get(perfBank) == 1) {
            if (trimmed(user.substr(0, 12)) == n) s = user;   // a patch file's name can run past the 12 bytes
        } else {
            const std::string label = st.text((size_t)perfProgram, get(perfProgram));   // "A001 Zap !"
            if (label.size() > 5 && trimmed(label.substr(5)) == n) s = label;
        }
        if (s != lcdShown) st.setData("live.lcd.perf", lcdShown = s);
    }

    // The user items a session or a fresh instance names, from its params (which stop at 16,384).
    void followParams() {
        userPerf = (int)get(perfUser);
        userFseq = (int)get(fseqUser);
        for (int p = 0; p < 4; ++p) userVoice[p] = (int)get(partUser[p]);
    }

    // Each part's voice by its name, "off" for a part with no voice bank, its bank and number for one whose voice
    // has no name (an empty internal slot reads "Int 14"): the Parts page's Voice and the LCD
    // show the voice itself, whatever bank or number it came from.
    void voiceNames() {
        for (int p = 0; p < 4; ++p) {
            std::string n = "off";
            if (get(partBank[p]) != 0) {
                n.clear();
                for (int k = 0; k < 10; ++k) n += model.voice[p][k] >= 32 && model.voice[p][k] < 127 ? (char)model.voice[p][k] : ' ';
                while (!n.empty() && n.back() == ' ') n.pop_back();
                if (n.empty()) {   // no voice came back named (an empty internal slot): the bank and number, as the browser writes them
                    const int b = (int)get(partBank[p]), num = (int)get(partProgram[p]);
                    char code[16];
                    if (b == 1) std::snprintf(code, sizeof code, "Int %d", num);
                    else std::snprintf(code, sizeof code, "%c%03d", 'A' + b - 2, num);
                    n = code;
                }
            }
            if (n != voiceShown[p]) st.setData("part.voice.p" + std::to_string(p + 1), voiceShown[p] = n);
        }
    }

    // The About box's credit line for the repository's other contributors (plugin/generated/contributors.txt).
    static std::string contributors() {
        const std::vector<uint8_t> b = factoryBytes("contributors.txt");
        std::string s(b.begin(), b.end());
        while (!s.empty() && (s.back() == '\n' || s.back() == '\r' || s.back() == ' ')) s.pop_back();
        return s;
    }

    // A session came back: the engine as it was saved, the corners too, and every param as the host holds it.
    void restore(unsigned loads) {
        loadsSeen = loads;
        startup.clear();
        // clap-wrapper's standalone loads the state it saved when it last closed, as it starts (entry.cpp); a later
        // restore is a Load State the user chose, and in a host the session is the session.
        // ponytail: "as it starts" is the first restore within 3 s of our construction
        const bool reopened = standalone && !restoredOnce && std::chrono::steady_clock::now() - created < std::chrono::seconds(3);
        restoredOnce = true;
        for (auto& v : voiceShown) v.assign(1, '\0');   // the session brought back the names it saved, maybe stale: publish ours again
        lcdShown.assign(1, '\0');                       // State::load cleared live.lcd.perf: publish it again
        const std::vector<uint8_t> eng = unb64(st.data("fsvr.engine"));
        // const std::vector<uint8_t> mor = unb64(st.data("fsvr.morph"));
        for (size_t i = 0; i < st.size(); ++i) sel[i] = st.get(i);
        riffOff();
        if (!eng.empty()) {
            dev.allNotesOff();
            dev.setState(eng.data(), eng.size());
            std::vector<uint8_t> fseq;
            model.parse(eng, &fseq);
            showFseq(fseq);
            for (size_t i = 0; i < st.size(); ++i) base[i] = st.get(i);
        } else {
            for (double& b : base) b = std::nan("");   // an older session: send every param again
        }
        for (int p = 0; p < 4; ++p)
            for (int c = 0; c < 4; ++c)
                // the morph square is off: a session's saved corners give way to the voice it plays
                // if (mor.size() == 4 * 4 * 608) std::memcpy(corners[p][c].data(), mor.data() + (size_t)(p * 4 + c) * 608, 608);
                // else
                std::memcpy(corners[p][c].data(), model.voice[p], 608);
        st.setData("live.message", "");
        st.setData("fsvr.version", FSVR_VERSION);   // a session saved by another version carries its number
        st.setData("fsvr.contributors", contributors());
        followParams();
        writeLists();
        names();
        applyOptions();
        if (reopened && get(loadLast) == 0) playInitPatch();   // Load Last Patch off: the standalone opens on the Init Patch
    }

    // What the engine holds, back into the params: every field whose bytes changed under us (a load, a
    // bulk from the host, a controller that writes a part byte). A changed voice goes into the morph
    // corners the part edits (all four with Edit All) and the part plays the blend again.
    void adopt(bool fromHost = false) {
        ++adopted;
        std::vector<uint8_t> dump, fseq;
        dev.getState(dump);
        Model now;
        if (!now.parse(dump, &fseq)) return;
        showFseq(fseq);
        // A part whose bank or number the host changed with no voice behind it: a performance bulk or parameter change, or a bank select. The FS1R loads that voice from its memory, and the engine only from an EPROM, which the plug-in has not got. The plug-in's own loads bring their voices themselves.
        const int sent = fromHost ? hostVoices.exchange(0) : ~0;
        bool bare[4] = {};
        for (int p = 0; p < 4; ++p) {
            const int at = 192 + 52 * p;
            bare[p] = !(sent & 1 << p) && (now.perf[at + 1] != model.perf[at + 1] || now.perf[at + 2] != model.perf[at + 2]) &&
                      std::memcmp(now.voice[p], model.voice[p], 608) == 0;
        }
        for (int i : fieldParams) {
            const Field& f = fields[(size_t)i];
            if (f.area == Voice) continue;
            const int was = f.word(model.area(f.area, 0)), is = f.word(now.area(f.area, 0));
            if (was != is) put(i, f.toPlain(is));
        }
        std::memcpy(model.sys, now.sys, 76);
        std::memcpy(model.perf, now.perf, 400);
        bool loaded = false;
        for (int p = 0; p < 4; ++p) {
            if (!bare[p]) continue;
            const int vb = now.perf[192 + 52 * p + 1], prog = now.perf[192 + 52 * p + 2], fv = factoryVoice(vb, prog);
            if (fv >= 0 && fv < (int)factory.voices.size()) {
                loadVoiceItem(factory.voices[(size_t)fv], p);
                loaded = true;
            } else if (const Item* u = vb == 1 ? lib.voice(prog + 1) : nullptr) {
                loadVoiceItem(*u, p);
                putUser(partUser[p], userVoice[p], prog + 1);
                loaded = true;
            }
        }
        if (loaded) {   // the voices just loaded, read back as any other change is
            adopt();
            return;
        }
        st.setData("perf.name", perfName());
        for (int p = 0; p < 4; ++p) {
            if (std::memcmp(now.voice[p], model.voice[p], 608) == 0) continue;
            const int e = edit(p);
            for (int c = 0; c < 4; ++c)
                if (e == 4 || e == c) std::memcpy(corners[p][c].data(), now.voice[p], 608);
            std::memcpy(model.voice[p], now.voice[p], 608);
            remorph(p);
            show(p);
        }
    }

    // The Fseq page's display draws the loaded Fseq from text data fseq.display, an entry in the form of
    // the skin's data/fseqs.json: per frame the pitch and each track's frequency (the word's high byte) and
    // level, as hex strings of one byte a frame.
    void showFseq(const std::vector<uint8_t>& d) {
        if (d == fseqShown) return;
        fseqShown = d;
        if (d.size() < 32 + 50) { st.setData("fseq.display", ""); return; }
        const int total = (int)(d.size() - 32) / 50, end = d[0x1E] << 7 | d[0x1F];
        const int n = end ? std::min(total, end + 1) : total;
        auto hex = [&](int at) {
            std::string h;
            char b[3];
            for (int k = 0; k < n; ++k) { std::snprintf(b, sizeof b, "%02x", d[32 + (size_t)k * 50 + (size_t)at]); h += b; }
            return "\"" + h + "\"";
        };
        auto tracks = [&](int at) {
            std::string t = "[";
            for (int i = 0; i < 8; ++i) t += (i ? "," : "") + hex(at + i);
            return t + "]";
        };
        st.setData("fseq.display", "{\"frames\":" + std::to_string(n) + ",\"pitch\":" + hex(0) + ",\"vfreq\":" + tracks(2) + ",\"vlevel\":" + tracks(0x12) +
                                        ",\"ufreq\":" + tracks(0x1A) + ",\"ulevel\":" + tracks(0x2A) + "}");
    }

    // The pages show the corner a part edits: the picked one, or with Edit All the last one picked.
    void show(int p) {
        const int e = edit(p), c = e < 4 ? e : lastCorner[p];
        for (int i : voiceParams[p]) put(i, fields[(size_t)i].toPlain(fields[(size_t)i].word(corners[p][c].data())));
        names();
    }

    void names() {
        for (int p = 0; p < 4; ++p)
            for (int c = 0; c < 4; ++c) {
                std::string n;
                for (int k = 0; k < 10; ++k) n += corners[p][c][(size_t)k] >= 32 && corners[p][c][(size_t)k] < 127 ? (char)corners[p][c][(size_t)k] : ' ';
                while (!n.empty() && n.back() == ' ') n.pop_back();
                st.setData("morph.p" + std::to_string(p + 1) + "." + kCorner[c], n);
            }
    }

    bool moved(int i) {   // a param the worker acts on changed since it last looked
        if (i < 0 || st.get((size_t)i) == sel[(size_t)i]) return false;
        sel[(size_t)i] = st.get((size_t)i);
        return true;
    }

    void selectors() {
        bool perf = false, fseq = false;
        for (int i : {perfProgram, perfBank, perfUser}) perf |= moved(i);
        for (int i : {fseqBank, fseqNumber, fseqUser}) fseq |= moved(i);
        if (perf) {
            if (get(perfBank) == 1) loadUserPerf(userPerf = (int)get(perfUser));
            else loadFactoryPerf((int)get(perfProgram));
        }
        for (int p = 0; p < 4; ++p) {
            if (moved(partOn[p])) lamp(p);
            bool voice = false;
            for (int i : {partBank[p], partProgram[p], partUser[p]}) voice |= moved(i);
            if (voice && !perf) {
                if (get(partBank[p]) == 1) userVoice[p] = (int)get(partUser[p]);
                loadPartVoice(p);
            }
            // the lamp follows the bank, whatever set it: a performance, the browser, the host
            if (partOn[p] >= 0 && st.get((size_t)partOn[p]) == sel[(size_t)partOn[p]] && (get(partOn[p]) != 0) != (get(partBank[p]) != 0))
                put(partOn[p], get(partBank[p]) != 0 ? 1 : 0);
            if (moved(morphEdit[p])) {
                if (edit(p) < 4) lastCorner[p] = edit(p);
                show(p);
            }
        }
        if (fseq && !perf) {
            if (get(fseqBank) == 1) loadFactoryFseq((int)get(fseqNumber));
            else loadUserFseq(userFseq = (int)get(fseqUser));
        }
        if (moved(panic) && get(panic) > 0) {
            riffOff();
            dev.allNotesOff();
        }
        if (moved(browseFocus) && get(browseFocus) >= 1) {
            focus((int)get(browseFocus) - 1);
            put(browseFocus, 0);
        }
        if (const int v = (int)get(browseCategory); v >= kViewStarred) {   // a session from before the Filters column: its view was a mark
            put(browseShow, v - kViewStarred + 1);
            put(browseCategory, 0);
        }
        const bool bank = moved(browseBank);
        if (bank && get(browseCategory) != 0) put(browseCategory, 0);   // another bank opens on All, never on an empty filter
        if (bank && !st.data("live.browse.filter").empty()) st.setData("live.browse.filter", "");   // nor with the last bank's text in the filter box
        bool lists = bank | moved(browseCategory);
        if (lists) writeLists();
        if (moved(browsePerf) && get(browsePerf) >= 1) pick(0, (int)get(browsePerf), 0);
        if (moved(browseFseq) && get(browseFseq) >= 1) pick(2, (int)get(browseFseq), 0);
        for (int p = 0; p < 4; ++p)
            if (moved(browseVoice[p]) && get(browseVoice[p]) >= 1) pick(1, (int)get(browseVoice[p]), p);
    }

    // The Parts page's lamp turns a part off and on: off is voice bank off, as the FS1R has it, and the bank is kept with the session for on to bring back, with the voice it held. Bank off changes only the part's bank byte, so the engine still holds that voice, edits and all: on puts the byte back and nothing else. A part the lamp did not turn off (a performance or the host did) has no record, and on loads the bank's voice.
    void lamp(int p) {
        const std::string key = "part.bank_was.p" + std::to_string(p + 1);
        const int b = (int)get(partBank[p]);
        if (get(partOn[p]) == 0) {
            if (b == 0) return;
            st.setData(key, std::to_string(b));
            choose(partBank[p], 0);
        } else if (b == 0) {
            const int was = std::atoi(st.data(key).c_str());
            const bool kept = was >= 1 && was <= 12;
            choose(partBank[p], kept ? was : 2);
            if (!kept) loadPartVoice(p);
        }
    }

    // The Parts page's voice field opens the browser on what the part plays: the bank holding its voice, and the
    // category the browser had while the voice is in it, else All. Nothing moves for a part that is off, or whose
    // internal voice no bank holds.
    void focus(int p) {
        const int vb = (int)get(partBank[p]);
        int bank = -1, cat = 0;   // browse.bank, and the voice's browse.category
        if (vb == 1 && userVoice[p] >= 1 && userVoice[p] <= (int)lib.voices.size()) {
            const Library::Ref& r = lib.voices[(size_t)userVoice[p] - 1];
            const Item& v = lib.banks[(size_t)r.bank].voices[(size_t)r.index];
            bank = r.bank + 1;
            cat = (v.address ? v.category : 0) + 2;
        } else if (vb >= 2) {
            bank = 0;
            cat = listedCategory(vb, (int)get(partProgram[p]));
        }
        if (bank < 0) return;
        const int c = (int)get(browseCategory);
        if (bank == (int)get(browseBank) && get(browseAll) == 0 && (c == 0 || c == cat)) return;
        put(browseBank, bank);
        put(browseAll, 0);
        if (c != 0 && c != cat) put(browseCategory, 0);
        writeLists();
    }

    // A factory voice's category as the browser files it (the DX banks' voices carry no category byte, so
    // data/factory_categories.json is the only place it is): its browse.category value, 2 up, or 0 when there is none.
    int listedCategory(int bank, int program) const {
        const int v = factoryVoice(bank, program);
        return v >= 0 && v < (int)factoryCategories.size() ? factoryCategories[(size_t)v] + 2 : 0;
    }

    // The read-only banks the library lists first, under the factory's: Yamaha's Bonus Tool Pack (tools/extract_bonus.py),
    // four internal-memory sets in one bank, and the Templates (tools/make_templates.py). A set's performances play its
    // own Int voices, so each part is tied to its voice here: the four sets' voice numbers overlap.
    static std::vector<Bank> builtinBanks() {
        Bank bonus;
        bonus.name = "Yamaha FS1R (Bonus)";
        for (const char* f : {"1_Best_of_DX.syx", "2_Popular.syx", "3_Cyber.syx", "4_WX5.syx"}) {
            Bank b = readPatches(factoryBytes(f), "");
            const int base = (int)bonus.voices.size();
            for (Item& perf : b.perfs) {
                for (int p = 0; p < 4; ++p) {
                    const uint8_t* q = perf.data() + 192 + 52 * p;
                    if (const Item* v = q[1] == 1 ? internal(&b, &Bank::voices, q[2]) : nullptr) perf.partVoice[p] = base + (int)(v - b.voices.data());
                }
                bonus.perfs.push_back(perf);
            }
            bonus.voices.insert(bonus.voices.end(), b.voices.begin(), b.voices.end());
        }
        return {bonus, readPatches(factoryBytes("templates.syx"), "Templates")};
    }

    // ---- loading -----------------------------------------------------------------------------------

    void loadVoiceItem(const Item& it, int p) {
        riffOff();
        const std::vector<uint8_t> m = it.address ? readdress(it.syx, 0x40 + p, 0, 0) : it.syx;   // a DX voice takes the part it is given
        dev.loadSyx(m.data(), m.size(), 0, p);
    }

    void loadFactoryPerf(int index) {
        if (index < 0 || index >= (int)factory.perfs.size()) return;
        const Item& it = factory.perfs[(size_t)index];
        riffOff();
        dev.allNotesOff();
        dev.loadSyx(it.syx.data(), it.syx.size(), 0, 0);
        followPerf(it, nullptr);
        put(perfBank, 0);
        st.setData("perf.user.name", "");
        adopt();
        put(edited, 0);
        syncBrowse();
    }

    void loadUserPerf(int n) {
        const Item* it = lib.perf(n);
        if (!it) return;
        const Bank& b = lib.banks[(size_t)lib.perfs[(size_t)n - 1].bank];
        riffOff();
        dev.allNotesOff();
        dev.loadSyx(it->syx.data(), it->syx.size(), 0, 0);
        followPerf(*it, &b);
        put(perfBank, 1);
        putUser(perfUser, userPerf, n);
        st.setData("perf.user.name", it->name);
        adopt();
        put(edited, 0);
        syncBrowse();
    }

    // A performance names its voices and its Fseq by bank and number: the factory's, or Int for the
    // user's own, which in a bank that holds its own internal voices means those.
    //
    // A part playing a library voice gets that voice's U number, so the part shows the voice it plays and an
    // edit of its bank or number starts from it, rather than from a U number left by an earlier load.
    void followPerf(const Item& perf, const Bank* bank) {
        for (int p = 0; p < 4; ++p) {
            st.setData("part.bank_was.p" + std::to_string(p + 1), "");   // the lamp's record is of the voice this load replaces
            int user = -1;
            if (const Item* v = partVoiceOf(perf, bank, p, &user)) {
                loadVoiceItem(*v, p);
                if (user >= 0) putUser(partUser[p], userVoice[p], user);
            }
        }
        int user = -1;
        if (const Item* f = fseqOf(perf, bank, &user)) {
            dev.loadSyx(f->syx.data(), f->syx.size(), 0, 0);
            // The engine's Fseq loader hands a performance with no Fseq part the first part, as a load from the Fseq page wants (chooseFseq). A saved preset's Fseq is the one the engine held when the performance was saved, so the performance's own part byte goes in again over it: with the part off, that Fseq's frame pitch was shifting every note on part 1 once the preset came back.
            if (bank && perf.fseq >= 0 && fseqPart >= 0) send(fields[(size_t)fseqPart], perf.data());
            if (user >= 0) putUser(fseqUser, userFseq, user);
        }
    }

    // The library bank a bank is, by its place among them; -1 for the factory's and any other.
    int indexOf(const Bank* bank) const {
        return bank && bank >= lib.banks.data() && bank < lib.banks.data() + lib.banks.size() ? (int)(bank - lib.banks.data()) : -1;
    }

    // The voice a performance's part p plays (bank: the performance's own, null for the factory's): a voice its file
    // holds, a factory preset by its bank and number bytes, or an Int voice, its bank's internal one else the library's
    // by number. user: the U number the part takes for it, -1 where it takes none (a preset; a bank not the library's).
    const Item* partVoiceOf(const Item& perf, const Bank* bank, int p, int* user = nullptr) const {
        const uint8_t* d = perf.data();
        const int k = indexOf(bank);
        const int vb = d[192 + 52 * p + 1], prog = d[192 + 52 * p + 2];
        auto own = [&](const Item* v) {   // a voice of the performance's own bank
            if (user) *user = k >= 0 ? lib.number(lib.voices, k, (int)(v - bank->voices.data())) : -1;
            return v;
        };
        if (user) *user = -1;
        if (bank && perf.partVoice[p] >= 0) return own(&bank->voices[(size_t)perf.partVoice[p]]);
        const int fv = factoryVoice(vb, prog);   // -1 for bank bytes past PrK, which a hand-made performance may carry
        if (fv >= 0 && fv < (int)factory.voices.size()) return &factory.voices[(size_t)fv];
        if (vb != 1) return nullptr;
        if (const Item* v = internal(bank && bank->folder ? nullptr : bank, &Bank::voices, prog)) return own(v);   // a folder's files do not number each other's voices
        const Item* u = lib.voice(prog + 1);
        if (u && user) *user = prog + 1;
        return u;
    }

    // The Fseq a performance plays, found as its voices are: the one its file holds, else a preset or an Int one by its
    // Fseq bank and number, when its Fseq part is set. user as partVoiceOf's.
    const Item* fseqOf(const Item& perf, const Bank* bank, int* user = nullptr) const {
        const uint8_t* d = perf.data();
        if (user) *user = -1;
        if (bank && perf.fseq >= 0) {   // the one its file holds: the Fseq page shows it by its U number, as a part its own voice
            if (const int n = indexOf(bank) >= 0 ? lib.number(lib.fseqs, indexOf(bank), perf.fseq) : 0; user && n > 0) *user = n;
            return &bank->fseqs[(size_t)perf.fseq];
        }
        if ((d[0x15] & 7) == 0) return nullptr;
        const int num = d[0x17];
        if (d[0x16] & 1) return num < (int)factory.fseqs.size() ? &factory.fseqs[(size_t)num] : nullptr;
        if (const Item* f = internal(bank && bank->folder ? nullptr : bank, &Bank::fseqs, num)) return f;
        const Item* u = lib.fseq(num + 1);
        if (u && user) *user = num + 1;
        return u;
    }

    // A bank's internal memory item by its number: the bulk dumped from that number, else the n-th.
    static const Item* internal(const Bank* b, std::vector<Item> Bank::*list, int n) {
        if (!b) return nullptr;
        const std::vector<Item>& items = b->*list;
        for (auto& it : items)
            if (it.number == n) return &it;
        return n >= 0 && n < (int)items.size() ? &items[(size_t)n] : nullptr;
    }

    void loadPartVoice(int p) {
        const int vb = (int)get(partBank[p]);
        const Item* it = vb == 1 ? lib.voice(userVoice[p])
                       : factoryVoice(vb, (int)get(partProgram[p]) - 1) >= 0 ? &factory.voices[(size_t)factoryVoice(vb, (int)get(partProgram[p]) - 1)] : nullptr;
        if (!it) return;
        dev.allNotesOff();
        loadVoiceItem(*it, p);
        adopt();
        syncBrowse();
    }

    // Choosing an Fseq, as the FS1R's panel does, copies its header's loop points into the performance: the player reads the performance's pair and nothing else, so without the copy a new Fseq plays the loop the performance had, one frame when that was 0 to 0.
    // A performance's own load keeps its pair (followPerf loads its Fseq without this).
    void chooseFseq(const Item& f) {
        riffOff();
        dev.loadSyx(f.syx.data(), f.syx.size(), 0, 0);
        const uint8_t* h = f.data();
        choose(P("fseq.loop_start"), h[0x10] << 7 | h[0x11]);
        choose(P("fseq.loop_end"), h[0x12] << 7 | h[0x13]);
        adopt();
        syncBrowse();
    }

    void loadFactoryFseq(int n) {
        if (n >= 0 && n < (int)factory.fseqs.size()) chooseFseq(factory.fseqs[(size_t)n]);
    }

    void loadUserFseq(int n) {
        if (const Item* it = lib.fseq(n)) chooseFseq(*it);
    }

    // A row of the browsed user bank: list 0 performances, 1 voices (into part p), 2 Fseqs.
    void pick(int list, int row, int p) {
        if (row < 1 || row > (int)browsed[list].size()) return;
        ++picks;
        const int n = browsed[list][(size_t)row - 1];
        if (list == 0) {
            putUser(perfUser, userPerf, n);
            put(perfBank, 1);
            loadUserPerf(n);
        } else if (list == 1) {
            putUser(partUser[p], userVoice[p], n);
            choose(partBank[p], 1);
            loadPartVoice(p);
        } else {
            putUser(fseqUser, userFseq, n);
            choose(fseqBank, 0);
            loadUserFseq(n);
        }
    }

    // ---- lists -------------------------------------------------------------------------------------

    // own: the performance's folder bank. A voice its file holds is shown by its name, since no bank and number finds it.
    std::string perfRow(const Item& it, const Bank* own = nullptr) const {
        const uint8_t* d = it.data();
        std::string voices, chans;
        std::vector<std::string> seen;
        for (int p = 0; p < 4; ++p) {
            const uint8_t* q = d + 192 + 52 * p;
            const int bank = q[1], ch = q[4], mx = q[3];
            if (!bank) continue;
            char code[16];
            std::snprintf(code, sizeof code, "%c%03d", bank >= 2 ? "  ABCDEFGHIJK"[bank] : 'U', q[2] + 1);
            const bool held = own && it.partVoice[p] >= 0;
            voices += (voices.empty() ? "" : own ? ", " : " ") + (held ? own->voices[(size_t)it.partVoice[p]].name : std::string(code));
            std::string c = ch == 16 ? "Perf" : ch == 127 ? "off" : mx < 16 && mx > ch ? std::to_string(ch + 1) + "-" + std::to_string(mx + 1) : std::to_string(ch + 1);
            if (std::find(seen.begin(), seen.end(), c) == seen.end()) seen.push_back(c);
        }
        std::sort(seen.begin(), seen.end());
        for (auto& c : seen) chans += (chans.empty() ? "" : ", ") + c;
        return it.name + "\t" + kCategories[std::clamp(it.category, 0, 22)] + "\t" + voices + "\t" + chans;
    }

    void writeLists() {   // after every change to the library
        indexKeys();
        askedText[0].clear(), askedText[1].clear(), browseInputs.clear();   // the browser asks again
        catalogDue = true;
        catalogQuiet = 0;
        userPerfs = (int)lib.perfs.size();
        std::string perfs, voices, fseqs, banks;
        for (auto& r : lib.perfs) perfs += perfRow(lib.banks[(size_t)r.bank].perfs[(size_t)r.index]) + "\n";
        for (auto& r : lib.voices) {
            const Item& v = lib.banks[(size_t)r.bank].voices[(size_t)r.index];
            voices += v.name + "\t" + kCategories[v.address ? std::clamp(v.category, 0, 22) : 0] + "\n";
        }
        for (auto& r : lib.fseqs) {
            const Item& f = lib.banks[(size_t)r.bank].fseqs[(size_t)r.index];
            fseqs += f.name + "\t" + std::to_string(f.frames) + " frames\n";
        }
        // A bank's row is its name, set in under the folders it is in, and its kind picks the row's icon (library/bank_kinds'
        // tiles), a read-only bank's with a lock.
        enum { kBuiltIn, kFolder, kSyxFile, kPack, kLocked };
        std::string writable, kinds, bankRows;
        // The Save modal's tip names the banks it leaves out and why: each read-only bank not inside another.
        std::map<std::string, std::string> left;
        std::vector<bool> under;   // read only, by depth: the banks the next one may be inside
        for (auto& b : lib.banks) {
            under.resize((size_t)b.depth + 1);
            under[(size_t)b.depth] = b.readonly();
            if (b.readonly() && (b.depth == 0 || !under[(size_t)b.depth - 1])) {
                std::string& names = left[readOnlyWhy(b)];
                names += (names.empty() ? "" : ", ") + b.name;
            }
        }
        std::string tip = "Banks FSVR cannot write are not listed: Yamaha FS1R";
        if (const auto f = left.find(readOnlyWhy(Bank())); f != left.end()) tip += ", " + f->second;
        tip += " (the factory's)";
        for (auto& [why, names] : left)
            if (why != readOnlyWhy(Bank())) tip += "; " + names + " (" + why + ")";
        st.setData("save.bank.tip", tip);
        for (auto& b : lib.banks) {   // the read-only banks lead, as rescan() puts them: a bank's row is its index
            const std::string row = std::string((size_t)b.depth * 2, ' ') + b.name;
            banks += row + "\n";
            if (!b.readonly()) writable += row + "\n";
            // the bank list's rows: each with what patches dragged onto it get (Hollow's "drop"), a copy or with Shift
            // a move, a read-only bank none; its tooltip; the labels of the menu items that apply to it (none: the item is
            // left out); how many of its sounds, with the banks under it, Analyse would measure; and Make It Mine on a
            // third party's pack file
            const bool ro = b.readonly();
            std::vector<const Bank*> its;
            for (const int j : lib.under((int)(&b - lib.banks.data()))) its.push_back(&lib.banks[(size_t)j]);
            bankRows += row + "\t" + (ro ? "!" + b.name + " is read only" : "{shift:Move|Copy} to " + b.name) + "\t" + bankTip(b) + "\t" +
                        (ro || b.folder ? "" : "Convert to Patch Files") + "\t" + (ro ? "" : "Rename") + "\t" + (ro ? "" : "Delete") + "\t" +
                        std::to_string(newSounds(its)) + "\t" + (ro ? "" : "Set Cover Image...") + "\t" +
                        (b.packed && b.locked && b.reason == "owner" ? "Make It Mine" : "") + "\n";
            kinds += row + "\t" + std::to_string((b.path.empty() ? kBuiltIn : b.packed ? kPack : b.folder ? kFolder : kSyxFile) + (ro ? kLocked : 0)) + "\n";
        }
        kinds += "Yamaha FS1R\t" + std::to_string(kBuiltIn + kLocked) + "\n";   // the skin's own row, the factory's
        st.setData("live.bank.factory.new", std::to_string(newSounds({&factory})));
        st.setData("live.bank.rows", bankRows);
        st.setData("live.bank.factory.drop", "!Yamaha FS1R is read only");   // the skin's own row, the factory's
        st.setData("save.bank.list", writable);
        st.setData("live.bank.kind", kinds);
        st.setData("perf.user.list", perfs);
        st.setData("voice.user.list", voices);
        st.setData("fseq.user.list", fseqs);
        st.setData("bank.list", banks);
        // The browsed bank's rows, filtered by the category column (0 All, 1 User, then the categories).
        const int b = (int)get(browseBank) - 1, cat = (int)get(browseCategory) - 2;
        std::string rows[3];
        for (auto& v : browsed) v.clear();
        // A folder shows what is in it and in the folders under it. Each performance file holds its own copy of
        // its voices and its Fseq, so the same one from several files is listed once.
        // The creator's tags (those the user hid left out), then the user's own.
        auto tags = [this](const Item& it) {
            std::vector<std::string> shown;
            const std::string key = itemKey(it);
            const std::vector<std::string> hidden = state.hidden(key);
            if (it.meta)
                for (auto& t : it.meta->tags)
                    if (std::find(hidden.begin(), hidden.end(), t) == hidden.end()) shown.push_back(t);
            for (auto& t : state.tags(key))
                if (std::find(shown.begin(), shown.end(), t) == shown.end()) shown.push_back(t);
            return joinTags(shown);
        };
        std::set<std::vector<uint8_t>> listed[2];
        auto again = [&](int list, const Bank& bank, const Item& it) {   // in a folder: listed already, from another file
            constexpr size_t kBulkHead = 9, kBulkTail = 2;   // a native bulk's data is between its address and its checksum
            if (!bank.folder) return false;
            const bool native = it.address && it.syx.size() > kBulkHead + kBulkTail;
            return !listed[list].insert(native ? std::vector<uint8_t>(it.syx.begin() + kBulkHead, it.syx.end() - kBulkTail) : it.syx).second;
        };
        for (const int k : lib.under(b)) {
            const Bank& bank = lib.banks[(size_t)k];
            for (int i = 0; i < (int)bank.perfs.size(); ++i) {
                const Item& perf = bank.perfs[(size_t)i];
                if (cat >= 0 && perf.category != cat) continue;
                browsed[0].push_back(lib.number(lib.perfs, k, i));
                rows[0] += "U" + std::to_string(browsed[0].back()) + "\t" + perfRow(perf, bank.folder ? &bank : nullptr) + "\t" + tags(perf) + "\n";
            }
            for (int i = 0; i < (int)bank.voices.size(); ++i) {
                const Item& v = bank.voices[(size_t)i];
                if ((cat >= 0 && (v.address ? v.category : 0) != cat) || again(0, bank, v)) continue;
                browsed[1].push_back(lib.number(lib.voices, k, i));
                rows[1] += "U" + std::to_string(browsed[1].back()) + "\t" + v.name + "\t" + kCategories[v.address ? std::clamp(v.category, 0, 22) : 0] + "\t" + tags(v) + "\n";
            }
            for (int i = 0; i < (int)bank.fseqs.size(); ++i) {
                const Item& f = bank.fseqs[(size_t)i];
                if (again(1, bank, f)) continue;
                browsed[2].push_back(lib.number(lib.fseqs, k, i));
                rows[2] += "U" + std::to_string(browsed[2].back()) + "\t" + f.name + "\t" + std::to_string(f.frames) + " frames\t" + tags(f) + "\n";
            }
        }
        st.setData("browse.perf.list", rows[0]);
        st.setData("browse.voice.list", rows[1]);
        st.setData("browse.fseq.list", rows[2]);
        carryRekeyed();
        syncBrowse();
    }

    // The browsed bank's lists light what is loaded (nothing when it is from elsewhere), so a click on any
    // other row loads it, and a lit row is never a stale one.
    void syncBrowse() {
        auto row = [&](int list, int n) {
            const auto it = std::find(browsed[list].begin(), browsed[list].end(), n);
            return it == browsed[list].end() ? 0 : (int)(it - browsed[list].begin()) + 1;
        };
        auto set = [&](int i, int v) {   // a click the worker has not acted on yet stays
            if (i >= 0 && st.get((size_t)i) == sel[(size_t)i] && get(i) != v) put(i, v);
        };
        set(browsePerf, get(perfBank) == 1 ? row(0, userPerf) : 0);
        for (int p = 0; p < 4; ++p) set(browseVoice[p], get(partBank[p]) == 1 ? row(1, userVoice[p]) : 0);
        set(browseFseq, get(fseqBank) == 0 ? row(2, userFseq) : 0);
    }

    // ---- requests from the GUI ---------------------------------------------------------------------

    std::string take(const std::string& key) {
        std::string v = st.data(key);
        if (!v.empty()) st.setData(key, "");
        return v;
    }

    // A status line for the library page: it clears itself after five seconds, and a session never brings one back.
    void message(const std::string& s) {
        st.setData("live.message", s);
        messageTicks = 150;
    }

    // The library's read error on the status line, once each time it changes.
    void libraryError() {
        if (lib.error == libError) return;
        libError = lib.error;
        if (!libError.empty()) message(libError);
    }

    int selectedPart() const {   // the GUI's {part} var, out of its saved state
        Json ui;
        if (!hollow::parseJson(st.ui(), ui)) return 0;
        const std::string p = ui["vars"]["part"].str("p1");
        return p.size() == 2 && p[1] >= '1' && p[1] <= '4' ? p[1] - '1' : 0;
    }

    void requests() {
        if (std::string path = take("patch.import"); !path.empty()) importFiles(path, false);
        if (std::string path = take("fseq.import"); !path.empty()) importFiles(path, true);
        if (std::string path = take("sysex.export"); !path.empty()) exportSyx(path);
        if (std::string path = take("fsvr.export"); !path.empty()) exportPreset(path);
        if (std::string path = take("bank.cover"); !path.empty()) setCover(path);
        if (take("save.open") == "1") openSave();
        if (take("save.request") == "1") saveToBank();
        if (take("save.quick") == "1") saveInPlace();
        if (std::string c = st.data("item.context"); c != itemSeen) {
            std::lock_guard<std::mutex> g(ctl);
            describeItem(itemSeen = c);
        }
        if (std::string c = st.data("bank.context"); c != bankSeen) describeBank(bankSeen = c);
        if (std::string c = st.data("browse.context"); c != browseContextSeen) {   // the browser's row: the item menu acts on it
            std::lock_guard<std::mutex> g(ctl);
            browseContextSeen = c;
            if (const BrowseRow* row = contextRowOf(c)) {
                const std::string ctx = "0\t" + codeOf(row->target);
                st.setData("item.context", ctx);
                describeItem(itemSeen = ctx);
            }
        }
        if (std::string r = take("item.request"); !r.empty()) itemRequest(r);
        if (std::string r = take("bank.request"); !r.empty()) bankRequest(r);
        if (std::string path = take("fseq.export"); !path.empty()) exportFseq(path);
        if (std::string path = take("fseq.import_audio"); !path.empty()) importAudio(path);
        if (std::string r = take("opt.request"); !r.empty()) optionRequest(r);
        if (std::string r = take("clip.request"); !r.empty()) clipRequest(r);
        for (int p = 0; p < 4; ++p)
            if (take("morph.request.p" + std::to_string(p + 1)) == "normalize") {
                std::lock_guard<std::mutex> g(ctl);
                const int e = edit(p), c = e < 4 ? e : lastCorner[p];
                for (auto& corner : corners[p]) corner = corners[p][c];
                remorph(p);
                show(p);
            }
    }

    // Import, a pick or a drop of any patch files: one .synp (or older .fsvr) alone plays and opens Save (importPreset). Else a
    // file becomes a bank of the library, named after it, and what it holds first loads (its first performance,
    // else its first voice into the selected part, else its first Fseq). Several files, one path a line, or a
    // folder walked through its subfolders, share one bank, named after the folder.
    void importFiles(const std::string& list, bool fseqFirst) {
        std::vector<std::string> paths, files;
        for (size_t a = 0; a < list.size();) {
            const size_t e = std::min(list.find('\n', a), list.size());
            if (e > a) paths.push_back(list.substr(a, e - a));
            a = e + 1;
        }
        std::string err, name;
        std::error_code ec;
        const bool folder = std::any_of(paths.begin(), paths.end(), [&](const std::string& p) { return std::filesystem::is_directory(std::filesystem::u8path(p), ec); });
        if (folder && paths.size() == 1) name = std::filesystem::u8path(paths[0]).filename().u8string();
        if (!importPaths(paths, files, err)) { message(err); return; }
        if (files.empty()) { message("Nothing FSVR can read in " + name + ": no files in it"); return; }
        if (files.size() == 1 && !folder && !fseqFirst && isPreset(files[0])) return importPreset(files[0]);
        Report report;
        std::lock_guard<std::mutex> g(ctl);
        const std::vector<int> made = files.size() == 1 && !folder ? std::vector<int>{lib.import(files[0], err, &report)} : lib.importAll(files, err, &report, name);
        const std::string notes = report.summary();
        if (made.empty() || made[0] < 0) {
            if (!err.empty()) err[0] = (char)std::toupper((unsigned char)err[0]);
            message(err + (notes.empty() ? "" : " (" + notes + ")"));
            return;
        }
        const int k = made[0];
        const std::vector<int> all = lib.under(k);   // a folder of banks counts, and plays, what is in all of them
        const std::string bank = lib.banks[(size_t)k].name;
        size_t perfs = 0, voices = 0, fseqs = 0, patchFiles = 0, folders = 0;
        for (const int j : all) {
            const Bank& b = lib.banks[(size_t)j];
            perfs += b.perfs.size();
            voices += b.voices.size();
            fseqs += b.fseqs.size();
            patchFiles += b.files.size();
            folders += !b.files.empty();
        }
        std::string more;
        if (patchFiles) more = ", as " + std::to_string(patchFiles) + (patchFiles == 1 ? " patch file" : " patch files");
        if (folders > 1) more += " in " + std::to_string(folders) + " banks";
        if (made.size() > all.size()) more += ", and " + std::to_string(made.size() - all.size()) + " more as banks of their own";   // FS1R dumps
        if (!err.empty()) more += "; " + err;
        if (!notes.empty()) more += "; " + notes;
        message("Imported \"" + bank + "\": " + std::to_string(perfs) + " performances, " + std::to_string(voices) + " voices, " + std::to_string(fseqs) + " Fseqs" + more);
        put(browseBank, k + 1);
        writeLists();
        auto first = [&](std::vector<Item> Bank::*list) {   // the first of them that holds any
            for (const int j : all)
                if (!(lib.banks[(size_t)j].*list).empty()) return j;
            return -1;
        };
        const int pb = first(&Bank::perfs), vb = first(&Bank::voices), fb = first(&Bank::fseqs);
        if (fb >= 0 && (fseqFirst || (pb < 0 && vb < 0))) {
            const int n = lib.number(lib.fseqs, fb, 0);
            putUser(fseqUser, userFseq, n);
            choose(fseqBank, 0);
            loadUserFseq(n);
        } else if (pb >= 0 && !lib.banks[(size_t)pb].perfs[0].ofVoice) {
            const int n = lib.number(lib.perfs, pb, 0);
            loadUserPerf(n);
        } else if (vb >= 0) {   // a bank of voices, whose performances only play them, loads its first into the part
            const int p = selectedPart(), n = lib.number(lib.voices, vb, 0);
            putUser(partUser[p], userVoice[p], n);
            choose(partBank[p], 1);
            loadPartVoice(p);
        }
    }

    // Export SysEx writes the whole FS1R: system, performance, its four voices and its Fseq.
    void exportSyx(const std::string& path) {
        std::vector<uint8_t> dump;
        {
            std::lock_guard<std::mutex> g(ctl);
            dev.getState(dump);
        }
        if (!writeFile(path, dump)) message("Cannot write " + path);
        else message("Saved " + std::filesystem::u8path(path).filename().u8string());
    }

    // ---- presets: the performance with its four voices and its Fseq -------------------------------

    std::string perfName() const {
        std::string n;
        for (int k = 0; k < 12; ++k) n += model.perf[k] >= 32 && model.perf[k] < 127 ? (char)model.perf[k] : ' ';
        while (!n.empty() && n.back() == ' ') n.pop_back();
        return n;
    }

    // Under ctl: the engine's performance, voices and Fseq as the FS1R dumps them, the performance named.
    std::vector<uint8_t> presetBytes(const std::string& name) {
        std::vector<uint8_t> dump, out;
        dev.getState(dump);
        for (size_t i = 0; i + 6 < dump.size();) {
            size_t j = i + 1;
            while (j < dump.size() && dump[j] != 0xF7) ++j;
            std::vector<uint8_t> m(dump.begin() + (long)i, dump.begin() + (long)std::min(j + 1, dump.size()));
            i = j + 1;
            if (m[6] == 0x00) continue;   // the system is the FS1R's, not the preset's
            if (m[6] == 0x10) {
                Item perf;
                perf.address = 0x10;
                perf.syx = m;
                m = renamed(perf, name);
            }
            out.insert(out.end(), m.begin(), m.end());
        }
        return out;
    }

    // Under ctl: the engine's performance name and category, as the FS1R's parameter changes.
    void setPerf(const std::string* name, int category) {
        for (int k = 0; name && k < 12; ++k) {
            const char c = k < (int)name->size() ? (*name)[(size_t)k] : ' ';
            model.perf[k] = (uint8_t)(c >= 32 && c < 127 ? c : ' ');
            Field f;
            f.h = 0x10;
            f.l = k;
            f.off = k;
            send(f, model.perf);
        }
        if (name) st.setData("perf.name", perfName());
        if (category >= 0 && perfCategory >= 0) {
            const Field& f = fields[(size_t)perfCategory];
            f.set(model.perf, f.toRaw(category));
            send(f, model.perf);
            put(perfCategory, category);
        }
    }

    // Notes as the right column shows them (markdown): without a first heading that only says the name the card
    // shows over them already ("# Celesta" over Celesta's), or the blank lines after it.
    static std::string withoutTitle(const std::string& notes, const std::string& name) {
        auto letters = [](const std::string& s) {   // what a name is made of: its letters and digits, in lower case
            std::string o;
            for (unsigned char c : s)
                if (std::isalnum(c) || c >= 0x80) o += (char)std::tolower(c);
            return o;
        };
        size_t p = notes.find_first_not_of(" \t\r\n");
        if (p == std::string::npos || notes[p] != '#' || letters(name).empty()) return notes;
        const size_t e = std::min(notes.find('\n', p), notes.size());
        const std::string head = notes.substr(p, e - p);
        const size_t h = head.find_first_not_of('#');
        if (h == std::string::npos || h > 6 || head[h] != ' ' || letters(head.substr(h)) != letters(name)) return notes;
        p = notes.find_first_not_of(" \t\r\n", e);
        return p == std::string::npos ? std::string() : notes.substr(p);
    }

    static std::string trimmed(std::string s) {
        while (!s.empty() && (s.back() == ' ' || s.back() == '\t' || s.back() == '\n' || s.back() == '\r')) s.pop_back();
        size_t a = 0;
        while (a < s.size() && s[a] == ' ') ++a;
        return s.substr(a);
    }

    // The Save modal opens on the performance's name, and on its own bank when it came from one, else the
    // bank the browser shows, else a new bank.
    void openSave() {
        std::lock_guard<std::mutex> g(ctl);
        fillSave();
    }
    void fillSave() {   // under ctl
        st.setData("save.name", perfName());
        const int bank = get(perfBank) == 1 && lib.perf(userPerf) ? lib.perfs[(size_t)userPerf - 1].bank + 1 : (int)get(browseBank);
        put(saveBank, saveRow(bank));
        // A new bank's name starts on one no bank has, so the name shown is the name the file gets.
        std::string fresh = "My Presets";
        auto taken = [&](const std::string& n) {
            return std::any_of(lib.banks.begin(), lib.banks.end(), [&](const Bank& b) { return b.name == n; });
        };
        for (int k = 2; taken(fresh); ++k) fresh = "My Presets " + std::to_string(k);
        st.setData("save.bank_name", fresh);
    }

    // The Save modal's row for a browser bank row: its list leaves out the read-only banks, so <New Bank> for one.
    int saveRow(int bank) const {
        const int nb = lib.readOnlyBanks();
        return bank > nb && bank <= (int)lib.banks.size() ? bank - nb : 0;
    }

    // Save to Bank: the performance with its voices and Fseq into the bank the modal chose, or a new one.
    // A performance of the same name there is replaced, with the voices and Fseq that came with it.
    void saveToBank() {
        std::string name = trimmed(st.data("save.name")).substr(0, 12);
        if (name.empty()) name = "Untitled";
        std::lock_guard<std::mutex> g(ctl);
        const int k = (int)get(saveBank) < 1 ? -1 : (int)get(saveBank) - 1 + lib.readOnlyBanks();
        if (saveInto(k, name, -1)) {
            if (take("save.then_close") == "1") st.setData("hollow.close", "1");   // the standalone was closing
        }
    }

    // Why a pack file synp's library will not write is read only, in words (library.md 3.4's reasons).
    static std::string lockedWhy(const Bank& b) {
        if (b.reason == "owner") return "a third party's pack (Make It Mine on its menu makes it yours to edit)";
        if (b.reason == "source") return "in a folder the library does not write";
        if (b.reason == "reserved") return "in a folder the library keeps for itself";
        if (b.reason == "factory") return "a factory pack";
        return "a pack file the library has not read yet";
    }

    // Why a bank is read only, as the status line and the Save modal say it.
    static std::string readOnlyWhy(const Bank& b) { return b.path.empty() ? "the factory's" : b.packed ? lockedWhy(b) : "read only"; }

    // What a bank is, for its row's tooltip: built in, a pack file or a folder in one, a folder of patch files or a .syx
    // file; where it is, or why FSVR does not write it.
    static std::string bankTip(const Bank& b) {
        if (b.path.empty()) return b.name + ": built into FSVR, the factory's; read only";
        std::string ext = std::filesystem::u8path(b.path).extension().u8string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
        const std::string what = b.packed ? (ext == ".synpack" ? "a .synpack pack file" : "a folder in a .synpack pack file")
                                 : b.folder ? "a folder of patch files" : "a .syx file";
        return b.name + ": " + what + (b.readonly() ? "; read only: " + lockedWhy(b) : ", " + b.path);
    }

    // Ctrl+S: the loaded performance written over itself in its own bank, with its voices and Fseq, under the name it has
    // now. A DX performance stays as it is, its voices shared with the bank's others, and the FS1R one goes after it, as
    // Save to Bank puts it. One FSVR cannot write there (a factory preset, one in a read-only bank, one in no bank yet)
    // opens Save to Bank instead, and the status line says why.
    void saveInPlace() {
        std::lock_guard<std::mutex> g(ctl);
        std::string name = trimmed(perfName()).substr(0, 12);
        if (name.empty()) name = "Untitled";
        const Library::Ref* ref = get(perfBank) == 1 && userPerf >= 1 && userPerf <= (int)lib.perfs.size() ? &lib.perfs[(size_t)userPerf - 1] : nullptr;
        std::string why;
        if (!ref) why = get(perfBank) == 1 ? "\"" + name + "\" is in no bank yet" : "\"" + name + "\" is a factory preset, read only";
        else if (const Bank& b = lib.banks[(size_t)ref->bank]; b.readonly()) why = b.name + " is " + readOnlyWhy(b);
        if (!why.empty()) {
            fillSave();
            st.setData("save.then_close", "");
            st.setData("hollow.modal", "dialog_save");
            message(why + ": save it to a bank of yours");
            return;
        }
        const Item& perf = lib.banks[(size_t)ref->bank].perfs[(size_t)ref->index];
        saveInto(ref->bank, name, perf.fromDx ? -1 : ref->index);
    }

    // The performance with its voices and Fseq into bank k (-1: a new bank, the modal's name), over its performance
    // number over (and what came with it), else over the one of the same name, else after the rest. Under ctl.
    bool saveInto(int k, const std::string& name, int over) {
        std::string err;
        setPerf(&name, -1);
        const std::vector<uint8_t> bytes = presetBytes(name);
        if (k < 0 || k >= (int)lib.banks.size()) {
            const std::string bankName = trimmed(st.data("save.bank_name"));
            k = lib.add(bankName.empty() ? name : bankName, bytes, err);
        } else {
            const Bank& b = lib.banks[(size_t)k];
            std::vector<Library::Splice> e;
            if (over >= 0 && over < (int)b.perfs.size()) {
                e = presetRanges(b, b.perfs[(size_t)over]);
                e[0].bytes = bytes;
            } else
                for (auto& perf : b.perfs)
                    if (trimmed(perf.name) == name && !perf.fromDx) {   // a DX performance stays, and the FS1R one goes after it
                        e = presetRanges(b, perf);
                        e[0].bytes = bytes;
                        over = (int)(&perf - b.perfs.data());
                        break;
                    }
            if (e.empty()) e.push_back({SIZE_MAX, 0, bytes});
            if (b.packed) message("Saving \"" + name + "\" into " + b.name + "...");   // synp writes the pack file again whole: a second or so
            if (!lib.splice(k, e, err)) k = -1;
        }
        if (k < 0) { message(err); return false; }
        writeLists();
        const Bank& b = lib.banks[(size_t)k];
        int at = over >= 0 && over < (int)b.perfs.size() && trimmed(b.perfs[(size_t)over].name) == name && !b.perfs[(size_t)over].fromDx ? over : -1;
        for (int i = (int)b.perfs.size() - 1; at < 0 && i >= 0; --i)   // a file renamed for its new name moves in a folder
            if (trimmed(b.perfs[(size_t)i].name) == name && !b.perfs[(size_t)i].fromDx) at = i;
        if (at >= 0) putUser(perfUser, userPerf, lib.number(lib.perfs, k, at));
        put(perfBank, 1);
        put(browseBank, k + 1);
        put(edited, 0);
        st.setData("perf.user.name", name);
        writeLists();
        message("Saved \"" + name + "\" to " + b.name);
        return true;
    }

    // A performance's bytes in its bank: its own first, then the voices and Fseq that came with it.
    static std::vector<Library::Splice> presetRanges(const Bank& b, const Item& perf) {
        std::vector<Library::Splice> e{{perf.at, perf.len, {}}};
        for (int v : perf.partVoice)
            if (v >= 0) e.push_back({b.voices[(size_t)v].at, b.voices[(size_t)v].len, {}});
        if (perf.fseq >= 0) e.push_back({b.fseqs[(size_t)perf.fseq].at, b.fseqs[(size_t)perf.fseq].len, {}});
        return e;
    }

    static std::string xmlText(const std::string& doc, const std::string& tag) {   // the first <tag ...>text</tag>
        size_t a = doc.find("<" + tag), e = std::string::npos;
        if (a != std::string::npos) a = doc.find('>', a);
        if (a != std::string::npos) e = doc.find("</" + tag + ">", ++a);
        if (e == std::string::npos) return {};
        std::string s = doc.substr(a, e - a), o;
        static const std::pair<const char*, char> ents[] = {{"&amp;", '&'}, {"&lt;", '<'}, {"&gt;", '>'}, {"&quot;", '"'}, {"&apos;", '\''}};
        for (size_t i = 0; i < s.size(); ++i) {
            bool hit = false;
            for (auto& en : ents)
                if (s.compare(i, std::strlen(en.first), en.first) == 0) { o += en.second; i += std::strlen(en.first) - 1; hit = true; break; }
            if (!hit) o += s[i];
        }
        return o;
    }

    // Export Preset: a .synp, a patch file as the library's folders hold them (patchfile.h): the sysex a performance and its voices and Fseq load from, and what is known about it beside it. FSVR's older .fsvr, XML with the sysex in base64, still imports.
    void exportPreset(const std::string& path) {
        bool ok;
        {
            std::lock_guard<std::mutex> g(ctl);
            ok = writePreset(path);
        }
        if (!ok) message("Cannot write " + path);
        else message("Exported " + std::filesystem::u8path(path).filename().u8string());
    }

    bool writePreset(const std::string& path) {   // under ctl
        PatchFile f;
        f.kind = "performance";
        f.name = perfName();
        f.category = std::clamp((int)model.perf[14], 0, 22);
        f.syx = presetBytes(f.name);
        // Over a file of the same patch, the same sysex, it stays that patch: its uid and what its file says are
        // kept, and a save that would not change its content writes nothing.
        std::vector<uint8_t> was;
        PatchFile old;
        if (readFile(path, was) && readPatchFile(was, old) && old.kind == f.kind && old.syx == f.syx) {
            f.meta = old.meta;
            f.file = std::move(old.file);
            if (holdsPatch(was, f)) return true;
        }
        return writeFile(path, writePatchFile(f));
    }

    // ---- options: the Options page, kept for every instance ---------------------------------------

    // <Documents>/FSVR (the library's folder's parent), where Settings.json and Init.synp live.
    std::string optionsFile(const char* name) const { return (std::filesystem::u8path(lib.dir).parent_path() / name).u8string(); }

    static const char* optionKey(size_t k) { return k < kScale ? kOptions[k].first : "scale"; }

    void readOptions() {
        for (size_t k = 0; k < kScale; ++k) options[k] = P(kOptions[k].second) >= 0 ? st.def((size_t)P(kOptions[k].second)).def : 0;
        options[kScale] = 1;
        std::vector<uint8_t> raw;
        Json j;
        if (readFile(optionsFile("Settings.json"), raw) && hollow::parseJson(std::string(raw.begin(), raw.end()), j))
            for (size_t k = 0; k <= kScale; ++k) options[k] = j[optionKey(k)].num(options[k]);
        if (options[kScale] != 1 && st.ui().empty())   // a new window opens at the last scale
            st.setUi("{\"scale\":" + hollow::formatNumber("%g", options[kScale]) + "}");
        applyOptions();
    }

    // The options as Settings.json has them: at the start, and over what a session brought back.
    void applyOptions() {
        for (size_t k = 0; k < kScale; ++k) put(P(kOptions[k].second), options[k]);
        st.setData("opt.init_name", initName());
    }

    // Worker, a few times a second: an option or the window's scale changed here, so Settings.json follows.
    void watchOptions() {
        double now[kScale + 1];
        for (size_t k = 0; k < kScale; ++k) now[k] = P(kOptions[k].second) >= 0 ? get(P(kOptions[k].second)) : options[k];
        Json ui;
        now[kScale] = hollow::parseJson(st.ui(), ui) ? ui["scale"].num(options[kScale]) : options[kScale];
        if (std::equal(now, now + kScale + 1, options)) return;
        std::copy(now, now + kScale + 1, options);
        std::string j = "{";
        for (size_t k = 0; k <= kScale; ++k) j += std::string(k ? ", " : "") + "\"" + optionKey(k) + "\": " + hollow::formatNumber("%g", options[k]);
        j += "}\n";
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(optionsFile("")), ec);
        writeFile(optionsFile("Settings.json"), std::vector<uint8_t>(j.begin(), j.end()));
    }

    // ---- the user's state: a star, a colour mark, junk and tags on any preset, kept for every instance ----
    // What a user keeps about a preset is not part of its bank: a factory or Bonus preset takes a star without its
    // read-only bank changing. <Documents>/FSVR/library-state.json holds it (synp.h's State) by the item's key
    // (library.h's itemKey): a patch file's by its uid, so a moved, renamed or edited file keeps its own, and
    // anything else's by its bytes. Ratings.json, where FSVR kept ratings by the bytes alone, is read into it once.
    synp::State state;
    bool stateRead = true;   // false: library-state.json is there but is not one, and is left as it is

    // The catalog (library_catalog.h), <Documents>/FSVR/catalog.sqlite: made again once the library has stood still for
    // two of the worker's looks after a change, unless the one there was made of the same library. Its rows are read
    // under ctl, as the library is, and written on a thread of their own, so the worker goes on meanwhile. One that
    // cannot be written (a reader holding the old one open) is tried again on the next look, and says why once.
    bool catalogDue = true;
    int catalogQuiet = 0;                      // looks since the library last changed
    std::string catalogError;
    std::future<std::string> catalogWriting;   // the catalog on its way to the file: "" when written, else why not
    void catalog() {
        if (catalogWriting.valid()) {
            if (catalogWriting.wait_for(std::chrono::seconds(0)) != std::future_status::ready) return;
            const std::string err = catalogWriting.get();
            if (!err.empty()) {
                catalogDue = true;
                if (err != catalogError) message("Cannot write " + optionsFile("catalog.sqlite") + ": " + err);
            }
            catalogError = err;
        }
        // A library still changing (an import, a run of edits) is left until it has stood still for two looks.
        if (!catalogDue || ++catalogQuiet < 2) return;
        catalogDue = false;
        const CatalogSource from{&factory, &lib, std::string("FSVR ") + FSVR_VERSION};
        const std::string path = optionsFile("catalog.sqlite");
        if (synp::catalogStampAt(path) == catalogStamp(from)) return;
        catalogWriting = std::async(std::launch::async, [path, data = catalogData(from)] {
            std::string err;
            return synp::writeCatalog(path, data, err) ? std::string() : err.empty() ? std::string("not written") : err;
        });
    }

    // library-state.json as the copy the old lists read: the library writes it once it is open (rateKey, moveState).
    bool readStateFile() {
        std::vector<uint8_t> raw;
        std::string err;
        if (!readFile(optionsFile("library-state.json"), raw)) return false;
        synp::State fresh;
        stateRead = fresh.read(raw, err);
        if (stateRead) state = fresh;
        else message("Cannot read " + optionsFile("library-state.json") + ": " + err);
        return true;
    }

    void readState() {
        std::vector<uint8_t> raw;
        if (readStateFile()) return;
        // Ratings.json: {"p<the FNV-1a of its bytes>": 3, ...}, p v or f for the kind.
        Json j;
        if (!readFile(optionsFile("Ratings.json"), raw) || !hollow::parseJson(std::string(raw.begin(), raw.end()), j)) return;
        std::map<std::string, int> old;
        for (auto& m : j.members)
            if (const int n = (int)m.second.integer(); n >= 1 && n <= 5) old[m.first] = n;
        auto take = [&](int kind, const Item& it) {
            uint64_t h = 1469598103934665603ull;
            for (uint8_t b : it.syx) h = (h ^ b) * 1099511628211ull;
            char key[20];
            std::snprintf(key, sizeof key, "%c%016llx", "pvf"[kind], (unsigned long long)h);
            if (auto r = old.find(key); r != old.end() && !state.rating(itemKey(it))) rateKey(itemKey(it), r->second);
        };
        for (int kind = 0; kind < 3; ++kind) {
            for (const Item& it : kind == 0 ? factory.perfs : kind == 1 ? factory.voices : factory.fseqs) take(kind, it);
            for (const Bank& b : lib.banks)
                for (const Item& it : kind == 0 ? b.perfs : kind == 1 ? b.voices : b.fseqs) take(kind, it);
        }
    }

    void writeState() {   // the library's file once it is open: its own writes keep it
        if (!stateRead || library.isOpen()) return;
        const std::string s = state.text();
        std::error_code ec;
        std::filesystem::create_directories(std::filesystem::u8path(optionsFile("")), ec);
        writeFile(optionsFile("library-state.json"), std::vector<uint8_t>(s.begin(), s.end()));
    }

    // What an edit gave new keys (Library::rekeyed): the user's state on the old keys moves to them. A rating an
    // earlier FSVR gave moves too; nothing shows or sets one now.
    void carryRekeyed() {
        for (auto& m : lib.rekeyed) moveState(m.first, m.second);
        lib.rekeyed.clear();
    }

    // The Init Patch's file: Init.synp, else an Init.fsvr as FSVR wrote it before the patch library (XML); "" for none.
    std::string initFile() const {
        std::error_code ec;
        for (const char* name : {"Init.synp", "Init.fsvr"})
            if (std::filesystem::exists(std::filesystem::u8path(optionsFile(name)), ec)) return optionsFile(name);
        return {};
    }

    std::string initName() {
        std::vector<uint8_t> raw;
        const std::string init = initFile();
        if (init.empty() || !readFile(init, raw)) return "A001 Zap ! (factory)";
        PatchFile f;
        const std::string name = trimmed(readPatchFile(raw, f) ? f.name : xmlText(std::string(raw.begin(), raw.end()), "name"));
        return name.empty() ? "Untitled" : name;
    }

    // A patch file as the Init Patch, under ctl: it plays under its own name, in no bank.
    void playInit(const std::string& path) {
        const std::string name = playPreset(path);
        if (name.empty()) return;
        userPerf = 0;
        put(perfBank, 1);
        st.setData("perf.user.name", name);
        put(edited, 0);
        syncBrowse();
    }

    // The Init Patch, or the factory's A001 when none is set: under ctl.
    void playInitPatch() {
        if (const std::string init = initFile(); !init.empty()) return playInit(init);
        put(perfProgram, 0);
        loadFactoryPerf(0);
    }

    void optionRequest(const std::string& r) {
        std::lock_guard<std::mutex> g(ctl);
        if (r == "fx_off") {   // insertion, variation and reverb to no effect, the EQ flat
            for (const char* id : {"fx.ins.type", "fx.var.type", "fx.rev.type", "fx.eq.low_gain", "fx.eq.mid_gain", "fx.eq.high_gain"}) choose(P(id), 0);
            message("All effects off");
        } else if (r == "init_set") {
            std::error_code ec;
            std::filesystem::create_directories(std::filesystem::u8path(optionsFile("")), ec);
            if (!writePreset(optionsFile("Init.synp"))) { message("Cannot write " + optionsFile("Init.synp")); return; }
            std::filesystem::remove(std::filesystem::u8path(optionsFile("Init.fsvr")), ec);   // an older one would play again when this one goes
            st.setData("opt.init_name", initName());
            message("The Init Patch is now \"" + initName() + "\"");
        } else if (r == "init_clear") {
            std::error_code ec;
            for (const char* name : {"Init.synp", "Init.fsvr"}) std::filesystem::remove(std::filesystem::u8path(optionsFile(name)), ec);
            st.setData("opt.init_name", initName());
            message("The Init Patch is the factory's A001 Zap ! again");
        } else if (r == "init_patch") {   // the Init Patch, the system settings left alone
            playInitPatch();
            message("The Init Patch loaded");
        } else if (r == "init_all") {   // the system settings to their defaults, then the Init Patch
            for (int i : fieldParams)
                if (fields[(size_t)i].area == System) choose(i, st.def((size_t)i).def);
            playInitPatch();
            message("Init All: the system settings reset and the Init Patch loaded");
        }
    }

    // A patch file's performance (a .synp, or an older XML .fsvr), its voices and its Fseq into the engine, under ctl. Its name, or "" with a
    // message when it is not one.
    std::string playPreset(const std::string& path) {
        std::vector<uint8_t> raw;
        if (!readFile(path, raw)) { message("Cannot read " + path); return {}; }
        const std::string doc(raw.begin(), raw.end());
        PatchFile file;
        const bool patch = readPatchFile(raw, file);
        if (!patch && doc.find("<fsvr") == std::string::npos) { message(std::filesystem::u8path(path).filename().u8string() + " is not an FSVR preset"); return {}; }
        const Bank b = readPatches(raw, "");
        if (b.perfs.empty()) { message("No performance in " + std::filesystem::u8path(path).filename().u8string()); return {}; }
        std::string name = trimmed(patch ? file.name : xmlText(doc, "name")).substr(0, 12);
        if (name.empty()) name = b.perfs[0].name;
        riffOff();
        dev.allNotesOff();
        dev.loadSyx(b.perfs[0].syx.data(), b.perfs[0].syx.size(), 0, 0);
        followPerf(b.perfs[0], &b);
        adopt();
        return name;
    }

    static bool isPreset(const std::string& path) {   // a .synp or an XML .fsvr, by its content
        std::vector<uint8_t> raw;
        if (!readFile(path, raw)) return false;
        if (PatchFile f; readPatchFile(raw, f)) return !readPatches(f.syx, "").perfs.empty();   // a voice or an Fseq alone is a bank of one
        const std::string doc(raw.begin(), raw.begin() + (long)std::min<size_t>(raw.size(), 4096));
        const size_t at = doc.find_first_not_of(" \t\r\n\xEF\xBB\xBF");
        return at != std::string::npos && doc[at] == '<' && doc.find("<fsvr") != std::string::npos;
    }

    // One patch file imported: the preset plays at once, and the Save modal opens on its name.
    void importPreset(const std::string& path) {
        std::lock_guard<std::mutex> g(ctl);
        const std::string name = playPreset(path);
        if (name.empty()) return;
        put(edited, 1);   // in no bank yet
        st.setData("save.name", name);
        put(saveBank, saveRow((int)get(browseBank)));
        st.setData("save.then_close", "");
        st.setData("hollow.modal", "dialog_save");
    }

    // ---- copy and paste ------------------------------------------------------------------------------

    // The pages' right-click menus send "copy <clip> <prefix> <suffix>" and "paste <clip> <prefix> <suffix>" as
    // text data clip.request. A copy keeps every param whose id is the prefix, a name and the suffix, by that name
    // ("op.3.v." and ".p1" keep operator 3's voiced params as coarse, eg_l1 and so on); a paste sets the params
    // the names make with its own prefix and suffix, as edits the engine hears. A voiced and an unvoiced
    // operator's envelope params share their names, so an envelope pastes across the two.
    std::map<std::string, std::vector<std::pair<std::string, double>>> clips;
    struct PartClip { bool held = false; uint8_t perf[52] = {}; uint8_t voice[608] = {}; int user = 0; } partClip;

    void clipRequest(const std::string& r) {
        std::vector<std::string> w;
        for (size_t a = 0; a < r.size();) {
            const size_t e = std::min(r.find(' ', a), r.size());
            w.push_back(r.substr(a, e - a));
            a = e + 1;
        }
        w.resize(4);
        std::lock_guard<std::mutex> g(ctl);
        if (w[1] == "part") { partRequest(w[0] == "copy", w[2]); return; }
        const std::string &pre = w[2], &suf = w[3];
        if (w[0] == "copy") {
            auto& c = clips[w[1]];
            c.clear();
            for (size_t i = 0; i < st.size(); ++i) {
                const std::string& id = st.def(i).id;
                if (id.size() > pre.size() + suf.size() && id.compare(0, pre.size(), pre) == 0 && id.compare(id.size() - suf.size(), suf.size(), suf) == 0)
                    c.emplace_back(id.substr(pre.size(), id.size() - pre.size() - suf.size()), st.get(i));
            }
        } else if (w[0] == "paste") {
            for (auto& [name, v] : clips[w[1]]) choose(st.indexOf(pre + name + suf), v);
        }
    }

    // "copy part pN" and "paste part pN": the part's 52 performance bytes and its voice. A paste keeps the channels
    // the part receives on (Rcv Max and Rcv Ch), so it answers where it did, and goes in as a load does: the bytes
    // as parameter changes, the voice as one bulk, and adopt reads what the engine took back into the params.
    void partRequest(bool copy, const std::string& part) {   // under ctl
        const int p = part.size() == 2 && part[0] == 'p' && part[1] >= '1' && part[1] <= '4' ? part[1] - '1' : -1;
        if (p < 0) return;
        const int at = 192 + 52 * p;
        if (copy) {
            std::memcpy(partClip.perf, model.perf + at, 52);
            std::memcpy(partClip.voice, model.voice[p], 608);
            partClip.user = userVoice[p];
            partClip.held = true;
            return;
        }
        if (!partClip.held) return;
        uint8_t perf[400];
        std::memcpy(perf, model.perf, 400);
        for (int k = 0; k < 52; ++k)
            if (k != 3 && k != 4) perf[at + k] = partClip.perf[k];
        dev.allNotesOff();
        for (int i : fieldParams) {
            const Field& f = fields[(size_t)i];
            if (f.area == Performance && f.off >= at && f.off < at + 52) send(f, perf);
        }
        sendVoice(p, partClip.voice);
        adopt();
        putUser(partUser[p], userVoice[p], partClip.user);
        put(edited, 1);
        syncBrowse();
    }

    // ---- right-click on a browser row ---------------------------------------------------------------

    // The row the right-click was on: the browser's tab says what it lists, and its code which one, "U12"
    // a user item, "A001" a factory performance or voice, "01" a factory Fseq.
    struct Target { int kind = -1, user = 0, factory = -1; };
    Target target;
    std::string itemSeen, bankSeen, browseContextSeen;
    int clip = -1;                     // Copy Attributes: the category, -1 before any copy
    int bankTarget = -2;               // the bank row: -1 the factory's, else a library bank

    std::string browseTab() const {
        Json ui;
        return hollow::parseJson(st.ui(), ui) ? ui["vars"]["browse"].str("perf") : "perf";
    }

    // A browser row's item by its code: U and a number for the library's, A001 (a performance or voice) or 01
    // (an Fseq) for the factory's.
    static Target targetOf(int kind, const std::string& code) {
        Target t;
        t.kind = kind;
        if (!code.empty() && code[0] == 'U') t.user = std::atoi(code.c_str() + 1);
        else if (kind == 2) t.factory = std::atoi(code.c_str()) - 1;
        else if (code.size() >= 2 && code[0] >= 'A' && code[0] <= 'K') {
            const int num = std::atoi(code.c_str() + 1) - 1;
            t.factory = kind == 0 ? (code[0] - 'A') * 128 + num : factoryVoice(code[0] - 'A' + 2, num);
        }
        return t;
    }

    const Item* itemOf(const Target& t) const {
        const std::vector<Item>* f = t.kind == 0 ? &factory.perfs : t.kind == 1 ? &factory.voices : &factory.fseqs;
        if (t.user) return t.kind == 0 ? lib.perf(t.user) : t.kind == 1 ? lib.voice(t.user) : lib.fseq(t.user);
        return t.factory >= 0 && t.factory < (int)f->size() ? &(*f)[(size_t)t.factory] : nullptr;
    }

    const Library::Ref* refOf(const Target& t) const {
        const std::vector<Library::Ref>& l = t.kind == 0 ? lib.perfs : t.kind == 1 ? lib.voices : lib.fseqs;
        return t.user >= 1 && t.user <= (int)l.size() ? &l[(size_t)t.user - 1] : nullptr;
    }

    // ---- the browser on the patch library ---------------------------------------------------------
    //
    // The browser's lists are the library's (library_browse.h): the full form on the Library page and the quick form
    // under the LCD each show a search, their rows text data the processor writes, a line each,
    // "n<TAB>star<TAB>mark<TAB>name<TAB>category<TAB>bank<TAB>code". The row's key finds the item to load
    // among the banks FSVR holds (byKey). The arrows step through the view the patch was picked from (spec/browse.md 1).

    LibraryLink library;
    FeatureFields features;
    std::vector<int> factoryCategories;    // data/factory_categories.json: each factory voice's, 0 none
    std::map<std::string, std::vector<Target>> byKey;   // every item FSVR holds by its key, the factory's first
    struct BrowseRow {
        std::string key;
        Target target;
        bool star = false, junk = false;
        std::vector<std::string> tags;     // the user's own
    };
    std::vector<BrowseRow> rows[2];        // the full form's rows, then the quick form's
    // The full form's rows picked (browse.picked, the list's "picked": Ctrl, Shift, Ctrl+A), by key, so they follow
    // their rows as the list is asked again. Two or more, and the column and the row menu act on them all.
    std::vector<std::string> picked;
    std::string pickedSeen;
    std::string askedText[2];              // the request each list last asked, as text
    synp::json::Value askedQuery[2];       // and its query, which a row picked from it steps through
    std::string similarKey;                // the item Similar lists rows like, "" none
    std::string chosenSeen;                // live.bank.chosen as last read
    bool firstDue = false;                 // a bank the user chose: its list's first row loads when the list comes, unless
    unsigned firstAt = 0, firstPicks = 0;  // something loaded or was picked since (adopted, picks moved on), the view changed
    std::string firstInputs;               // from the bank as chosen (browseInputs), or a few seconds went by first
    std::chrono::steady_clock::time_point firstUntil;
    unsigned picks = 0;                    // rows picked, by the user or the arrows
    std::string pickedKey;                 // the item the arrows step from, and the query it was picked from
    synp::json::Value pickedQuery;
    int pickedKind = -1;
    int stepBy = 0;                        // a step asked and not answered, -1 or 1; 0 none
    bool stepFellBack = false;             // and it was asked again of the item's bank
    std::string starSeen, filterSeen, browseSeen, dropSeen, bankDropSeen;
    std::set<std::string> tagFilter;          // the Filters column's Tags switched on: an item must have each
    std::map<std::string, int> userTagCount;  // the user's tags over the view, by tag
    std::vector<std::string> tagWaiting;      // the patches dropped on New Tag..., which its dialog's Add tags
    std::string browseInputs;              // what the lists were last asked from: the controls, the tab, the text
    int browseRow = -1, quickRow = -1, browseAll = -1, browseQuick = -1, browseShow = -1, browseFold = -1, canPrev = -1, canNext = -1, browseSimilar = -1;
    int browseFilter[9] = {};
    int infoStar = -1, infoJunk = -1, infoMark = -1, infoKind = -1, infoRiff = -1;
    int infoPartOn[4] = {-1, -1, -1, -1};   // info.part.N.on: 0 while part N plays nothing ("off", drawn grey)

    // The feature fields as data/fs1r_sysex.json places them (the fields of part 1 and its voice) and the values the
    // params' labels give off, mono and the formant form.
    void featureFields() {
        auto bits = [&](const std::string& id) {
            Bits b;
            const int i = P(id);
            if (i < 0 || fields[(size_t)i].area < 0) return b;
            const Field& f = fields[(size_t)i];
            b.off = f.off, b.shift = f.shift, b.width = f.width;
            return b;
        };
        auto label = [&](const std::string& id, const char* name, int def) {   // the byte a label stands for
            const int i = P(id);
            if (i < 0) return def;
            const auto& labels = st.def((size_t)i).labels;
            for (size_t k = 0; k < labels.size(); ++k)
                if (labels[k] == name) return fields[(size_t)i].toRaw(st.def((size_t)i).min + (double)k);
            return def;
        };
        FeatureFields& f = features;
        f.fseqPart = bits("fseq.part");
        for (int p = 0; p < 4; ++p) {
            const std::string s = ".p" + std::to_string(p + 1);
            f.partBank[p] = bits("part.bank" + s), f.partProgram[p] = bits("part.program" + s);
            f.partRcv[p] = bits("part.rcv_ch" + s), f.partPoly[p] = bits("part.poly" + s);
        }
        f.bankOff = label("part.bank.p1", "off", f.bankOff);
        f.rcvOff = label("part.rcv_ch.p1", "off", f.rcvOff);
        f.mono = label("part.poly.p1", "mono", f.mono);
        const char* switches[4] = {"op.8.v.fseq_sw.p1", "op.1.v.fseq_sw.p1", "op.8.u.fseq_sw.p1", "op.1.u.fseq_sw.p1"};
        for (int k = 0; k < 4; ++k) {   // the four bytes the switches are in, whole: any operator's bit in each
            f.fseqSwitch[k] = bits(switches[k]);
            f.fseqSwitch[k].shift = f.fseqSwitch[k].width = 0;
        }
        for (int op = 0; op < 8; ++op) {
            const std::string o = "op." + std::to_string(op + 1);
            f.level[op] = bits(o + ".v.level.p1"), f.form[op] = bits(o + ".v.form.p1"), f.noise[op] = bits(o + ".u.level.p1");
        }
        f.formant = label("op.1.v.form.p1", "frmt", f.formant);
        Json j;
        if (hollow::parseJson(skinFile("data/factory_categories.json"), j))
            for (auto& c : j["voices"].items) factoryCategories.push_back((int)c.integer());
    }

    // The library on the user's folder and the built-in banks, its own files beside the folder (with Settings.json).
    void openLibrary() {
        featureFields();
        synp::LibraryConfig c;
        c.userData = optionsFile("");
        c.builder = std::string("FSVR ") + FSVR_VERSION;
        c.raw = {"syx", "fs1"};
        analysed = sharedStore(optionsFile("analysis.json"));
        c.adapters = {makeAdapter(features, std::make_shared<const std::vector<Item>>(factory.voices), factoryCategories, analysed)};
        synp::LibrarySource user;
        user.id = "user";
        user.label = "Library";
        user.path = lib.dir;
        user.root = "user";
        user.writable = true;   // patches dropped on a bank are copied and moved through it; FSVR writes the rest itself
        user.ignore = {"Deleted"};
        synp::LibrarySource builtin;   // the factory set and the built-in banks, as the bank manager lists them
        builtin.id = "fsvr";
        builtin.label = "FSVR";
        builtin.root = "library";
        builtin.files = {"Yamaha FS1R/Performances.syx", "Yamaha FS1R/Voices.syx", "Yamaha FS1R/Fseqs.syx",
                         "Yamaha FS1R (Bonus)/1 Best of DX.syx", "Yamaha FS1R (Bonus)/2 Popular.syx", "Yamaha FS1R (Bonus)/3 Cyber.syx",
                         "Yamaha FS1R (Bonus)/4 WX5.syx", "Templates/Templates.syx"};
        builtin.read = [](const std::string& name, std::vector<uint8_t>& out) {
            static const std::map<std::string, const char*> files = {
                {"Yamaha FS1R/Performances.syx", "fs1r_performances.syx"}, {"Yamaha FS1R/Voices.syx", "fs1r_presets.syx"},
                {"Yamaha FS1R/Fseqs.syx", "fs1r_fseqs.syx"},               {"Yamaha FS1R (Bonus)/1 Best of DX.syx", "1_Best_of_DX.syx"},
                {"Yamaha FS1R (Bonus)/2 Popular.syx", "2_Popular.syx"},    {"Yamaha FS1R (Bonus)/3 Cyber.syx", "3_Cyber.syx"},
                {"Yamaha FS1R (Bonus)/4 WX5.syx", "4_WX5.syx"},           {"Templates/Templates.syx", "templates.syx"}};
            const auto f = files.find(name);
            if (f == files.end()) return false;
            out = factoryBytes(f->second);
            return !out.empty();
        };
        c.sources = {builtin, user};
        std::string err;
        if (!library.open(c, err)) return message("The patch library would not open: " + err);
        // the pack files' writes go through it, and it says which may change: their banks read again with that
        lib.synpCall = [this](synp::json::Value r) { return library.now(std::move(r)); };
        lib.rescan(true);
    }

    // Every item FSVR holds, by its key: the factory's, then the library's by U number, the built-in banks' among them.
    void indexKeys() {
        byKey.clear();
        const std::vector<Item>* f[3] = {&factory.perfs, &factory.voices, &factory.fseqs};
        for (int kind = 0; kind < 3; ++kind) {
            for (size_t i = 0; i < f[kind]->size(); ++i) {
                Target t;
                t.kind = kind, t.factory = (int)i;
                byKey[itemKey((*f[kind])[i])].push_back(t);
            }
            const std::vector<Library::Ref>& l = kind == 0 ? lib.perfs : kind == 1 ? lib.voices : lib.fseqs;
            for (size_t n = 1; n <= l.size(); ++n) {
                Target t;
                t.kind = kind, t.user = (int)n;
                if (const Item* it = itemOf(t)) byKey[itemKey(*it)].push_back(t);
            }
        }
    }

    static int kindOfTab(const std::string& tab) { return tab == "voice" ? 1 : tab == "fseq" ? 2 : 0; }
    static const char* kindName(int kind) { return kind == 1 ? "voice" : kind == 2 ? "fseq" : "performance"; }

    // The keys of a bank's items of a kind, the banks in the folders under it too: browse.bank 0 the factory's.
    std::vector<std::string> bankKeys(int bank, int kind) {
        std::vector<std::string> keys;
        auto add = [&](const std::vector<Item>& items) {
            for (auto& it : items) keys.push_back(itemKey(it));
        };
        if (bank <= 0) {
            add(kind == 0 ? factory.perfs : kind == 1 ? factory.voices : factory.fseqs);
            return keys;
        }
        if (bank - 1 >= (int)lib.banks.size()) return keys;
        for (const int k : lib.under(bank - 1)) {
            const Bank& b = lib.banks[(size_t)k];
            add(kind == 0 ? b.perfs : kind == 1 ? b.voices : b.fseqs);
        }
        return keys;
    }

    // The query a list shows: the quick form's is the search box's text and the tab's kind in every bank.
    BrowseQuery browseQuery(bool quick) {
        BrowseQuery q;
        const int kind = kindOfTab(browseTab());
        q.kind = kindName(kind);
        q.text = trimmed(st.data("live.browse.filter"));
        q.junk = "hide";
        if (quick) return q;
        if (get(browseAll) == 0) {
            q.scoped = true;
            q.keys = bankKeys((int)get(browseBank), kind);
        }
        const int v = (int)get(browseCategory);
        if (v >= 3 && v <= 24) q.category = synp::kFs1rCodes[v - 2];
        applyShow(q, (int)get(browseShow));
        for (int k = 0; k < 9; ++k)
            if (get(browseFilter[k]) > 0) q.tags.push_back(kBrowseFilters[k].tag);
        q.userTags.assign(tagFilter.begin(), tagFilter.end());
        return q;
    }

    // The item of a kind that plays: the performance, the selected part's voice, the Fseq.
    Target playingTarget(int kind) const {
        Target t;
        t.kind = kind;
        if (kind == 0) {
            if (get(perfBank) == 1) t.user = userPerf;
            else t.factory = (int)get(perfProgram);
        } else if (kind == 1) {
            const int p = selectedPart(), vb = (int)get(partBank[p]);
            if (vb == 1) t.user = userVoice[p];
            else t.factory = factoryVoice(vb, (int)get(partProgram[p]) - 1);
        } else {
            if (get(fseqBank) == 1) t.factory = (int)get(fseqNumber);
            else t.user = userFseq;
        }
        return t;
    }

    std::string playingKey(int kind) const {
        const Item* it = itemOf(playingTarget(kind));
        return it ? itemKey(*it) : std::string();
    }

    // A factory item's code (A001, a voice's by its bank PrA..PrK, 01 an Fseq), a library item's U number.
    std::string codeOf(const Target& t) const {
        char code[16] = "";
        if (t.user) std::snprintf(code, sizeof code, "U%d", t.user);
        else if (t.kind == 2) std::snprintf(code, sizeof code, "%02d", t.factory + 1);
        else if (t.kind == 0) std::snprintf(code, sizeof code, "%c%03d", 'A' + t.factory / 128, t.factory % 128 + 1);
        else std::snprintf(code, sizeof code, "%c%03d", t.factory < 256 ? 'A' + t.factory / 128 : 'C' + (t.factory - 256) / 128, t.factory % 128 + 1);
        return code;
    }

    // The target a key loads: of its copies, one in the banks given (browsedBanks: the bank browsed and those
    // under it, -1 the factory's), else the first.
    bool targetOf(const std::string& key, int kind, Target& out, const std::vector<int>* prefer = nullptr) const {
        const auto it = byKey.find(key);
        if (it == byKey.end()) return false;
        const Target* best = nullptr;
        for (const Target& t : it->second) {
            if (t.kind != kind) continue;
            if (!best) best = &t;
            const Library::Ref* ref = refOf(t);
            if (prefer && std::find(prefer->begin(), prefer->end(), ref ? ref->bank : -1) != prefer->end()) {
                best = &t;
                break;
            }
        }
        if (best) out = *best;
        return best != nullptr;
    }

    std::vector<int> browsedBanks() const {
        const int bank = (int)get(browseBank) - 1;
        return bank < 0 || bank >= (int)lib.banks.size() ? std::vector<int>{-1} : lib.under(bank);
    }

    // A bank's view (a query of the bank's keys) lists everything in it: synp folds a group's variants into its head
    // and the copies of a sound into one row unless asked not to, and the browser has no way to open a group, so the
    // four other voices of a Vocal Snippets word were out of reach. A search of every bank stays folded.
    static void unfoldBank(synp::json::Value& request) {
        const synp::json::Value* q = request.get("query");
        if (q && q->get("keys")) request.set("fold", synp::json::Value::boolean(false));
    }

    synp::json::Value listRequest(int list) {
        using synp::json::Value;
        const BrowseQuery q = browseQuery(list == 1);
        Value r = Value::object();
        if (list == 0 && !similarKey.empty()) {
            BrowseQuery like;   // Similar asks of the kind, and leaves junk out unless shown
            like.kind = q.kind;
            like.junk = q.junk == "only" ? "show" : q.junk;
            r.set("op", Value::string("similar"));
            r.set("key", Value::string(similarKey));
            r.set("query", like.value());
            r.set("limit", Value::number(500));
            return r;
        }
        r.set("op", Value::string("search"));
        r.set("query", q.value());
        r.set("limit", Value::number(10000));
        unfoldBank(r);
        return r;
    }

    // An answer's ok, or null for an error; and an error's code.
    static const synp::json::Value* okOf(const synp::json::Value& a) { return a.get("ok"); }
    static std::string errorOf(const synp::json::Value& a) {
        const synp::json::Value* e = a.get("error");
        return e ? field(*e, "code") : std::string();
    }

    static std::string field(const synp::json::Value& row, const char* name) {
        const synp::json::Value* v = row.get(name);
        return v ? v->str() : std::string();
    }
    static double number(const synp::json::Value& row, const char* name) {
        const synp::json::Value* v = row.get(name);
        return v && v->type == synp::json::Value::Number ? v->n : 0;
    }
    static bool flag(const synp::json::Value& row, const char* name) {
        const synp::json::Value* v = row.get(name);
        return v && v->type == synp::json::Value::Bool && v->b;
    }

    // An answer's rows as a list's lines; the rows whose item FSVR does not hold (a file it read differently) are left out.
    void publishRows(int list, const synp::json::Value& answer) {
        const synp::json::Value* found = answer.get("rows");
        const int kind = kindOfTab(browseTab());
        const std::vector<int> prefer = browsedBanks();
        rows[list].clear();
        std::string text;
        if (found)
            for (auto& r : found->items) {
                BrowseRow row;
                row.key = field(r, "key");
                if (!targetOf(row.key, kind, row.target, &prefer)) continue;
                row.star = flag(r, "star"), row.junk = flag(r, "junk");
                row.tags = stringsOf(r, "userTags");
                const std::string native = field(r, "categoryNative");
                std::string cat;
                for (int c = 1; c < 23; ++c)
                    if (native == synp::kFs1rCodes[c]) cat = kCategories[c];
                const Library::Ref* ref = refOf(row.target);
                const std::string bank = ref ? lib.banks[(size_t)ref->bank].name : "Yamaha FS1R";
                const int mark = flag(r, "junk") ? 8 : (int)number(r, "mark");
                rows[list].push_back(row);
                std::string mine;   // the user's tags, a "|" between, for the row menu's Remove items
                for (auto& g : row.tags) mine += (mine.empty() ? "" : "|") + g;
                // a patch of a read-only bank (the factory's, a .synpack's) is copied even with Shift: the drag's "dragFixed"
                const bool fixed = !ref || lib.banks[(size_t)ref->bank].readonly();
                // and 1 when Analyse would measure it, which the row menu adds up: "Analyse 3 New Sounds"
                const Item* it = itemOf(row.target);
                const Bank* in = ref ? &lib.banks[(size_t)ref->bank] : &factory;
                const bool fresh = it && fsvr::analysis::analysable(*it) && !analysedNow(*it, in);
                text += std::to_string(rows[list].size()) + "\t" + (flag(r, "star") ? "1" : "0") + "\t" + std::to_string(mark) + "\t" +
                        field(r, "name") + "\t" + cat + "\t" + bank + "\t" + codeOf(row.target) + "\t" + mine + "\t" + (fixed ? "1" : "") + "\t" +
                        (fresh ? "1" : "0") + "\n";
            }
        const char* key = list ? "live.quick.rows" : "live.browse.rows";
        if (st.data(key) != text) st.setData(key, text);
        if (list == 0 && !picked.empty() && st.data("browse.picked") == pickedSeen) {   // the picks where their rows are now (unless
            // the list has picked anew since they were read); one no longer listed goes
            std::string ids;
            std::vector<std::string> kept;
            for (size_t i = 0; i < rows[0].size(); ++i)
                if (std::find(picked.begin(), picked.end(), rows[0][i].key) != picked.end()) ids += std::to_string(i + 1) + "\n", kept.push_back(rows[0][i].key);
            if (kept.size() < 2) kept.clear(), ids.clear();
            picked = kept;
            pickedSeen = ids;
            if (st.data("browse.picked") != ids) st.setData("browse.picked", ids);
            infoDue = true;
        }
        if (list == 0) {
            const synp::json::Value* total = answer.get("total");
            const size_t all = total && total->type == synp::json::Value::Number ? (size_t)total->n : rows[0].size();
            const char* kinds[3] = {"performances", "voices", "Fseqs"};
            std::string status = std::to_string(rows[0].size()) + (all > rows[0].size() ? " of " + std::to_string(all) : "") + " " + kinds[kind];
            if (!similarKey.empty()) status = std::to_string(rows[0].size()) + " like " + st.data("live.browse.similar");   // the chip's caption
            st.setData("live.browse.status", status);
        }
        lightRows();
        if (list == 0 && firstDue) {   // the bank the user opened: its first patch plays, as a press on it would (a bank of one is heard at once)
            // A pick the GUI made that the worker has not read yet (a press on a row as the list came) wins too. An empty
            // answer waits for the next: a bank chosen as it appears is listed before the library has read it.
            auto pending = [&](int i) { return i >= 0 && st.get((size_t)i) != sel[(size_t)i]; };
            if (adopted != firstAt || picks != firstPicks || pending(browseRow) || pending(browsePerf) || browseInputs != firstInputs ||
                get(browseAll) != 0 || !similarKey.empty() || std::chrono::steady_clock::now() > firstUntil)
                firstDue = false;
            else if (!rows[0].empty()) {
                firstDue = false;
                if (rows[0][0].key != playingKey(kind)) pickRow(0, 1);
                else pickedKey = rows[0][0].key, pickedKind = kind, pickedQuery = askedQuery[0].get("query") ? *askedQuery[0].get("query") : synp::json::Value();
                if (browseRow >= 0) put(browseRow, 1);
            }
        }
    }

    // Each list lights the row of what plays: a load from anywhere (the host, a program change) moves it.
    void lightRows() {
        const std::string key = playingKey(kindOfTab(browseTab()));
        for (int list = 0; list < 2; ++list) {
            int at = 0;
            for (size_t i = 0; i < rows[list].size() && !at; ++i)
                if (rows[list][i].key == key) at = (int)i + 1;
            const int param = list ? quickRow : browseRow;
            if (param >= 0 && st.get((size_t)param) == sel[(size_t)param] && get(param) != at) put(param, at);
        }
    }

    // Loads a target as the old lists did: a performance, a voice into the selected part, an Fseq.
    void loadTarget(const Target& t) {
        if (t.kind == 0) {
            if (t.user) { putUser(perfUser, userPerf, t.user); put(perfBank, 1); loadUserPerf(t.user); }
            else { put(perfProgram, t.factory); loadFactoryPerf(t.factory); }
        } else if (t.kind == 1) {
            const int p = selectedPart();
            if (t.user) {
                putUser(partUser[p], userVoice[p], t.user);
                choose(partBank[p], 1);
            } else {
                const int bank = t.factory < 256 ? 2 + t.factory / 128 : 4 + (t.factory - 256) / 128;
                choose(partBank[p], bank);
                choose(partProgram[p], t.factory % 128 + 1);
            }
            loadPartVoice(p);
        } else {
            if (t.user) { putUser(fseqUser, userFseq, t.user); choose(fseqBank, 0); loadUserFseq(t.user); }
            else { choose(fseqBank, 1); choose(fseqNumber, t.factory); loadFactoryFseq(t.factory); }
        }
    }

    // A row picked: it loads, and the arrows step through the list it was picked from from then on.
    void pickRow(int list, int row) {
        if (row < 1 || row > (int)rows[list].size()) return;
        ++picks;
        const BrowseRow r = rows[list][(size_t)row - 1];
        loadTarget(r.target);
        pickedKey = r.key;
        pickedKind = r.target.kind;
        const synp::json::Value* q = similarKey.empty() || list ? askedQuery[list].get("query") : nullptr;
        pickedQuery = q ? *q : synp::json::Value();
        if (list == 1) put(browseQuick, 0);   // the quick form closes on a pick
        askPlace();
    }

    // The query the arrows step through: the view the patch was picked from, else (nothing picked, or another patch loaded
    // since) its bank.
    synp::json::Value stepQuery(const std::string& key, int kind, bool bank) {
        if (!bank && key == pickedKey && kind == pickedKind && pickedQuery.type == synp::json::Value::Object) return pickedQuery;
        BrowseQuery q;
        q.kind = kindName(kind);
        q.junk = "show";
        q.scoped = true;
        Target t;
        if (targetOf(key, kind, t)) {
            const Library::Ref* ref = refOf(t);
            q.keys = bankKeys(ref ? ref->bank + 1 : 0, kind);
        }
        return q.value();
    }

    void askStep(int by, bool bank) {
        using synp::json::Value;
        const int kind = kindOfTab(browseTab());
        const std::string key = playingKey(kind);
        if (key.empty()) return;
        Value r = Value::object();
        r.set("op", Value::string("step"));
        r.set("query", stepQuery(key, kind, bank));
        unfoldBank(r);
        r.set("key", Value::string(key));
        r.set("by", Value::number(by));
        library.ask(by ? "step" : "place", std::move(r));
        if (by) stepBy = by, stepFellBack = bank;
    }
    void askPlace() { askStep(0, false); }

    // A step's answer: the patch it lands on loads; not-in-view asks the item's bank instead.
    void stepped(const synp::json::Value& answer) {
        const int by = stepBy;
        stepBy = 0;
        const synp::json::Value* a = okOf(answer);
        if (!a) {
            if (errorOf(answer) == "not-in-view" && !stepFellBack) askStep(by, true);
            return;
        }
        const std::string key = field(*a, "key");
        Target t;
        const std::vector<int> prefer = browsedBanks();
        if (key.empty() || !targetOf(key, kindOfTab(browseTab()), t, &prefer)) return;
        loadTarget(t);
        if (stepFellBack) pickedKey.clear();
        else pickedKey = key;
        askPlace();
    }

    // Where the patch stands in what the arrows step through: "12 of 40" in the LCD, and the ends disable a button.
    void placed(const synp::json::Value& answer) {
        const synp::json::Value* a = okOf(answer);
        if (!a) {
            if (errorOf(answer) == "not-in-view" && !pickedKey.empty()) {   // the view has lost it: its bank
                pickedKey.clear();
                askPlace();
            }
            return;
        }
        const synp::json::Value* at = a->get("place");
        const double place = at && at->type == synp::json::Value::Number ? at->n : -1, total = number(*a, "total");
        put(canPrev, place > 0 ? 1 : 0);
        put(canNext, place >= 0 && place + 1 < total ? 1 : 0);
        st.setData("live.lcd.place", place >= 0 ? std::to_string((int)place + 1) + " of " + std::to_string((int)total) : "");
    }

    // The counts the filters and the categories show: the tags of the view's rows, and its categories'.
    void askCounts() {
        using synp::json::Value;
        BrowseQuery q = browseQuery(false);
        Value t = Value::object();
        t.set("op", Value::string("tags"));
        t.set("query", q.value());
        t.set("limit", Value::number(500));
        library.ask("tags", std::move(t));
        q.category.clear();
        Value f = Value::object();
        f.set("op", Value::string("facets"));
        f.set("query", q.value());
        f.set("facets", Value::strings({"categoryNative"}));   // FS1R's codes: the MIDI words of "category" are fewer (Rd and Pi both Winds)
        library.ask("facets", std::move(f));
        // the Marks, each over the view without them
        BrowseQuery m = browseQuery(false);
        for (int s = 0; s < 10; ++s) {
            applyShow(m, s);
            Value a = Value::object();
            a.set("op", Value::string("search"));
            a.set("query", m.value());
            a.set("limit", Value::number(0));
            unfoldBank(a);
            library.ask("show." + std::to_string(s), std::move(a));
        }
    }

    void publishCounts(const synp::json::Value& tags, bool isTags) {
        if (isTags) {
            const synp::json::Value* list = tags.get("tags");
            for (const BrowseFilter& f : kBrowseFilters) {
                int n = 0;
                if (list)
                    for (auto& t : list->items) {
                        const std::string k = field(t, "key"), v = field(t, "value");
                        if ((k.empty() ? v : k + ":" + v) == f.tag || (k + ":" + v) == f.tag) n += (int)number(t, "count");
                    }
                st.setData(std::string("live.browse.n.") + (std::strchr(f.param, '.') + 3), n ? std::to_string(n) : "");
                tagCount[&f - kBrowseFilters] = n;
            }
            userTagCount.clear();
            if (list)
                for (auto& t : list->items)
                    if (field(t, "source") == "user") {
                        const std::string k = field(t, "key"), v = field(t, "value");
                        userTagCount[k.empty() ? v : k + ":" + v] += (int)number(t, "count");
                    }
            const synp::json::Value* names = tags.get("markNames");
            for (int m = 1; m <= 7; ++m) {
                const synp::json::Value* name = names ? names->get(std::to_string(m)) : nullptr;
                markNames[m] = name ? name->str() : "";
                st.setData("live.mark.name." + std::to_string(m), markNames[m]);
            }
            return;
        }
        int count[23] = {};
        if (const synp::json::Value* list = tags.get("categoryNative"))
            for (auto& c : list->items)
                for (int k = 1; k < 23; ++k)
                    if (field(c, "value") == synp::kFs1rCodes[k]) count[k] = (int)number(c, "count");
        for (int k = 1; k < 23; ++k) {
            st.setData("live.browse.count." + std::to_string(k + 2), count[k] ? std::to_string(count[k]) : "");
            catCount[k + 2] = count[k];
        }
    }

    // The Filters column's Marks, one at a time (browse.show): 0 all but junk, 1 starred, 2 to 8 the colours 1 to 7, 9 junk alone.
    static void applyShow(BrowseQuery& q, int show) {
        q.starred = show == 1;
        q.mark = show >= 2 && show <= 8 ? show - 1 : 0;
        q.junk = show == 9 ? "only" : "hide";
    }

    // What the Filters column counts: each of the Marks over the view without them, each category over the view without
    // one, and each filter's tag over the view; and the user's names for the colours (the library's tags answer).
    int showCount[10] = {}, catCount[25] = {}, tagCount[9] = {};
    std::string markNames[8];

    // A filter's name in the Filters column, by its place in kBrowseFilters.
    static const char* filterLabel(int k) {
        static const char* const labels[9] = {"FSEQ", "Formant", "Unvoiced", "Mono", "Poly", "Bright", "Dark", "Fast", "Slow"};
        return labels[k];
    }

    // A colour mark's name: the user's, when the library keeps one, else its own (spec/browse.md 6).
    // The colour names dialog: its boxes hold the names as they are when it opens, and Save keeps what they hold, by the
    // library's markName (library-state.json's markNames): a name of more than 32 characters cut to them, one left as
    // the colour's own or empty taking the name away.
    void markNamesRequest(const std::string& r) {
        using synp::json::Value;
        if (r == "edit") {
            for (int m = 1; m <= 7; ++m) st.setData("mark.new_name." + std::to_string(m), markLabel(m));
            return;
        }
        if (r != "save") return;
        if (!library.isOpen()) return message("The colours' names are kept by the library, which is not open");
        for (int m = 1; m <= 7; ++m) {
            std::string name = trimmed(st.data("mark.new_name." + std::to_string(m)));
            for (size_t at = 0, n = 0; at < name.size(); ++at)   // 32 code points: a UTF-8 lead byte begins each
                if (((unsigned char)name[at] & 0xC0) != 0x80 && ++n > 32) {
                    name = trimmed(name.substr(0, at));
                    break;
                }
            if (name == kMarkNames[m]) name.clear();
            if (name == markNames[m]) continue;
            Value q = Value::object();
            q.set("op", Value::string("markName"));
            q.set("color", Value::number(m));
            q.set("name", Value::string(name));
            const Value a = library.now(std::move(q));
            if (const Value* e = a.get("error")) {
                message("The library did not keep the name: " + field(*e, "message"));
                continue;
            }
            markNames[m] = name;
            st.setData("live.mark.name." + std::to_string(m), name);
        }
        readStateFile();
        infoDue = true;
    }
    std::string markLabel(int m) const { return m >= 1 && m <= 7 ? (markNames[m].empty() ? kMarkNames[m] : markNames[m]) : ""; }

    // The Filters column's rows (live.browse.filters), a line each: id, lamp (library/filter_lamps: 1 and 2 a choice off
    // and on, 3 and 4 a switch off and on, 5 a section folded, 6 open), dot (library/mark_dots), label, count, and the
    // row's font ("h" a section's header, "dim" a row off that the view holds none of). Sections fold by browse.fold's bits; the
    // small ones come first, so that they show whole above the categories.
    void publishFilters() {
        const int fold = (int)get(browseFold), show = (int)get(browseShow), cat = (int)get(browseCategory);
        std::string text;
        auto open = [&](int s, const char* name) {
            const bool folded = fold >> s & 1;
            text += "h:" + std::to_string(s) + "\t" + (folded ? "5" : "6") + "\t\t" + name + "\t\th\n";
            return !folded;
        };
        // a row: its id, lamp, dot, label, count, font, and what patches dropped on it get ("" none: list.md's "drop")
        auto row = [&](const std::string& id, int lamp, int dot, const std::string& label, int count, const std::string& drop = "") {
            text += id + "\t" + std::to_string(lamp) + "\t" + (dot ? std::to_string(dot) : "") + "\t" + label + "\t" +
                    (count > 0 ? std::to_string(count) : "") + "\t" + (count > 0 || lamp == 2 || lamp == 4 ? "" : "dim") + "\t" + drop + "\n";
        };
        if (open(0, "Marks")) {
            row("s:0", show == 0 ? 2 : 1, 0, "All", showCount[0]);
            row("s:1", show == 1 ? 2 : 1, 9, "Starred", showCount[1], "Star");
            for (int m = 1; m <= 7; ++m) row("s:" + std::to_string(m + 1), show == m + 1 ? 2 : 1, m, markLabel(m), showCount[m + 1], "Mark " + markLabel(m));
            row("s:9", show == 9 ? 2 : 1, 8, "Junk", showCount[9], "Junk");
        }
        if (open(4, "Tags")) {   // the user's own, every one they gave, counted over the view; and a row to drop on for a new one
            std::set<std::string> all(tagFilter.begin(), tagFilter.end());
            for (auto& m : state.items().members)
                for (auto& g : state.tags(m.first)) all.insert(g);
            for (auto& g : all) {
                const auto n = userTagCount.find(g);
                row("t:" + g, tagFilter.count(g) ? 4 : 3, 0, g, n == userTagCount.end() ? 0 : n->second, "Tag \"" + g + "\"");
            }
            text += "t:\t\t\tNew Tag...\t\tdim\t+New tag...\n";
        }
        if (open(2, "Character"))
            for (int k = 5; k < 9; ++k) row("f:" + std::to_string(k), get(browseFilter[k]) > 0 ? 4 : 3, 0, filterLabel(k), tagCount[k]);
        if (open(3, "Feature"))
            for (int k = 0; k < 5; ++k) row("f:" + std::to_string(k), get(browseFilter[k]) > 0 ? 4 : 3, 0, filterLabel(k), tagCount[k]);
        if (open(1, "Category"))
            for (int v = 3; v <= 24; ++v)
                row("c:" + std::to_string(v), cat == v ? 2 : 1, 0, kCategories[v - 2], catCount[v], std::string("Category ") + kCategories[v - 2]);
        if (st.data("live.browse.filters") != text) st.setData("live.browse.filters", text);
    }

    // A press on a row of the Filters column, by its id: a section's header folds it; Marks and Category choose one, and
    // the one chosen again none; Character and Feature switch, and a patch must have every one switched on.
    void filterClick(const std::string& id) {
        if (id.size() < 2 || id[1] != ':') return;
        if (id[0] == 't') {   // a tag of the user's switched; New Tag... is for dropping on
            if (id.size() == 2) return message("Drag patches onto New Tag... to give them a tag of a new name");
            if (!tagFilter.erase(id.substr(2))) tagFilter.insert(id.substr(2));
            return;
        }
        if (id.size() < 3) return;
        const int n = std::atoi(id.c_str() + 2);
        if (id[0] == 'h' && n >= 0 && n < 5) put(browseFold, (double)((int)get(browseFold) ^ 1 << n));
        else if (id[0] == 's' && n >= 0 && n <= 9) put(browseShow, n != 0 && (int)get(browseShow) == n ? 0 : n);
        else if (id[0] == 'c' && n >= 3 && n <= 24) put(browseCategory, (int)get(browseCategory) == n ? 0 : n);
        else if (id[0] == 'f' && n >= 0 && n < 9) put(browseFilter[n], get(browseFilter[n]) > 0 ? 0 : 1);
    }

    // ---- the right column while browsing: the bank chosen and the patch playing ------------------------------

    std::string infoKey, infoName, infoSeen;   // the patch the column shows, its name, and what it was made from
    bool infoDue = true;                       // the library or the user's state changed: made again

    std::unique_ptr<Covers> covers;                     // made on first use: it has a thread of its own
    std::string coverWaiting;                           // the picture the column waits to show, "" none
    std::map<std::string, std::string> coverSources;    // by a .synpack's path, its cover's (coverSourceOf); "" none
    std::map<std::string, std::string> readmes;         // by a .synpack's path, its README's text (readmeOf); "" none

    // Where a pack's cover is: its manifest's "image", else its cover.jpg, .jpeg, .png, .webp or .svg; a file in its
    // folder, or an entry of its .synpack after a '|'. "" when it has none. A folder's is looked for each time (a
    // picture put in it shows the next time the bank is chosen); a .synpack's is kept until the library changes.
    std::string coverSourceOf(const std::string& pack, const synp::json::Value& manifest) {
        std::vector<std::string> names;
        if (const std::string image = field(manifest, "image"); !image.empty()) names.push_back(image);
        for (const char* n : {"cover.jpg", "cover.jpeg", "cover.png", "cover.webp", "cover.svg"}) names.push_back(n);
        std::string src;
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::u8path(pack);
        if (std::filesystem::is_directory(dir, ec)) {
            for (auto& n : names)
                if (std::filesystem::is_regular_file(dir / std::filesystem::u8path(n), ec)) {
                    const auto s = (dir / std::filesystem::u8path(n)).u8string();
                    src.assign(s.begin(), s.end());
                    break;
                }
            return src;
        }
        if (auto f = coverSources.find(pack); f != coverSources.end()) return f->second;
        {
            std::vector<uint8_t> zip;
            std::vector<synp::zip::Entry> entries;
            if (readFile(pack, zip) && synp::zip::read(zip, entries))
                for (auto& n : names) {
                    for (auto& e : entries)   // the pack's own first, then one in a folder of it
                        if (e.name == n) src = pack + "|" + e.name;
                    for (auto& e : entries)
                        if (src.empty() && e.name.size() > n.size() && e.name.compare(e.name.size() - n.size() - 1, n.size() + 1, "/" + n) == 0)
                            src = pack + "|" + e.name;
                    if (!src.empty()) break;
                }
        }
        coverSources[pack] = src;
        return src;
    }

    // A pack's README.md, README.txt or README, in its folder or its .synpack: its text, a heading's #s left out, at most
    // 4,000 bytes (cut at a line). "" when it has none. A .synpack's is kept until the library changes.
    std::string readmeOf(const std::string& pack) {
        static const char* const names[] = {"README.md", "README.txt", "README", "readme.md"};
        std::vector<uint8_t> bytes;
        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::u8path(pack);
        if (std::filesystem::is_directory(dir, ec)) {
            for (const char* n : names)
                if (std::filesystem::is_regular_file(dir / n, ec)) {
                    const auto s = (dir / n).u8string();
                    if (readFile(std::string(s.begin(), s.end()), bytes)) break;
                }
        } else if (auto f = readmes.find(pack); f != readmes.end()) {
            return f->second;
        } else {
            std::vector<uint8_t> zip;
            std::vector<synp::zip::Entry> entries;
            if (readFile(pack, zip) && synp::zip::read(zip, entries))
                for (const char* n : names) {
                    for (auto& e : entries)
                        if (e.name == n) bytes = e.data;
                    if (!bytes.empty()) break;
                }
        }
        std::string text, line;
        const std::string all = synp::json::decodeUtf8(bytes.data(), bytes.size());
        for (size_t i = 0; i <= all.size(); ++i) {
            if (i < all.size() && all[i] != '\n') {
                if (all[i] != '\r') line += all[i];
                continue;
            }
            size_t h = 0;
            while (h < line.size() && line[h] == '#') ++h;
            if (h > 0 && h < line.size() && line[h] == ' ') line.erase(0, h + 1);
            if (text.size() + line.size() > 4000) break;
            text += line + "\n";
            line.clear();
        }
        while (!text.empty() && (text.back() == '\n' || text.back() == ' ')) text.pop_back();
        if (!std::filesystem::is_directory(dir, ec)) readmes[pack] = text;
        return text;
    }

    // The patch files in a bank's folder and the folders under it that hold no sysex: another synth's (Library::others).
    int othersUnder(const std::string& path) const {
        int n = 0;
        for (auto& [where, count] : lib.others)
            if (where == path || (where.size() > path.size() && where.compare(0, path.size(), path) == 0 && (where[path.size()] == '/' || where[path.size()] == '\\')))
                n += count;
        return n;
    }

    // live.info.cover: the PNG made of a picture, once it is (Covers); the card shows until then, and when it cannot be.
    void showCover(const std::string& source) {
        if (!covers && !source.empty()) covers = std::make_unique<Covers>();
        const std::string png = source.empty() ? std::string() : covers->of(source);
        st.setData("live.info.cover", png);
        coverWaiting = png.empty() && !source.empty() && !covers->failed(source) ? source : std::string();
    }

    // A library bank's pack manifest: the pack whose folder it is, or is in (the nearest), else none; and its path.
    const synp::json::Value* packOf(const Bank& b, std::string* where = nullptr) const {
        const synp::json::Value* best = nullptr;
        size_t len = 0;
        for (auto& [path, manifest] : lib.packs) {
            const bool in = b.path == path || (b.path.size() > path.size() && b.path.compare(0, path.size(), path) == 0 &&
                                               (b.path[path.size()] == '/' || b.path[path.size()] == '\\'));
            if (in && !path.empty() && path.size() >= len) {
                best = &manifest;
                len = path.size();
                if (where) *where = path;
            }
        }
        return best;
    }

    // The code point at i as JavaScript's charCodeAt gives its first unit (a high surrogate past the BMP); i past it.
    static uint32_t firstUnit(const std::string& s, size_t& i) {
        const unsigned char c = (unsigned char)s[i++];
        int more = c < 0x80 ? 0 : c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        uint32_t cp = more == 0 ? c : more == 1 ? c & 0x1Fu : more == 2 ? c & 0x0Fu : c & 0x07u;
        for (; more > 0 && i < s.size(); --more) cp = cp << 6 | ((unsigned char)s[i++] & 0x3Fu);
        return cp > 0xFFFF ? 0xD800 + ((cp - 0x10000) >> 10) : cp;
    }

    // A bank's card where it has no cover: its pack's accent darkened, else a dark hue from its title, as FS1x's
    // browser has it (BankStrip.tsx, cardColour), so that a bank looks its own and the same each time.
    static std::string cardColour(const std::string& title, const std::string& accent) {
        double r, g, b;
        unsigned rgb = 0;
        if (accent.size() == 7 && accent[0] == '#' && std::sscanf(accent.c_str() + 1, "%6x", &rgb) == 1) {
            r = (rgb >> 16 & 255) * 0.55 / 255, g = (rgb >> 8 & 255) * 0.55 / 255, b = (rgb & 255) * 0.55 / 255;
        } else {
            uint32_t hash = 0;
            for (size_t i = 0; i < title.size();) hash = hash * 31 + firstUnit(title, i);
            const double h = (hash % 360) / 60.0, l = 0.30, c = (1 - std::fabs(2 * l - 1)) * 0.32;
            const double x = c * (1 - std::fabs(std::fmod(h, 2.0) - 1)), m = l - c / 2;
            const int k = std::min(5, (int)h);
            const double rs[6] = {c, x, 0, 0, x, c}, gs[6] = {x, c, c, x, 0, 0}, bs[6] = {0, 0, x, c, c, x};
            r = rs[k] + m, g = gs[k] + m, b = bs[k] + m;
        }
        char out[16];
        std::snprintf(out, sizeof out, "#%02x%02x%02xff", (int)std::lround(r * 255), (int)std::lround(g * 255), (int)std::lround(b * 255));
        return out;
    }

    static std::vector<std::string> stringsOf(const synp::json::Value& v, const char* name) {
        std::vector<std::string> out;
        if (const synp::json::Value* a = v.get(name))
            for (auto& s : a->items)
                if (s.type == synp::json::Value::String && !s.s.empty()) out.push_back(s.s);
        return out;
    }

    // A performance's parts, effects and Fseq for the right column: live.info.part.1 to .4 the voice each part plays, or
    // "off" for a part that plays nothing (its bank off, or it takes no channel: features' rule), info.part.N.on 0 for it,
    // which the skin draws grey; live.info.details its
    // effects' types, reverb, variation and insertion, those that are on, on a line, and its Fseq on the next when
    // one plays (feature:fseq: its part plays and that voice takes the Fseq). Empty for anything else.
    void publishParts(const Item* it, const Bank* bank) {
        const bool perf = it && (it->address == 0x10 || it->address == 0x11) && it->syx.size() >= 9 + 400 + 2;
        std::string details;
        for (int p = 0; p < 4; ++p) {
            std::string part;
            if (perf) {
                const uint8_t* d = it->data();
                const FeatureFields& f = features;
                if (f.ready() && (f.partBank[p].read(d) == f.bankOff || f.partRcv[p].read(d) == f.rcvOff)) part = "off";
                else if (const Item* v = partVoiceOf(*it, bank, p)) part = trimmed(v->name);
                else {   // a voice nothing here holds: its code, as the performance's row has it
                    const uint8_t* q = d + 192 + 52 * p;
                    char code[16];
                    std::snprintf(code, sizeof code, "%c%03d", q[1] >= 2 && q[1] <= 12 ? "  ABCDEFGHIJK"[q[1]] : 'U', q[2] + 1);
                    part = code;
                }
            }
            st.setData("live.info.part." + std::to_string(p + 1), part);
            put(infoPartOn[p], part == "off" ? 0 : 1);
        }
        if (perf) {
            const uint8_t* d = it->data();
            // The types' bytes, as data/fs1r_sysex.json has fx.rev.type, fx.var.type and fx.ins.type (10 01 28, 2B, 2F)
            const int rev = d[168], var = d[171], ins = d[175];
            for (const char* name : {rev > 0 && rev < 17 ? display::REVERB[rev].name : nullptr, var > 0 && var < 29 ? display::VARIATION[var].name : nullptr,
                                     ins > 0 && ins < 41 ? display::INSERTION[ins].name : nullptr})
                if (name) details += (details.empty() ? "" : " \xC2\xB7 ") + std::string(name);
            if (details.empty()) details = "No effects";
            const std::vector<Item> none;
            const std::vector<std::string> uses = featureTags(features, *it, bank ? bank->voices : none, factory.voices);
            if (std::find(uses.begin(), uses.end(), "feature:fseq") != uses.end())
                if (const Item* f = fseqOf(*it, bank)) details += "\nFseq " + trimmed(f->name);
        }
        st.setData("live.info.details", details);
    }

    // live.info.*: the bank the browser has chosen (its card, title, count, creators, description) and the patch
    // playing (name, where it is, who made it, a performance's parts, effects and Fseq, its tags, notes), with its
    // kind, star, junk and colour as info.kind, info.star, info.junk and info.mark for the column to show and light by.
    void publishInfo() {
        using synp::json::Value;
        const int kind = kindOfTab(browseTab());
        std::string bank = "Yamaha FS1R", title = bank, by = "Yamaha", notes, accent, cover;
        std::vector<std::string> lines;   // the card's details: what its pack says of it, and what it holds
        size_t all[3] = {factory.perfs.size(), factory.voices.size(), factory.fseqs.size()};
        auto add = [&](const Bank& b) { all[0] += b.perfs.size(), all[1] += b.voices.size(), all[2] += b.fseqs.size(); };
        int others = 0;
        size_t holdsAt = 0;
        if (get(browseAll) > 0) {
            bank = title = "Every bank";
            by.clear();
            for (auto& b : lib.banks) add(b);
            for (auto& o : lib.others) others += o.second;
        } else if (const int k = (int)get(browseBank) - 1; k >= 0 && k < (int)lib.banks.size()) {
            const Bank& b = lib.banks[(size_t)k];
            bank = title = b.name;
            by.clear();
            all[0] = all[1] = all[2] = 0;
            for (const int u : lib.under(k)) add(lib.banks[(size_t)u]);
            others = othersUnder(b.path);
            std::string pack;
            if (const Value* p = packOf(b, &pack)) {
                cover = coverSourceOf(pack, *p);
                if (const std::string t = field(*p, "title"); !t.empty()) title = t;
                std::vector<std::string> who = stringsOf(*p, "creators");
                if (who.empty() && !field(*p, "vendor").empty()) who.push_back(field(*p, "vendor"));
                by = joinTags(who);
                notes = field(*p, "description");
                if (notes.empty()) notes = readmeOf(pack);
                notes = withoutTitle(notes, title);
                accent = field(*p, "accent");
                if (const std::string s = field(*p, "subtitle"); !s.empty()) lines.push_back(s), holdsAt = 1;
                const std::string version = field(*p, "version"), released = field(*p, "released");
                if (!version.empty() || !released.empty())
                    lines.push_back((version.empty() ? "" : "Version " + version) + (version.empty() || released.empty() ? "" : ", released ") +
                                    (version.empty() && !released.empty() ? "Released " : "") + released);
                const std::string licence = !field(*p, "licence").empty() ? field(*p, "licence") : field(*p, "license");
                if (!licence.empty()) lines.push_back("Licence: " + licence);
                if (const std::string h = field(*p, "homepage"); !h.empty()) lines.push_back(h);
                if (const std::vector<std::string> tags = stringsOf(*p, "tags"); !tags.empty()) lines.push_back("Tags: " + joinTags(tags));
            }
        }
        // What it holds, every kind ("Holds 3 performances, 12 voices and 1 Fseq"): its facts line, or where the line says
        // who made it, the details' under the subtitle.
        static const char* const kinds[3][2] = {{"performance", "performances"}, {"voice", "voices"}, {"Fseq", "Fseqs"}};
        std::vector<std::string> held;
        for (int n = 0; n < 3; ++n)
            if (all[n]) held.push_back(std::to_string(all[n]) + " " + kinds[n][all[n] == 1 ? 0 : 1]);
        std::string holds = "Holds ";
        for (size_t n = 0; n < held.size(); ++n) holds += (n == 0 ? "" : n + 1 == held.size() ? " and " : ", ") + held[n];
        if (held.empty()) holds += "nothing FSVR plays";
        const std::string facts = by.empty() ? holds : "by " + by;
        if (!by.empty()) lines.insert(lines.begin() + (long)holdsAt, holds);
        if (others > 0) lines.push_back(std::to_string(others) + (others == 1 ? " FS1x-only sound" : " FS1x-only sounds") + " not shown");
        std::string details;
        for (auto& l : lines) details += (details.empty() ? "" : "\n") + l;
        if (!notes.empty()) details += (details.empty() ? "" : "\n\n") + notes;
        st.setData("live.info.bank", bank);
        st.setData("live.info.bank_facts", facts);
        st.setData("live.info.bank_notes", details);
        st.setData("live.info.card", cardColour(title, accent));
        st.setData("live.info.card_text", title);
        showCover(cover);

        const Target t = playingTarget(kind);
        const Item* it = itemOf(t);
        infoKey = it ? itemKey(*it) : std::string();
        infoName = it ? trimmed(it->name) : std::string();
        chooseRiff(it);
        std::string place;
        if (it) {
            if (it->address && it->category >= 1 && it->category <= 22) place = kCategories[it->category];
            const Library::Ref* ref = refOf(t);
            place += (place.empty() ? "" : " \xC2\xB7 ") + (ref ? lib.banks[(size_t)ref->bank].name : std::string("Yamaha FS1R")) + " \xC2\xB7 " + codeOf(t);
        }
        const Meta* meta = it && it->meta ? it->meta.get() : nullptr;
        const Library::Ref* own = it ? refOf(t) : nullptr;
        const Bank* home = own ? &lib.banks[(size_t)own->bank] : nullptr;
        publishParts(it, home);
        // who made it: its file's creators, else its pack's, and Yamaha the factory's
        std::vector<std::string> makers = meta ? meta->creators : std::vector<std::string>();
        if (makers.empty() && home)
            if (const Value* p = packOf(*home)) {
                makers = stringsOf(*p, "creators");
                if (makers.empty() && !field(*p, "vendor").empty()) makers.push_back(field(*p, "vendor"));
            }
        if (makers.empty() && it && !own) makers.push_back("Yamaha");
        // its tags: what the filters find in it (the library's, as the Filters column counts them), then its creator's
        std::vector<std::string> tags;
        if (!infoKey.empty() && library.isOpen()) {
            BrowseQuery one;
            one.kind = kindName(kind);
            one.junk = "show";
            one.scoped = true;
            one.keys = {infoKey};
            Value r = Value::object();
            r.set("op", Value::string("tags"));
            r.set("query", one.value());
            r.set("limit", Value::number(100));
            const Value a = library.now(std::move(r));
            if (const Value* ok = okOf(a))
                if (const Value* list = ok->get("tags"))
                    for (int k = 0; k < 9; ++k)
                        for (auto& g : list->items) {
                            const std::string key = field(g, "key"), v = field(g, "value");
                            if ((key.empty() ? v : key + ":" + v) == kBrowseFilters[k].tag || key + ":" + v == kBrowseFilters[k].tag) {
                                tags.push_back(filterLabel(k));
                                break;
                            }
                        }
        }
        if (meta)
            for (auto& g : meta->tags) tags.push_back(g);
        if (!infoKey.empty())   // and the user's own
            for (auto& g : state.tags(infoKey))
                if (std::find(tags.begin(), tags.end(), g) == tags.end()) tags.push_back(g);
        std::string tagText;
        for (auto& g : tags) tagText += (tagText.empty() ? "" : " \xC2\xB7 ") + g;
        st.setData("live.info.name", infoName);
        st.setData("live.info.place", place);
        st.setData("live.info.by", makers.empty() ? "" : "by " + joinTags(makers));
        st.setData("live.info.tags", tagText);
        st.setData("live.info.notes", meta ? withoutTitle(meta->description, infoName) : "");
        const Value* junk = infoKey.empty() ? nullptr : state.member(infoKey, "junk");
        const Value* mark = infoKey.empty() ? nullptr : state.member(infoKey, "mark");
        put(infoStar, !infoKey.empty() && state.star(infoKey) ? 1 : 0);
        put(infoJunk, junk && junk->type == Value::Bool && junk->b ? 1 : 0);
        put(infoMark, mark && mark->type == Value::Number && mark->n >= 1 && mark->n <= 7 ? mark->n : 0);
        put(infoKind, kind);
        if (picked.size() >= 2) {   // several picked: the column is for them all, and lists their names
            std::string names;
            bool stars = true, junks = true;
            int colour = -1;
            for (const BrowseRow& row : rows[0])
                if (std::find(picked.begin(), picked.end(), row.key) != picked.end())
                    if (const Item* p = itemOf(row.target)) names += (names.empty() ? "" : "\n") + trimmed(p->name);
            for (const std::string& k : picked) {
                const Value* j = state.member(k, "junk");
                const Value* m = state.member(k, "mark");
                const int c = m && m->type == Value::Number ? (int)m->n : 0;
                stars = stars && state.star(k);
                junks = junks && j && j->type == Value::Bool && j->b;
                colour = colour < 0 || colour == c ? c : 0;
            }
            st.setData("live.info.name", std::to_string(picked.size()) + " patches");
            st.setData("live.info.place", "Ctrl and Shift pick, Esc lets go");
            st.setData("live.info.by", "");
            st.setData("live.info.picks", names);
            put(infoStar, stars ? 1 : 0);
            put(infoJunk, junks ? 1 : 0);
            put(infoMark, colour > 0 ? colour : 0);
            put(infoKind, 3);
        }
    }

    // A tag as the user typed it, made one that lists and splits safely: trimmed, its tabs, line ends and "|" spaces.
    static std::string tagName(std::string t) {
        for (char& c : t)
            if (c == '\t' || c == '\n' || c == '\r' || c == '|') c = ' ';
        return trimmed(t);
    }

    // Where a folder bank is among the library's packs: its pack's slug and the folder's path in it ("" its top). False
    // for a folder no pack holds.
    bool packAt(const std::string& folder, std::string& slug, std::string& section) {
        using synp::json::Value;
        auto norm = [](std::string p) {
            std::replace(p.begin(), p.end(), '\\', '/');
            while (!p.empty() && p.back() == '/') p.pop_back();
            return p;
        };
        const std::string want = norm(folder);
        Value r = Value::object();
        r.set("op", Value::string("packs"));
        const Value a = library.now(std::move(r));
        size_t best = 0;
        if (const Value* ok = okOf(a))
            if (const Value* packs = ok->get("packs"))
                for (auto& p : packs->items) {
                    const std::string dir = norm(field(p, "file").empty() ? field(p, "dir") : field(p, "file"));   // a pack file's place is its file
                    if (dir.empty() || dir.size() < best || !flag(p, "writable")) continue;
                    if (want == dir || (want.size() > dir.size() && want.compare(0, dir.size(), dir) == 0 && want[dir.size()] == '/')) {
                        best = dir.size();
                        slug = field(p, "slug");
                        section = want.size() > dir.size() ? want.substr(dir.size() + 1) : std::string();
                    }
                }
        return best > 0;
    }

    // Patches dragged onto a bank (live.bank.drop, as dropRows' with the bank's row last): copied into it, or with
    // Shift moved. A patch file of a folder bank goes whole through the library (its meta, uid and history with it;
    // a copy takes a new uid, derived from the original's), into a folder bank; any other patch as its sysex (a
    // performance with the voices and the Fseq that came with it) at the end of the bank, as Save to Bank puts one,
    // and a move then takes the performance, voice or Fseq out of its own bank. A read-only bank's patches are copied.
    void dropOnBank(const std::string& d) {
        using synp::json::Value;
        std::vector<std::string> f;
        for (size_t a = 0; a <= d.size();) {
            const size_t b = std::min(d.find('\t', a), d.size());
            f.push_back(d.substr(a, b - a));
            a = b + 1;
        }
        if (f.size() < 5) return;
        const bool move = f[1] == "move";
        const int k = std::atoi(f[4].c_str()) - 1;   // the factory's row first, then the banks as bank.list lists them
        if (k < 0 || k >= (int)lib.banks.size() || trimmed(f[0]) != lib.banks[(size_t)k].name) return;
        const std::string toName = lib.banks[(size_t)k].name, toPath = lib.banks[(size_t)k].path;
        if (lib.banks[(size_t)k].readonly()) return message(toName + " is read only");
        std::string slug, section;
        const bool inPack = lib.banks[(size_t)k].folder && packAt(toPath, slug, section);
        std::vector<std::string> whole[2];                 // the keys of whole patch files, copied and moved
        std::vector<uint8_t> append;                       // the rest, as sysex
        std::map<int, std::vector<Library::Splice>> cut;   // by bank, what a move takes out
        std::string what, readOnly;
        int count = 0, there = 0;
        for (size_t a = 0; a < f[3].size();) {
            const size_t b = std::min(f[3].find(',', a), f[3].size());
            const int n = std::atoi(f[3].c_str() + a);
            a = b + 1;
            if (n < 1 || n > (int)rows[0].size()) continue;
            const BrowseRow& row = rows[0][(size_t)n - 1];
            const Item* it = itemOf(row.target);
            if (!it) continue;
            const Library::Ref* ref = refOf(row.target);
            if (ref && ref->bank == k) { ++there; continue; }
            const Bank* from = ref ? &lib.banks[(size_t)ref->bank] : nullptr;
            const bool canMove = from && !from->readonly();
            if (move && !canMove) readOnly = from ? from->name : "Yamaha FS1R";
            ++count;
            what = "\"" + trimmed(it->name) + "\"";
            const bool file = from && from->folder && it->entry == -1 && it->file >= 0 && it->file < (int)from->files.size() &&
                              std::filesystem::u8path(from->files[(size_t)it->file].path).extension() == ".synp";
            if (file && inPack) {
                whole[move && canMove].push_back(row.key);
                continue;
            }
            append.insert(append.end(), it->syx.begin(), it->syx.end());
            std::vector<Library::Splice> mine{{it->at, it->len, {}}};
            if (from && row.target.kind == 0) {   // a performance's voices and Fseq that came with it
                for (int v : it->partVoice)
                    if (v >= 0 && v < (int)from->voices.size()) {
                        append.insert(append.end(), from->voices[(size_t)v].syx.begin(), from->voices[(size_t)v].syx.end());
                        if (from->folder) mine.push_back({from->voices[(size_t)v].at, from->voices[(size_t)v].len, {}});
                    }
                if (it->fseq >= 0 && it->fseq < (int)from->fseqs.size()) {
                    append.insert(append.end(), from->fseqs[(size_t)it->fseq].syx.begin(), from->fseqs[(size_t)it->fseq].syx.end());
                    if (from->folder) mine.push_back({from->fseqs[(size_t)it->fseq].at, from->fseqs[(size_t)it->fseq].len, {}});
                }
            }
            if (move && canMove) cut[ref->bank].insert(cut[ref->bank].end(), mine.begin(), mine.end());
        }
        if (count == 0) return message(there ? "Already in " + toName : std::string("Nothing to put in ") + toName);
        std::string err;
        for (int m = 0; m < 2 && err.empty(); ++m) {
            if (whole[m].empty()) continue;
            Value r = Value::object(), to = Value::object();
            r.set("op", Value::string(m ? "move" : "copy"));
            r.set("keys", Value::strings(whole[m]));
            to.set("pack", Value::string(slug));
            if (!section.empty()) to.set("section", Value::string(section));
            r.set("to", std::move(to));
            const Value a = library.now(std::move(r));
            if (const Value* e = a.get("error")) err = field(*e, "message");
        }
        if (err.empty() && !append.empty() && !lib.splice(k, {{SIZE_MAX, 0, append}}, err) && err.empty()) err = "the bank could not be written";
        if (err.empty())
            for (auto c = cut.rbegin(); c != cut.rend() && err.empty(); ++c) {   // the last bank first: one left empty goes, and the rest keep their places
                std::sort(c->second.begin(), c->second.end(), [](const Library::Splice& x, const Library::Splice& y) { return x.at < y.at; });
                lib.splice(c->first, c->second, err);
            }
        lib.rescan();
        writeLists();
        if (!err.empty()) return message("Not all of it went to " + toName + ": " + err);
        const std::string them = count == 1 ? what : std::to_string(count) + " patches";
        message((move && readOnly.empty() ? "Moved " : "Copied ") + them + " to " + toName +
                (move && !readOnly.empty() ? " (" + readOnly + " is read only, so nothing left it)" : ""));
    }

    // Patches dropped on the Filters column or the right column's keys (live.browse.drop, Hollow's "drop": "<target>\t
    // <copy|move>\t<count>\t<rows>"): Starred stars them, a colour marks them, Junk junks them, a tag of the user's tags
    // them, and New Tag... keeps them for its dialog.
    void dropRows(const std::string& d) {
        using synp::json::Value;
        std::vector<std::string> f;
        for (size_t a = 0; a <= d.size();) {
            const size_t b = std::min(d.find('\t', a), d.size());
            f.push_back(d.substr(a, b - a));
            a = b + 1;
        }
        if (f.size() < 4) return;
        std::vector<std::string> keys;
        std::string name;
        for (size_t a = 0; a < f[3].size();) {
            const size_t b = std::min(f[3].find(',', a), f[3].size());
            if (const int n = std::atoi(f[3].c_str() + a); n >= 1 && n <= (int)rows[0].size()) {
                keys.push_back(rows[0][(size_t)n - 1].key);
                if (const Item* it = itemOf(rows[0][(size_t)n - 1].target)) name = "\"" + trimmed(it->name) + "\"";
            }
            a = b + 1;
        }
        if (keys.empty()) return;
        const std::string what = keys.size() == 1 ? name : std::to_string(keys.size()) + " patches";
        const std::string& to = f[0];
        if (to == "s:1") stateOp("star", keys, "on", Value::boolean(true)), message("Starred " + what);
        else if (to == "s:9") stateOp("junk", keys, "on", Value::boolean(true)), message("Junked " + what);
        else if (to.size() == 3 && to[0] == 's' && to[2] >= '2' && to[2] <= '8') {
            stateOp("mark", keys, "color", Value::number(to[2] - '1'));
            message("Marked " + what + " " + markLabel(to[2] - '1'));
        } else if (to == "t:") {
            tagWaiting = keys;
            st.setData("tag.new", "");
            st.setData("live.tag.what", what);
        } else if (to.rfind("t:", 0) == 0) {
            stateOp("tag", keys, "add", Value::strings({to.substr(2)}));
            message("Tagged " + what + " \"" + to.substr(2) + "\"");
        } else if (to.rfind("c:", 0) == 0) {
            recategorize(f[3], std::atoi(to.c_str() + 2) - 2);
        }
    }

    // Patches dropped on a Category row of the Filters column take that category (1 to 22, kCategories): the FS1R
    // category byte of each, written into its bank as Edit Attributes writes it, one write a bank (a pack file's through
    // synp's library). A category is the patch's own data, not the user's state, so unlike a colour it is never set on
    // a read-only bank's patch; nor on an Fseq, a DX voice or a DX performance, which have none. Under ctl, as browse().
    void recategorize(const std::string& picks, int cat) {
        if (cat < 1 || cat > 22) return;
        const Loaded was = loaded();
        struct Edit { std::vector<Library::Splice> e; std::vector<std::pair<std::string, std::string>> keys; bool loaded = false; };
        std::map<std::string, Edit> byBank;              // by the bank's path
        std::vector<std::string> lockedNames;            // the read-only banks met, in order
        std::map<std::string, int> locked;               // how many of their patches
        int none = 0, done = 0;
        std::string one;
        for (size_t a = 0; a < picks.size();) {
            const size_t b = std::min(picks.find(',', a), picks.size());
            const int n = std::atoi(picks.c_str() + a);
            a = b + 1;
            if (n < 1 || n > (int)rows[0].size()) continue;
            const Target t = rows[0][(size_t)n - 1].target;
            const Item* it = itemOf(t);
            if (!it) continue;
            if (t.kind >= 2 || !it->address || it->fromDx) { ++none; continue; }
            const Library::Ref* ref = refOf(t);
            if (!ref || lib.banks[(size_t)ref->bank].readonly()) {
                const std::string bank = ref ? lib.banks[(size_t)ref->bank].name : "Yamaha FS1R";
                if (!locked[bank]++) lockedNames.push_back(bank);
                continue;
            }
            ++done;
            one = "\"" + trimmed(it->name) + "\"";
            if (it->category == cat) continue;   // it has it already
            const Bank& bank = lib.banks[(size_t)ref->bank];
            Edit& e = byBank[bank.path];
            e.e.push_back({it->at, it->len, recategorized(*it, cat)});
            if (!bank.folder) e.keys.push_back({synp::hashKey(it->syx), synp::hashKey(e.e.back().bytes)});   // a .syx item is known by its bytes
            e.loaded = e.loaded || (t.kind == 0 && was.index == ref->index && was.path == bank.path);
        }
        const std::string name = kCategories[cat];
        if (done == 0) {
            if (lockedNames.size() == 1) return message(lockedNames[0] + "'s presets are read only: copy them to a bank of yours first");
            if (!lockedNames.empty()) return message("The presets dropped are read only: copy them to a bank of yours first");
            return message("An Fseq, a DX voice or a DX performance has no category");
        }
        bool loadedToo = false;
        for (auto& [path, e] : byBank) {
            if (e.e.empty()) continue;
            const int k = lib.bankOf(path);
            std::string err;
            if (k < 0 || !lib.splice(k, e.e, err)) return message(err.empty() ? "Cannot find the bank " + path : err);
            for (auto& [before, after] : e.keys) moveState(before, after);   // its stars and colours stay on it
            loadedToo = loadedToo || e.loaded;
        }
        if (loadedToo) {
            setPerf(nullptr, cat);   // the engine's copy follows its bank
            relocate(was, was.path);
        }
        writeLists();
        describeItem(itemSeen);
        infoDue = true;
        std::string skipped;
        for (auto& bank : lockedNames)
            skipped += (skipped.empty() ? "" : ", ") + std::to_string(locked[bank]) + " in " + bank + (locked[bank] == 1 ? " is" : " are") + " read only";
        if (none) skipped += (skipped.empty() ? "" : ", ") + std::to_string(none) + (none == 1 ? " has" : " have") + " no category";
        message((done == 1 ? one + " is" : std::to_string(done) + " patches are") + " now " + name + (skipped.empty() ? "" : " (" + skipped + ")"));
    }

    // Star, Junk, Not Junk, a colour or Analyse on several patches at once, a write each. Star stars them all unless
    // all have it, when it takes it from them all; the column's Junk the same.
    void pickedRequest(const std::string& r, const std::vector<std::string>& keys) {
        using synp::json::Value;
        const auto all = [&](auto has) { return std::all_of(keys.begin(), keys.end(), has); };
        const auto junked = [&](const std::string& k) {
            const Value* j = state.member(k, "junk");
            return j && j->type == Value::Bool && j->b;
        };
        if (r == "star") stateOp("star", keys, "on", Value::boolean(!all([&](const std::string& k) { return state.star(k); })));
        else if (r == "junk") stateOp("junk", keys, "on", Value::boolean(true));
        else if (r == "unjunk") stateOp("junk", keys, "on", Value::boolean(false));
        else if (r == "junk.toggle") stateOp("junk", keys, "on", Value::boolean(!all(junked)));
        else if (r.rfind("mark.", 0) == 0) stateOp("mark", keys, "color", Value::number(std::clamp(std::atoi(r.c_str() + 5), 0, 7)));
        else if (r == "analyse" || r == "analyse_again") {
            if (analysing) return stopAnalysis();
            std::vector<AnalyseTask> tasks;
            std::set<std::string> seen;
            for (const BrowseRow& row : rows[0])
                if (std::find(keys.begin(), keys.end(), row.key) != keys.end())
                    if (const Item* it = itemOf(row.target)) {
                        const Library::Ref* ref = refOf(row.target);
                        addAnalyseTask(tasks, seen, *it, ref ? &lib.banks[(size_t)ref->bank] : &factory, r == "analyse_again");
                    }
            return startAnalysis(std::move(tasks), std::to_string(keys.size()) + " patches", r == "analyse_again");
        }
        infoDue = true;
    }

    // The column's buttons: Star, Junk, Similar and a colour, on the patch it shows.
    // ---- the riff Play plays ----------------------------------------------------------------------------

    // The riff the patch playing is heard by (synp's format.md 3.6): its own first riff that reads, played once, else
    // its category's (kCategoryRiffs) in whole passes until it has lasted 5 s, at most 4, as Montage's preview clips
    // play one. live.info.riff names it for the Play button's tooltip. The library is asked for the patch's own (a
    // get with riffs, under the tag "riff", answered in riffTick); until it answers, and for a patch with none, the
    // category's stands. It is asked again whenever the column is made again, as it is when the library says it
    // changed or is ready (a patch file it had not taken in yet answers not-found). Under ctl.
    struct RiffChoice {
        std::string tip;
        std::vector<synp::RiffEvent> events;
        int64_t length = 0;
    } riffChoice;
    std::string riffKey;   // the patch it is chosen for, asked of the library

    void chooseRiff(const Item* it) {
        riffChoice = {};
        const std::string name = kCategoryRiffs[it && it->category >= 1 && it->category <= 22 ? it->category : 0];
        synp::Riff riff;
        std::string err;
        if (synp::readRiff(factoryBytes((name + ".mid").c_str()), riff, err) && riff.length > 0) {
            const int passes = std::min(4, std::max(1, (int)std::ceil(5e6 / (double)riff.length - 1e-9)));
            for (int k = 0; k < passes; ++k)
                for (synp::RiffEvent e : riff.events) {
                    e.us += k * riff.length;
                    riffChoice.events.push_back(e);
                }
            riffChoice.length = passes * riff.length;
        }
        riffChoice.tip = "Play category riff: " + riffLabel(name);
        st.setData("live.info.riff", riffChoice.tip);
        riffKey = it ? itemKey(*it) : std::string();
        askRiff();
    }

    void askRiff() {
        if (riffKey.empty() || !library.isOpen()) return;
        using synp::json::Value;
        Value r = Value::object();
        r.set("op", Value::string("get"));
        r.set("key", Value::string(riffKey));
        r.set("riffs", Value::boolean(true));
        library.ask("riff", std::move(r));   // only the newest is answered: a patch played since gives way
    }

    void takeRiff(const synp::json::Value& a) {
        using synp::json::Value;
        const Value* ok = okOf(a);
        const Value* list = ok ? ok->get("riffs") : nullptr;   // none from an answer that is an error: the category's stands
        for (size_t k = 0; list && list->type == Value::Array && k < list->items.size(); ++k) {
            const Value& one = list->items[k];
            const Value* evs = one.get("events");
            if (one.get("error") || !evs || evs->type != Value::Array) continue;   // a broken riff: the next
            RiffChoice own;
            for (auto& e : evs->items) {   // [us, status, data...]
                if (e.type != Value::Array || e.items.size() < 3 || e.items.size() > 4) continue;
                synp::RiffEvent m;
                m.us = (int64_t)e.items[0].n;
                m.size = (uint8_t)(e.items.size() - 1);
                for (size_t b = 1; b < e.items.size(); ++b) m.bytes[b - 1] = (uint8_t)e.items[b].n;
                if (m.bytes[0] >= 0x80 && m.bytes[0] < 0xF0) own.events.push_back(m);
            }
            if (own.events.empty()) continue;
            own.length = (int64_t)number(one, "length");
            std::string name = field(one, "name");
            if (name.empty()) name = std::filesystem::u8path(field(one, "file")).stem().u8string();
            own.tip = "Play riff: " + name;
            riffChoice = std::move(own);
            st.setData("live.info.riff", riffChoice.tip);
            return;
        }
    }

    void riffPlay() {   // under ctl
        if (riffChoice.events.empty()) return;
        RiffPlay* p = new RiffPlay{riffChoice.events, riffChoice.length, ++riffAsked};
        delete riffIn.exchange(p);   // one the audio thread had not taken yet gives way
        put(infoRiff, 1);
    }

    // A second press, a load, panic or a session: the audio thread lets go of the riff and what it holds. Under ctl.
    void riffOff() {
        delete riffIn.exchange(nullptr);
        riffStopped = riffAsked;
        riffStopWanted = true;
        put(infoRiff, 0);
    }

    bool riffPlaying() const { return riffAsked > std::max(riffStopped, riffEnded.load()); }

    // Under ctl, every tick: Play lit while the riff plays, the riffs played out freed, the library's answer taken
    void riffTick() {
        for (auto& d : riffDone) delete d.exchange(nullptr);
        if (const int on = riffPlaying() ? 1 : 0; get(infoRiff) != on) put(infoRiff, on);
        if (synp::json::Value a; library.take("riff", a)) takeRiff(a);
    }

    void infoRequest(const std::string& r) {
        using synp::json::Value;
        if (r == "riff") return riffPlaying() ? riffOff() : riffPlay();   // Play, and Space: the patch playing, picks or not
        if (picked.size() >= 2) return pickedRequest(r == "junk" ? "junk.toggle" : r, picked);
        if (infoKey.empty()) return;
        if (r == "star") stateOp("star", infoKey, "on", Value::boolean(!state.star(infoKey)));
        else if (r == "junk") stateOp("junk", infoKey, "on", Value::boolean(get(infoJunk) == 0));
        else if (r.rfind("mark.", 0) == 0) stateOp("mark", infoKey, "color", Value::number(std::clamp(std::atoi(r.c_str() + 5), 0, 7)));
        else if (r == "similar") {
            similarKey = infoKey;
            st.setData("live.browse.similar", infoName);
            put(browseSimilar, 1);
        }
        infoDue = true;
    }

    // A change to the user's state through the library, one op on one key, waited for: library-state.json holds it
    // when this returns, as it did when FSVR wrote the file itself, and the copy the old lists read follows it.
    void stateOp(const char* op, const std::string& key, const char* member, synp::json::Value v) {
        stateOp(op, std::vector<std::string>{key}, member, std::move(v));
    }
    // The same on several keys: one write, which one undo takes back.
    void stateOp(const char* op, const std::vector<std::string>& keys, const char* member, synp::json::Value v) {
        using synp::json::Value;
        if (keys.empty()) return;
        Value r = Value::object();
        r.set("op", Value::string(op));
        r.set("keys", Value::strings(keys));
        r.set(member, std::move(v));
        const Value a = library.now(std::move(r));
        if (const Value* e = a.get("error")) message("The library did not keep it: " + field(*e, "message"));
        readStateFile();
        infoDue = true;
    }

    // The user's rating of an item: through the library when it is open, which writes library-state.json, else here.
    void rateKey(const std::string& key, int stars) {
        state.setRating(key, stars);
        if (library.isOpen()) stateOp("rate", key, "rating", synp::json::Value::number(stars));
        else writeState();
    }

    // What an item's old key held, carried to its new one (Library::rekeyed): the library is told each member.
    void moveState(const std::string& from, const std::string& to) {
        using synp::json::Value;
        if (!state.move(from, to)) return;
        if (!library.isOpen()) return writeState();
        const Value* mark = state.member(to, "mark");
        const Value* junk = state.member(to, "junk");
        stateOp("star", to, "on", Value::boolean(state.star(to)));
        stateOp("rate", to, "rating", Value::number(state.rating(to)));
        stateOp("mark", to, "color", Value::number(mark && mark->type == Value::Number ? mark->n : 0));
        stateOp("junk", to, "on", Value::boolean(junk && junk->type == Value::Bool && junk->b));
        if (!state.tags(to).empty()) stateOp("tag", to, "add", Value::strings(state.tags(to)));
        stateOp("star", from, "on", Value::boolean(false));
        stateOp("rate", from, "rating", Value::number(0));
        stateOp("mark", from, "color", Value::number(0));
        stateOp("junk", from, "on", Value::boolean(false));
        if (!state.tags(to).empty()) stateOp("tag", from, "remove", Value::strings(state.tags(to)));
    }

    // A browser row's cell: "n<TAB>..." the row, then what to do with it.
    const BrowseRow* rowOf(const std::string& line) const {
        const int n = std::atoi(line.c_str());
        return n >= 1 && n <= (int)rows[0].size() ? &rows[0][(size_t)n - 1] : nullptr;
    }
    // Its menu: the list's index of the row, then its cells, n first.
    const BrowseRow* contextRowOf(const std::string& line) const {
        const size_t tab = line.find('\t');
        return tab == std::string::npos ? nullptr : rowOf(line.substr(tab + 1));
    }

    void browseRequest(const std::string& r) {
        using synp::json::Value;
        const BrowseRow* row = contextRowOf(st.data("browse.context"));
        if (r == "clear_filters") {   // the Filters column's Clear: every filter off
            put(browseShow, 0);
            put(browseCategory, 0);
            for (int k = 0; k < 9; ++k) put(browseFilter[k], 0);
            tagFilter.clear();
            return;
        }
        if (r.rfind("names.", 0) == 0) return markNamesRequest(r.substr(6));
        if (r == "similar_off") {
            similarKey.clear();
            st.setData("live.browse.similar", "");
            put(browseSimilar, 0);
            return;
        }
        if (r.rfind("info.", 0) == 0) {   // the right column's, on the patch playing
            infoRequest(r.substr(5));
            return;
        }
        if (r == "tag.edit" || r == "tag.add") {   // Add Tag...: its dialog opening, then its Add; on the patches dropped on
            // New Tag..., else the picks, else the row
            if (r == "tag.edit") tagWaiting.clear();
            std::vector<std::string> keys = !tagWaiting.empty() ? tagWaiting : picked;
            std::string what = std::to_string(keys.size()) + " patches";
            if (keys.size() < 2) {
                keys.clear();
                if (row) keys.push_back(row->key);
                const Item* it = row ? itemOf(row->target) : nullptr;
                what = it ? "\"" + trimmed(it->name) + "\"" : std::string("the patch");
            }
            if (r == "tag.edit") {
                st.setData("tag.new", "");
                st.setData("live.tag.what", what);
                return;
            }
            if (!tagWaiting.empty() && keys.size() < 2) keys = tagWaiting, what = "the patch";
            tagWaiting.clear();
            const std::string tag = tagName(st.data("tag.new"));
            if (tag.empty() || keys.empty()) return;
            stateOp("tag", keys, "add", Value::strings({tag}));
            message("Tagged " + what + " \"" + tag + "\"");
            return;
        }
        if (!row) return;
        const std::string key = row->key;
        const bool many = picked.size() >= 2 && std::find(picked.begin(), picked.end(), key) != picked.end();
        if (r.rfind("untag.", 0) == 0) {   // Remove "x": the k-th of the user's tags of the row, then of the other picks, each once
            std::vector<const BrowseRow*> them{row};
            if (many)
                for (const BrowseRow& b : rows[0])
                    if (b.key != key && std::find(picked.begin(), picked.end(), b.key) != picked.end()) them.push_back(&b);
            std::vector<std::string> tags;
            for (auto* b : them)
                for (auto& g : b->tags)
                    if (std::find(tags.begin(), tags.end(), g) == tags.end()) tags.push_back(g);
            const int k = std::atoi(r.c_str() + 6);
            if (k < 1 || k > (int)tags.size()) return;
            stateOp("tag", many ? picked : std::vector<std::string>{key}, "remove", Value::strings({tags[(size_t)k - 1]}));
            return;
        }
        if (many && r != "similar") return pickedRequest(r, picked);
        if (r == "analyse" || r == "analyse_again") {
            if (analysing) return stopAnalysis();
            std::vector<AnalyseTask> tasks;
            std::set<std::string> seen;
            const Item* it = itemOf(row->target);
            const Library::Ref* ref = refOf(row->target);
            if (it) addAnalyseTask(tasks, seen, *it, ref ? &lib.banks[(size_t)ref->bank] : &factory, r == "analyse_again");
            return startAnalysis(std::move(tasks), it ? "\"" + trimmed(it->name) + "\"" : std::string("the sound"), r == "analyse_again", "Analyse Again");
        }
        if (r == "star") stateOp("star", key, "on", Value::boolean(!row->star));
        else if (r == "junk") stateOp("junk", key, "on", Value::boolean(true));
        else if (r == "unjunk") stateOp("junk", key, "on", Value::boolean(false));
        else if (r.rfind("mark.", 0) == 0) stateOp("mark", key, "color", Value::number(std::atoi(r.c_str() + 5)));
        else if (r == "similar") {
            similarKey = key;
            const Item* it = itemOf(row->target);
            st.setData("live.browse.similar", it ? trimmed(it->name) : "");
            put(browseSimilar, 1);
        }
    }

    // Worker, under ctl: the browser's requests and the library's answers.
    void browse() {
        if (!library.isOpen()) return;
        using synp::json::Value;
        const bool changed = library.changed();
        if (changed) {
            infoDue = true;
            coverSources.clear();
            readmes.clear();
        }
        bool counts = changed;
        // A bank the user chose in the Banks column (a press or a key, which the list writes here; not a session, nor
        // the processor's own move): its first patch plays once its rows come, asked for again even for the same bank.
        if (const std::string c = st.data("live.bank.chosen"); c != chosenSeen) {
            chosenSeen = c;
            if (!c.empty()) {
                firstDue = true, firstAt = adopted, firstPicks = picks;
                firstInputs.clear();
                firstUntil = std::chrono::steady_clock::now() + std::chrono::seconds(5);
                askedText[0].clear();
                browseInputs.clear();
            }
        }
        std::string inputs = browseTab() + "\t" + st.data("live.browse.filter") + "\t" + similarKey;
        for (int i : {browseBank, browseAll, browseCategory, browseShow, browseQuick})
            inputs += "\t" + std::to_string(get(i));
        for (int i : browseFilter) inputs += "\t" + std::to_string(get(i));
        for (auto& g : tagFilter) inputs += "\t#" + g;
        if (firstDue && firstInputs.empty()) firstInputs = inputs;
        if (changed || inputs != browseInputs)
        for (int list = 0; list < 2; ++list) {
            if (list == 1 && get(browseQuick) == 0) continue;
            Value want = listRequest(list);
            const std::string text = synp::json::stringify(want, 0);
            if (!changed && text == askedText[list]) continue;
            askedText[list] = text;
            askedQuery[list] = want;
            library.ask(list ? "quick" : "full", std::move(want));
            if (list == 0) counts = true;
        }
        browseInputs = inputs;
        if (counts) askCounts();
        Value a;
        if (library.take("full", a) && okOf(a)) publishRows(0, *okOf(a));
        if (library.take("quick", a) && okOf(a)) publishRows(1, *okOf(a));
        if (library.take("tags", a) && okOf(a)) publishCounts(*okOf(a), true);
        if (library.take("facets", a) && okOf(a)) publishCounts(*okOf(a), false);
        for (int s = 0; s < 10; ++s)
            if (library.take("show." + std::to_string(s), a) && okOf(a)) showCount[s] = (int)number(*okOf(a), "total");
        if (library.take("step", a)) stepped(a);
        if (library.take("place", a)) placed(a);
        if (moved(browseRow) && get(browseRow) >= 1) pickRow(0, (int)get(browseRow));
        if (moved(quickRow) && get(quickRow) >= 1) pickRow(1, (int)get(quickRow));
        if (std::string s = take("live.browse.step"); !s.empty()) askStep(std::atoi(s.c_str()) < 0 ? -1 : 1, false);
        if (std::string click = st.data("live.browse.star.click"); !click.empty() && click != starSeen) {
            starSeen = click;
            if (const BrowseRow* row = rowOf(click)) stateOp("star", row->key, "on", Value::boolean(!row->star));
        }
        if (std::string d = st.data("live.browse.drop"); !d.empty() && d != dropSeen) {   // patches dragged onto a filter or a key
            dropSeen = d;
            dropRows(d);
        }
        if (std::string d = st.data("live.bank.drop"); !d.empty() && d != bankDropSeen) {   // and onto a bank
            bankDropSeen = d;
            dropOnBank(d);
        }
        if (std::string click = st.data("live.browse.filter.click"); !click.empty() && click != filterSeen) {
            filterSeen = click;
            filterClick(click.substr(0, click.find('\t')));
        }
        if (std::string p = st.data("browse.picked"); p != pickedSeen) {   // the list's picks (row numbers), as their keys
            pickedSeen = p;
            picked.clear();
            for (size_t a = 0; a < p.size();) {
                const size_t e = std::min(p.find('\n', a), p.size());
                if (const int n = std::atoi(p.c_str() + a); n >= 1 && n <= (int)rows[0].size()) picked.push_back(rows[0][(size_t)n - 1].key);
                a = e + 1;
            }
            infoDue = true;
        }
        if (std::string r = take("browse.request"); !r.empty()) browseRequest(r);
        publishFilters();
        const std::string now = playingKey(kindOfTab(browseTab()));
        if (now != browseSeen) {   // another patch plays: the lists light it, and the arrows say where it stands
            browseSeen = now;
            lightRows();
            askPlace();
        }
        const std::string info = browseTab() + "\t" + now + "\t" + std::to_string(get(browseBank)) + "\t" + std::to_string(get(browseAll));
        if (infoDue || info != infoSeen) {   // the right column follows the bank chosen and the patch playing
            infoSeen = info;
            infoDue = false;
            publishInfo();
        }
        if (!coverWaiting.empty()) {   // a cover on its way: shown once made, the card left when it cannot be
            if (const std::string png = covers->of(coverWaiting); !png.empty()) {
                st.setData("live.info.cover", png);
                coverWaiting.clear();
            } else if (covers->failed(coverWaiting)) {
                coverWaiting.clear();
            }
        }
    }

    void describeItem(const std::string& ctx) {   // under ctl
        std::vector<std::string> f;
        for (size_t a = 0; a <= ctx.size();) {
            size_t e = std::min(ctx.find('\t', a), ctx.size());
            f.push_back(ctx.substr(a, e - a));
            a = e + 1;
        }
        const std::string tab = browseTab(), code = f.size() > 1 ? f[1] : "";
        target = targetOf(tab == "voice" ? 1 : tab == "fseq" ? 2 : 0, code);
        const Item* it = itemOf(target);
        const char* kinds[3] = {"performance", "voice", "Fseq"};
        st.setData("item.name", it ? it->name : "");
        st.setData("item.what", std::string(kinds[target.kind]) + " \"" + (it ? it->name : "") + "\"");
        st.setData("item.new_name", it ? it->name : "");
        st.setData("item.max", it ? std::to_string(nameLength(*it)) + " characters at most" : "");
        const Library::Ref* ref = refOf(target);
        const bool readonly = !ref || lib.banks[(size_t)ref->bank].readonly();
        st.setData("item.bank", ref ? lib.banks[(size_t)ref->bank].name : "Yamaha FS1R");
        put(itemReadonly, readonly ? 1 : 0);
        put(itemKind, target.kind == 2 || (it && !it->address) ? 2 : target.kind);   // 2: no category (an Fseq, a DX voice)
        put(itemCategory, it && it->address ? std::clamp(it->category, 0, 22) : 0);
        // What its patch file says about it, for Edit Attributes: an item of a folder bank has more than a category.
        const Meta* meta = it && it->meta && ref && lib.banks[(size_t)ref->bank].folder ? it->meta.get() : nullptr;
        put(itemFile, meta ? 1 : 0);
        st.setData("item.tags", meta ? joinTags(meta->tags) : "");
        st.setData("item.author", meta ? joinTags(meta->creators) : "");
        st.setData("item.description", meta ? meta->description : "");
    }

    // The performance the engine holds, if it is a user one: its bank's file and place, to find it again
    // by after the library changes under it.
    struct Loaded { std::string path, name; int index = -1; };
    Loaded loaded() const {
        const int n = userPerf;
        if (get(perfBank) != 1 || !lib.perf(n)) return {};
        const Library::Ref& r = lib.perfs[(size_t)n - 1];
        return {lib.banks[(size_t)r.bank].path, lib.banks[(size_t)r.bank].perfs[(size_t)r.index].name, r.index};
    }
    void relocate(const Loaded& was, const std::string& path) {
        const int k = was.index < 0 ? -1 : lib.bankOf(path);
        if (k < 0) return;
        const Bank& b = lib.banks[(size_t)k];
        int best = -1;
        for (int i = 0; i < (int)b.perfs.size(); ++i)
            if (b.perfs[(size_t)i].name == was.name && (best < 0 || i == was.index)) best = i;
        if (best >= 0) putUser(perfUser, userPerf, lib.number(lib.perfs, k, best));
    }

    // Delete, Rename, Edit Attributes (OK), Copy Attributes and Paste Attributes on the row; the factory's
    // presets can be read and copied from, not changed.
    void itemRequest(const std::string& r) {
        std::lock_guard<std::mutex> g(ctl);
        const Item* it = itemOf(target);
        if (!it) return;
        const bool categorized = target.kind < 2 && it->address;
        if (r == "copy") {
            if (!categorized) { message("An Fseq or a DX voice has no attributes to copy"); return; }
            clip = it->category;
            message("Copied the attributes of \"" + it->name + "\"");
            return;
        }
        const Library::Ref* ref = refOf(target);
        if (!ref || lib.banks[(size_t)ref->bank].readonly()) { message("The " + (ref ? lib.banks[(size_t)ref->bank].name : "Yamaha FS1R") + " presets are read only"); return; }
        const Bank& b = lib.banks[(size_t)ref->bank];
        // Its bytes in the file are the whole DX performance bank, so there is no bulk of its own to change.
        // In a folder it is its voice's own file, which can go.
        if (it->fromDx && !(b.folder && r == "delete") && (r == "delete" || r == "rename" || r == "attributes" || r == "paste")) {
            message("\"" + it->name + "\" is a DX performance: edit it and Save to keep it as an FS1R performance");
            return;
        }
        const std::string path = b.path, old = it->name;
        const Loaded was = loaded();
        const bool isLoaded = target.kind == 0 && was.index == ref->index && was.path == path;
        std::vector<Library::Splice> e;
        std::string done, name;
        int cat = -1;
        if (r == "delete") {
            // A voice in a VMEM goes back to INIT VOICE, and its AMEM slot to a DX7 voice's, so the bank keeps 32
            // voices and its numbering, and the slot loads as a plain INIT VOICE.
            if (b.folder) {
                // In a folder a patch is its file, and goes whole. A voice or an Fseq in a performance's file is the performance's.
                const auto owner = std::find_if(b.perfs.begin(), b.perfs.end(), [&](const Item& perf) { return perf.file == it->file && !perf.ofVoice; });
                if (target.kind != 0 && owner != b.perfs.end()) {
                    message("\"" + old + "\" is part of the performance \"" + owner->name + "\": delete that, or edit it and Save");
                    return;
                }
                e = {{b.files[(size_t)it->file].at, b.files[(size_t)it->file].len, {}}};
            } else if (target.kind == 0) e = presetRanges(b, *it);
            else if (it->slot < 0) e = {{it->at, it->len, {}}};
            else {
                e = {{it->at, it->len, vmemBlanked(*it)}};
                if (it->amem) e.push_back({it->amemAt, it->amem->size(), amemBlanked(*it)});
            }
            done = "Deleted \"" + old + "\"";
        } else if (r == "rename") {
            name = trimmed(st.data("item.new_name")).substr(0, (size_t)nameLength(*it));
            if (name.empty() || name == old) return;
            e.push_back({it->at, it->len, renamed(*it, name)});
            done = "Renamed \"" + old + "\" to \"" + name + "\"";
        } else if (r == "attributes" || r == "paste") {
            cat = r == "paste" ? clip : (int)get(itemCategory);
            // An item in a patch file: its tags, author and description go into the file, beside the sysex.
            if (r == "attributes" && b.folder && it->meta) {
                Meta meta = *it->meta;
                meta.tags = splitTags(st.data("item.tags"));
                meta.creators = splitTags(st.data("item.author"));
                meta.description = trimmed(st.data("item.description"));
                const bool changed = meta.tags != it->meta->tags || meta.creators != it->meta->creators || meta.description != it->meta->description;
                std::string err;
                if (changed && !lib.setMeta(ref->bank, it->file, meta, err)) { message(err); return; }
                if (changed && (!categorized || cat == it->category)) {
                    writeLists();
                    describeItem(itemSeen);
                    message("\"" + old + "\": " + (meta.tags.empty() ? std::string("no tags") : "tags " + joinTags(meta.tags)));
                    return;
                }
                if (!categorized) return;
                it = itemOf(target);   // the library was read again
                ref = refOf(target);
                if (!it || !ref) return;
            }
            if (!categorized) { message("An Fseq or a DX voice has no attributes"); return; }
            if (cat < 0) { message("Copy the attributes of a preset first"); return; }
            e.push_back({it->at, it->len, recategorized(*it, cat)});
            done = "\"" + old + "\" is now " + kCategories[cat];
        } else {
            return;
        }
        std::string err;
        const std::vector<uint8_t> before = it->syx;
        const bool inFile = b.folder;
        if (!lib.splice(ref->bank, e, err)) { message(err); return; }
        // A .syx bank's item is known by its bytes, and keeps what the user said about it under its new ones. A patch
        // file's keeps its key.
        if (r != "delete" && !inFile) moveState(synp::hashKey(before), synp::hashKey(e.back().bytes));
        if (isLoaded && r != "delete") setPerf(name.empty() ? nullptr : &name, cat);   // the engine's copy follows its bank
        if (isLoaded && !name.empty()) st.setData("perf.user.name", name);
        relocate(was, path);
        writeLists();
        describeItem(itemSeen);
        message(done);
    }

    // The bank row: 0 the factory bank, then the library's banks in order.
    void describeBank(const std::string& ctx) {
        const size_t tab = ctx.find('\t');
        const int row = std::atoi(ctx.c_str());
        std::string name = tab == std::string::npos ? "" : ctx.substr(tab + 1);
        bankTarget = row - 1;
        if (bankTarget >= 0 && bankTarget < (int)lib.banks.size()) name = lib.banks[(size_t)bankTarget].name;   // the row shows it set in under its folders
        st.setData("bank.name", name);
        st.setData("bank.new_name", name);
        put(bankReadonly, row == 0 || (row <= (int)lib.banks.size() && lib.banks[(size_t)row - 1].readonly()) ? 1 : 0);
    }

    void bankRequest(const std::string& r) {
        std::lock_guard<std::mutex> g(ctl);
        const int k = bankTarget;
        if (r == "analyse" || r == "analyse_again") {   // any bank, read only or not: what cannot be written goes to the store
            if (analysing) return stopAnalysis();
            std::vector<AnalyseTask> tasks;
            std::set<std::string> seen;
            const bool again = r == "analyse_again";
            if (k < 0 || k >= (int)lib.banks.size()) {
                for (auto* list : {&factory.perfs, &factory.voices})
                    for (const Item& it : *list) addAnalyseTask(tasks, seen, it, &factory, again);
                return startAnalysis(std::move(tasks), "Yamaha FS1R", again);
            }
            for (const int j : lib.under(k)) {
                const Bank& b = lib.banks[(size_t)j];
                for (auto* list : {&b.perfs, &b.voices})
                    for (const Item& it : *list) addAnalyseTask(tasks, seen, it, &b, again);
            }
            return startAnalysis(std::move(tasks), lib.banks[(size_t)k].name, again);
        }
        if (r == "take_over") {   // Make It Mine: a third party's pack file the user's (library.md 3.4), so that FSVR writes into it
            if (k < 0 || k >= (int)lib.banks.size() || !lib.banks[(size_t)k].packed || lib.banks[(size_t)k].reason != "owner") return;
            const std::string name = lib.banks[(size_t)k].name, path = lib.banks[(size_t)k].path;
            const bool browsed = (int)get(browseBank) == k + 1;
            const Loaded was = loaded();
            std::string err;
            if (!lib.takeOver(k, err)) return message(err);
            // it moves among the user's banks, and its patches take the user's numbers: the one playing is followed
            if (const int now = lib.bankOf(path); browsed && now >= 0) put(browseBank, now + 1);
            relocate(was, was.path);
            writeLists();
            describeBank(bankSeen);
            return message(name + " is yours now: FSVR saves into it");
        }
        if (k < 0 || k >= (int)lib.banks.size() || lib.banks[(size_t)k].readonly()) {
            message("The " + (k < 0 || k >= (int)lib.banks.size() ? std::string("Yamaha FS1R") : lib.banks[(size_t)k].name) + " bank is read only");
            return;
        }
        const std::string old = lib.banks[(size_t)k].name, path = lib.banks[(size_t)k].path;
        const bool browsed = (int)get(browseBank) == k + 1;
        Loaded was = loaded();
        std::string err;
        if (r == "delete") {
            if (!lib.remove(k, err)) { message(err); return; }
            if (browsed) put(browseBank, 0);
            message("Deleted the bank \"" + old + "\" (kept in the library's Deleted folder)");
        } else if (r == "rename") {
            const std::string name = trimmed(st.data("bank.new_name"));
            if (name.empty() || name == old) return;
            std::string moved;
            if (!lib.rename(k, name, err, &moved)) { message(err); return; }
            const int now = lib.bankOf(moved);
            if (now >= 0) {
                if (browsed) put(browseBank, now + 1);
                if (was.path == path) was.path = lib.banks[(size_t)now].path;
            }
            message("Renamed the bank \"" + old + "\" to \"" + (now >= 0 ? lib.banks[(size_t)now].name : name) + "\"");
        } else if (r == "convert") {
            if (lib.banks[(size_t)k].folder) { message("\"" + old + "\" is a folder of patch files already"); return; }
            const int now = lib.convert(k, err);
            if (now < 0) { message(err); return; }
            if (browsed) put(browseBank, now + 1);
            if (was.path == path) was.path = lib.banks[(size_t)now].path;
            message("\"" + old + "\" is now " + std::to_string(lib.banks[(size_t)now].files.size()) + " patch files in the folder " + lib.banks[(size_t)now].path +
                    " (its .syx is in the library's Deleted folder)");
        } else {
            return;
        }
        relocate(was, was.path);
        writeLists();
        describeBank(bankSeen);
    }

    // ---- Analyse: how they sound, measured (src/analysis) --------------------------------------------------
    //
    // The bank menu's "Analyse N New Sounds" and the row menu's take the performances and voices of a bank (and the banks
    // under it) or of the rows with no analysis of this version, N counted in their rows (newSounds; left out at 0);
    // "Analyse All Again" takes them all. One thread plays each as the probe and measures it. The worker takes the
    // results as they come: a writable folder bank's .synp keeps its own as its meta.analysis, the rest go to
    // analysis.json by the h: key of their sysex, saved once the run ends (the adapter's version follows it, so the
    // library reads its files again then, and the Character filters count them). The status line says how far it is;
    // while it runs (analyse.on) the menus offer Stop Analysing in place of both.

    struct AnalyseTask {
        std::vector<fsvr::analysis::Dump> dumps;
        std::string key, file;   // file: the .synp its meta.analysis goes into, "" for the store
    };
    struct AnalyseResult {
        std::string key, file;
        fsvr::analysis::Character c;
    };
    std::shared_ptr<fsvr::analysis::Store> analysed;
    std::thread analyseThread;
    std::atomic<bool> analyseStop{false}, analyseEnded{false};
    std::mutex analyseLock;
    std::vector<AnalyseResult> analyseResults;   // under analyseLock: measured, not yet kept
    std::string analyseWhat;
    bool analysing = false;
    int analyseTotal = 0, analyseKept = 0, analyseSilent = 0, analyseTags[4] = {};

    // An item to analyse, once a sysex, unless again is false and it has this version's analysis already.
    // The h: key of an item's sysex, worked out once: the analysis store's key for it.
    static const std::string& hashOf(const Item& it) {
        if (it.hash.empty()) it.hash = synp::hashKey(it.syx);
        return it.hash;
    }

    // The patch file of a writable folder bank that is the item itself, which keeps its analysis in its meta; else empty.
    static std::string ownFile(const Item& it, const Bank* bank) {
        if (!bank || !bank->folder || bank->readonly() || bank->packed || it.entry != -1 || it.file < 0 || it.file >= (int)bank->files.size()) return {};
        const std::string& path = bank->files[(size_t)it.file].path;
        std::string ext = std::filesystem::u8path(path).extension().u8string();
        std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
        return ext == kPatchExt ? path : std::string();
    }

    // Whether it has an analysis of this version: its own file's, else the store's.
    bool analysedNow(const Item& it, const Bank* bank) const {
        const std::string file = ownFile(it, bank);
        const PatchFile* f = file.empty() ? nullptr : lib.fileRead(file).file;
        return f ? fsvr::analysis::current(f->file.meta.get("analysis")) : analysed && analysed->has(hashOf(it));
    }

    // The sounds of these banks Analyse would measure: the performances and voices with no analysis of this version,
    // each sysex once. The bank menu's "Analyse N New Sounds".
    int newSounds(const std::vector<const Bank*>& banks) const {
        std::set<std::string> seen;
        int n = 0;
        for (const Bank* b : banks)
            for (auto* list : {&b->perfs, &b->voices})
                for (const Item& it : *list)
                    if (fsvr::analysis::analysable(it) && seen.insert(hashOf(it)).second && !analysedNow(it, b)) ++n;
        return n;
    }

    void addAnalyseTask(std::vector<AnalyseTask>& out, std::set<std::string>& seen, const Item& it, const Bank* bank, bool again) {
        if (!fsvr::analysis::analysable(it)) return;   // an Fseq, a voice's own performance
        const std::string& key = hashOf(it);
        if (!seen.insert(key).second) return;
        if (!again && analysedNow(it, bank)) return;
        out.push_back({fsvr::analysis::dumpsOf(it, bank, factory), key, ownFile(it, bank)});
    }

    // again: every sound, measured or not; againItem, the menu item that does that, which the message names.
    void startAnalysis(std::vector<AnalyseTask> tasks, const std::string& what, bool again, const char* againItem = "Analyse All Again") {
        if (!analysed) return;
        if (analyseThread.joinable()) analyseThread.join();
        if (tasks.empty()) {
            message(again ? "Nothing in " + what + " to analyse: it holds no performance or voice"
                          : "Every sound in " + what + " is analysed already (" + againItem + " measures them again)");
            return;
        }
        analyseWhat = what;
        analyseTotal = (int)tasks.size();
        analyseKept = analyseSilent = 0;
        for (int& n : analyseTags) n = 0;
        analyseStop = false;
        analyseEnded = false;
        analysing = true;
        put(analyseOn, 1);
        st.setData("live.analyse.menu", "Stop Analysing");
        message("Analysing " + what + ": 0 of " + std::to_string(analyseTotal));
        analyseThread = std::thread([this, tasks = std::move(tasks)] {
            for (const AnalyseTask& t : tasks) {
                if (analyseStop) break;
                AnalyseResult r{t.key, t.file, fsvr::analysis::measure(fsvr::analysis::probe(t.dumps))};
                std::lock_guard<std::mutex> g(analyseLock);
                analyseResults.push_back(std::move(r));
            }
            analyseEnded = true;
        });
    }

    void stopAnalysis() {
        analyseStop = true;
        message("Stopping the analysis of " + analyseWhat);
    }

    // Worker: what the thread measured, kept; the status line; the end of a run.
    void analyseTick() {
        if (get(analyseOn) != (analysing ? 1 : 0)) put(analyseOn, analysing ? 1 : 0);   // a session may have brought it back on
        if (!analysing) return;
        const bool ended = analyseEnded;
        std::vector<AnalyseResult> got;
        {
            std::lock_guard<std::mutex> g(analyseLock);
            got.swap(analyseResults);
        }
        if (!got.empty()) {
            std::lock_guard<std::mutex> g(ctl);
            for (const AnalyseResult& r : got) {
                const synp::json::Value a = fsvr::analysis::toJson(r.c);
                std::string err;
                if (r.file.empty() || !lib.setAnalysis(r.file, a, err)) analysed->set(r.key, a);   // a file that would not take it: the store
                ++analyseKept;
                analyseSilent += r.c.silent;
                static const char* const kinds[4] = {"character:Bright", "character:Dark", "character:Fast", "character:Slow"};
                for (int k = 0; k < 4; ++k) analyseTags[k] += std::count(r.c.tags.begin(), r.c.tags.end(), kinds[k]) > 0;
            }
            if (!ended) message("Analysing " + analyseWhat + ": " + std::to_string(analyseKept) + " of " + std::to_string(analyseTotal));
        }
        if (!ended) return;
        analyseThread.join();
        analysing = false;
        put(analyseOn, 0);
        analysed->save();
        st.setData("live.analyse.menu", "");
        {   // the menus' counts of new sounds: the banks' and the rows' again
            std::lock_guard<std::mutex> g(ctl);
            writeLists();
            askedText[0].clear(), askedText[1].clear();
            browseInputs.clear();
        }
        std::string say = (analyseKept < analyseTotal ? "Stopped after analysing " + std::to_string(analyseKept) + " of " + std::to_string(analyseTotal) + " sounds of "
                                                      : "Analysed " + std::to_string(analyseKept) + (analyseKept == 1 ? " sound of " : " sounds of ")) +
                          analyseWhat + ": ";
        static const char* const names[4] = {"Bright", "Dark", "Fast", "Slow"};
        for (int k = 0; k < 4; ++k) say += (k ? ", " : "") + std::to_string(analyseTags[k]) + " " + names[k];
        if (analyseSilent) say += ", " + std::to_string(analyseSilent) + " silent";
        message(say);
        infoDue = true;
    }

    // Set Cover Image...: the picture chosen (PNG, JPEG or SVG) the cover of the pack the bank's row is, or is in.
    void setCover(const std::string& picture) {
        std::lock_guard<std::mutex> g(ctl);
        const int k = bankTarget;
        if (k < 0 || k >= (int)lib.banks.size() || lib.banks[(size_t)k].readonly()) {
            message("The " + (k < 0 || k >= (int)lib.banks.size() ? std::string("Yamaha FS1R") : lib.banks[(size_t)k].name) + " bank is read only");
            return;
        }
        const std::string name = lib.banks[(size_t)k].name;
        Loaded was = loaded();
        std::string err;
        if (!lib.setCover(k, picture, err)) { message(err); return; }
        coverSources.clear();
        infoDue = true;
        relocate(was, was.path);
        writeLists();
        describeBank(bankSeen);
        const auto file = std::filesystem::u8path(picture).filename().u8string();
        message("\"" + std::string(file.begin(), file.end()) + "\" is the cover of \"" + name + "\"");
    }

    void exportFseq(const std::string& path) {
        std::vector<uint8_t> dump, fseq;
        {
            std::lock_guard<std::mutex> g(ctl);
            dev.getState(dump);
        }
        Model m;
        m.parse(dump, &fseq);
        if (fseq.empty()) { message("No Fseq is loaded"); return; }
        if (!writeFile(path, bulk(0x60, 0, 0, fseq.data(), fseq.size()))) message("Cannot write " + path);
        else message("Saved " + std::filesystem::u8path(path).filename().u8string());
    }

    // Import Audio: the analysis runs here, off the lock; the Fseq it makes is a bank of its own in the
    // library, named after the file, and plays on the performance's Fseq part (part 1 if none has it).
    void importAudio(const std::string& path) {
        message("Analysing " + std::filesystem::u8path(path).filename().u8string() + "...");
        std::vector<float> mono;
        double rate = 0;
        std::string err;
        if (!decodeAudio(path, mono, rate, err)) { message(err); return; }
        const std::string stem = std::filesystem::u8path(path).stem().u8string();
        int frames = 0;
        const std::vector<uint8_t> data = audioToFseq(mono, rate, stem, frames);
        std::lock_guard<std::mutex> g(ctl);
        const int k = lib.add(stem, bulk(0x60, 0, 0, data.data(), data.size()), err);
        if (k < 0) { message(err); return; }
        writeLists();
        const int n = lib.number(lib.fseqs, k, 0);
        putUser(fseqUser, userFseq, n);
        choose(fseqBank, 0);
        if (get(fseqPart) == 0) choose(fseqPart, 1);
        loadUserFseq(n);
        message("Made \"" + lib.banks[(size_t)k].name + "\": " + std::to_string(frames) + " frames");
    }

    // ---- the monitor -------------------------------------------------------------------------------

    // Every part's eight voiced operators as the engine makes them, for the operator panel's display: text
    // data live.wave.p<part>.<op>, 128 points 0..1 with the centre line at 0.5, and live.harmonics.p<part>.<op>,
    // the level of its first 16 harmonics, -48..0 dB as 0..1, which is what tells the spectral forms apart (a
    // sine is one line, the formant a band around its frequency). Live data: never saved.
    void waves() {
        static constexpr int kPeriod = 480, kN = 2 * kPeriod;   // operatorWave's two periods at 100 Hz (48 kHz), every sample
        static const std::vector<std::pair<float, float>> turn = [] {   // cos and sin of 2 pi i / kN
            std::vector<std::pair<float, float>> t(kN);
            for (int i = 0; i < kN; ++i) t[(size_t)i] = {(float)std::cos(2 * 3.14159265358979323846 * i / kN), (float)std::sin(2 * 3.14159265358979323846 * i / kN)};
            return t;
        }();
        std::vector<float> y(kN);
        auto put = [](std::string& s, double v) {   // three decimals, written out so that a host's locale has no say
            const int k = (int)std::lround(std::clamp(v, 0.0, 1.0) * 1000);
            s += k >= 1000 ? "1 " : "0." + std::string(k < 100 ? "0" : "") + std::string(k < 10 ? "0" : "") + std::to_string(k) + " ";
        };
        uint8_t now[4][608];   // the waves follow the part's voice alone (Device::operatorWave), so an unchanged voice is drawn already
        {
            std::lock_guard<std::mutex> g(ctl);
            std::memcpy(now, model.voice, sizeof now);
        }
        for (int p = 0; p < 4; ++p) {
            if (waveDrawn[p] && std::memcmp(now[p], waveVoice[p], 608) == 0) continue;
            std::memcpy(waveVoice[p], now[p], 608);
            waveDrawn[p] = true;
            for (int o = 0; o < 8; ++o) {
                dev.operatorWave(p, o, y.data(), kN);
                std::string wave, harm;
                for (int i = 0; i < 128; ++i) {   // each point the largest sample of its share, as operatorWave draws a trace
                    float m = y[(size_t)i * kN / 128];
                    for (int k = i * kN / 128; k < (i + 1) * kN / 128; ++k)
                        if (std::fabs(y[(size_t)k]) > std::fabs(m)) m = y[(size_t)k];
                    put(wave, 0.5 + 0.45 * m);
                }
                double mag[16], top = 1e-9;
                for (int h = 0; h < 16; ++h) {   // harmonic h + 1 is bin 2 (h + 1) of the two periods
                    double re = 0, im = 0;
                    for (int i = 0; i < kN; ++i) {
                        const auto& t = turn[(size_t)(2 * (h + 1) * i % kN)];
                        re += y[(size_t)i] * t.first, im -= y[(size_t)i] * t.second;
                    }
                    top = std::max(top, mag[h] = std::hypot(re, im));
                }
                for (double m : mag) put(harm, m > top * 1e-3 ? (20 * std::log10(m / top) + 48) / 48 : 0);
                const std::string at = "p" + std::to_string(p + 1) + "." + std::to_string(o + 1);
                st.setData("live.wave." + at, wave);
                st.setData("live.harmonics." + at, harm);
            }
        }
    }

    // Every part's operators on its last note and its output since the last look, for the meters on the matrix,
    // the all-ops rows and the part buttons: text data live.oplevel.v|u.p<part>.<op> and live.partlevel.p<part>,
    // -48..0 dB as 0..1 in hundredths. Published when they change, so a silent instance repaints nothing.
    void levels() {
        float op[4][2][8], peak[4];
        dev.levels(op, peak);
        auto put = [&](int& shown, double db, const auto& key) {
            const int k = (int)std::lround(std::clamp((db + 48) / 48, 0.0, 1.0) * 100);
            if (k == shown) return;
            shown = k;
            st.setData(key(), k == 100 ? "1" : "0." + std::string(k < 10 ? "0" : "") + std::to_string(k));
        };
        for (int p = 0; p < 4; ++p) {
            const std::string at = "p" + std::to_string(p + 1);
            for (int o = 0; o < 16; ++o)
                put(levelShown[p][o], op[p][o / 8][o % 8], [&] { return std::string("live.oplevel.") + "vu"[o / 8] + "." + at + "." + std::to_string(o % 8 + 1); });
            put(levelShown[p][16], peak[p] > 1e-10f ? 20 * std::log10(peak[p]) : -200.0, [&] { return "live.partlevel." + at; });
        }
    }

    // The 32 harmonics of the last note played, their level in the output (-60..0 dB as 0..1), for the
    // monitor's harmonic display. Published when they change, so a silent instance repaints nothing.
    void harmonics() {
        static constexpr size_t N = 4096;
        static const std::vector<double> hann = [] {
            std::vector<double> w(N);
            for (size_t i = 0; i < N; ++i) w[i] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * (double)i / N);
            return w;
        }();
        float out[32] = {};
        const int note = lastNote;
        const size_t at = ringAt;
        auto x = [&](size_t i) { return ring[(at + ring.size() - N + i) % ring.size()]; };
        double peak = 0;
        for (size_t i = 0; note >= 0 && i < N; ++i) peak = std::max(peak, (double)std::fabs(x(i)));
        if (peak > 1e-6) {   // below it every harmonic reads 0 anyway
            const double f0 = 440.0 * std::pow(2.0, (note - 69) / 12.0);
            for (int h = 0; h < 32; ++h) {
                const double f = f0 * (h + 1);
                if (f >= hostRate / 2) break;
                const double w = 2 * std::cos(2 * 3.14159265358979323846 * f / hostRate);
                double s1 = 0, s2 = 0;
                for (size_t i = 0; i < N; ++i) {   // Goertzel under a Hann window
                    const double s = x(i) * hann[i] + w * s1 - s2;
                    s2 = s1;
                    s1 = s;
                }
                const double mag = std::sqrt(std::max(0.0, s1 * s1 + s2 * s2 - w * s1 * s2)) * 4 / N;
                out[h] = mag > 1e-6 ? (float)std::clamp((20 * std::log10(mag) + 60) / 60, 0.0, 1.0) : 0.0f;
            }
        }
        if (scopeDrawn && std::memcmp(out, scopeShown, sizeof out) == 0) return;
        std::memcpy(scopeShown, out, sizeof out);
        scopeDrawn = true;
        st.setScope(out, 32);
    }
};

} // namespace fsvr

namespace hollow {

const Info& pluginInfo() {
    static const Info info{"studio.musica.fsvr", "FSVR", "musica.studio", "https://github.com/musicastudio/FSVR", FSVR_VERSION,
                           "Yamaha FS1R", /*instrument*/ true, /*inputs*/ 0, /*outputs*/ 2, /*midiIn*/ true, /*midiOut*/ true};
    return info;
}

std::unique_ptr<Processor> createProcessor(State& state) { return std::make_unique<fsvr::Fsvr>(state); }

} // namespace hollow
