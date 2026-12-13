// check_plugin: the FSVR processor end to end, as a host drives it but without one: its State (the skin's
// params and text data), its worker and its audio, a block at a time. The factory banks, a sysex param
// round trip through a saved session, Import into the bank manager, a pick from a user bank, the
// morph square, Import Audio, program change, panic and the monitor, Save to Bank, .synp presets, the
// browser's right-click menus and the catalog. Exits non-zero on any failure.
//   build/<dir>/Release/check_plugin      (ctest runs it as "plugin")
#include <hollow/hollow.h>
#include "library_catalog.h"
#include "library_covers.h"
#include "analysis/store.h"
#include "patchfile.h"
#include "synp/json.h"
#include "synp/library.h"
#include "synp/synp.h"
#include "synp/zip.h"
#include <sqlite3.h>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>
#include <vector>
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb/stb_image.h"   // a cover's pixels, to see it drawn
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

using namespace hollow;
namespace fs = std::filesystem;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("check_plugin: FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++fails; } } while (0)

struct Rig {   // one instance, run a block at a time
    std::shared_ptr<Skin> skin = loadSkin();
    std::unique_ptr<State> st = std::make_unique<State>(skinParams(*skin));
    std::unique_ptr<Processor> proc;
    std::vector<float> l = std::vector<float>(512), r = std::vector<float>(512);
    float peak = 0;
    explicit Rig(bool standalone = false) {   // the format layer tells a standalone's processor so before it starts
        if (standalone) st->setData("live.standalone", "1");
        proc = createProcessor(*st);
        proc->prepare(48000, 512);
    }
    void run(int blocks = 1) {
        float* out[2] = {l.data(), r.data()};
        for (int b = 0; b < blocks; ++b) {
            std::fill(l.begin(), l.end(), 0.0f);
            std::fill(r.begin(), r.end(), 0.0f);
            proc->process(nullptr, out, 512);
            for (float v : l) peak = std::max(peak, std::fabs(v));
        }
    }
    template <class F> bool until(F done, int ms = 8000) {   // the worker acts about 30 times a second
        for (auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms); std::chrono::steady_clock::now() < end;) {
            run();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    int at(const char* id) const { return st->indexOf(id); }
    double get(const char* id) const { return at(id) >= 0 ? st->get((size_t)at(id)) : -1e9; }
    void set(const char* id, double v) { if (at(id) >= 0) st->set((size_t)at(id), v); }
    bool is(const char* id, double v) const { return std::fabs(get(id) - v) < 1e-6; }   // values are snapped to their steps
    void midi(std::initializer_list<uint8_t> b) { proc->midi(0, b.begin(), (int)b.size()); }
    std::string data(const char* key) const { return st->data(key); }
    int lines(const char* key) const { std::string d = st->data(key); return (int)std::count(d.begin(), d.end(), '\n'); }
};

// A PNG of w x h pixels, a gradient, as the covers' check makes one: stored by zlib, its checksums whole.
static std::vector<uint8_t> testPng(int w, int h) {
    std::vector<uint8_t> raw;
    for (int y = 0; y < h; ++y) {
        raw.push_back(0);
        for (int x = 0; x < w; ++x) raw.insert(raw.end(), {(uint8_t)(x * 255 / w), (uint8_t)(y * 255 / h), 128, 255});
    }
    auto be = [](std::vector<uint8_t>& v, uint32_t n) { v.insert(v.end(), {(uint8_t)(n >> 24), (uint8_t)(n >> 16), (uint8_t)(n >> 8), (uint8_t)n}); };
    std::vector<uint8_t> png = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
    auto chunk = [&](const char* type, const std::vector<uint8_t>& data) {
        be(png, (uint32_t)data.size());
        std::vector<uint8_t> body(type, type + 4);
        body.insert(body.end(), data.begin(), data.end());
        png.insert(png.end(), body.begin(), body.end());
        be(png, synp::zip::crc32(body));
    };
    std::vector<uint8_t> ihdr;
    be(ihdr, (uint32_t)w);
    be(ihdr, (uint32_t)h);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
    chunk("IHDR", ihdr);
    std::vector<uint8_t> z = {0x78, 0x01};
    const std::vector<uint8_t> d = synp::zip::deflate(raw);
    z.insert(z.end(), d.begin(), d.end());
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) a = (a + c) % 65521, b = (b + a) % 65521;
    be(z, b << 16 | a);
    chunk("IDAT", z);
    chunk("IEND", {});
    return png;
}

// A PNG file's size, from its header.
static bool pngSize(const std::string& path, int& w, int& h) {
    std::ifstream in(fs::u8path(path), std::ios::binary);
    uint8_t b[24] = {};
    if (!in.read((char*)b, 24) || b[1] != 'P' || b[12] != 'I') return false;
    w = b[16] << 24 | b[17] << 16 | b[18] << 8 | b[19];
    h = b[20] << 24 | b[21] << 16 | b[22] << 8 | b[23];
    return true;
}

static void writeBytes(const fs::path& p, const std::vector<uint8_t>& b) {
    std::ofstream f(p, std::ios::binary);
    f.write((const char*)b.data(), (std::streamsize)b.size());
}

static std::string base64(const std::vector<uint8_t>& d) {   // as an older .fsvr carries its sysex
    static const char* t = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string o;
    for (size_t i = 0; i < d.size(); i += 3) {
        const uint32_t v = (uint32_t)d[i] << 16 | (i + 1 < d.size() ? (uint32_t)d[i + 1] << 8 : 0) | (i + 2 < d.size() ? d[i + 2] : 0);
        o += t[v >> 18 & 63];
        o += t[v >> 12 & 63];
        o += i + 1 < d.size() ? t[v >> 6 & 63] : '=';
        o += i + 2 < d.size() ? t[v & 63] : '=';
    }
    return o;
}

// One native bulk at ah 00 al onto the end of an image shaped like an FS1R's dump.
static void addBulk(std::vector<uint8_t>& unit, int ah, int al, const std::vector<uint8_t>& d) {
    std::vector<uint8_t> m = {0xF0, 0x43, 0x00, 0x5E, (uint8_t)(d.size() >> 7), (uint8_t)(d.size() & 0x7F), (uint8_t)ah, 0x00, (uint8_t)al};
    m.insert(m.end(), d.begin(), d.end());
    int sum = 0;
    for (size_t i = 4; i < m.size(); ++i) sum += m[i];
    m.push_back((uint8_t)(-sum & 0x7F));
    m.push_back(0xF7);
    unit.insert(unit.end(), m.begin(), m.end());
}

// A riff as a Standard MIDI File, format 0 at 480 ticks a quarter note and 120 bpm: a C major chord on channel 1 held
// a second, the file two seconds long, as synp's riff.synp holds one.
static std::vector<uint8_t> chordRiff() {
    const std::vector<uint8_t> track = {0x00, 0xFF, 0x51, 0x03, 0x07, 0xA1, 0x20,            // 500,000 us a quarter note
                                        0x00, 0x90, 60, 90, 0x00, 64, 90, 0x00, 67, 90,      // on, the status running
                                        0x87, 0x40, 0x80, 60, 0, 0x00, 64, 0, 0x00, 67, 0,   // off 960 ticks later: a second
                                        0x87, 0x40, 0xFF, 0x2F, 0x00};                       // the end at two seconds
    std::vector<uint8_t> f = {'M', 'T', 'h', 'd', 0, 0, 0, 6, 0, 0, 0, 1, 0x01, 0xE0, 'M', 'T', 'r', 'k'};
    for (int s = 24; s >= 0; s -= 8) f.push_back((uint8_t)(track.size() >> s));
    f.insert(f.end(), track.begin(), track.end());
    return f;
}

// A performance's sysex named anew: the first 12 data bytes of its performance bulk, its checksum made again.
static void renamePerf(std::vector<uint8_t>& syx, const char* name) {
    for (size_t at = 0; at < syx.size();) {
        const size_t end = (size_t)(std::find(syx.begin() + (long)at, syx.end(), (uint8_t)0xF7) - syx.begin());
        if (end >= syx.size()) break;
        if (syx[at] == 0xF0 && end > at + 9 + 12 && (syx[at + 6] == 0x10 || syx[at + 6] == 0x11)) {
            for (size_t k = 0; k < 12; ++k) syx[at + 9 + k] = (uint8_t)(k < std::strlen(name) ? name[k] : ' ');
            int sum = 0;
            for (size_t i = at + 4; i + 1 < end; ++i) sum += syx[i];
            syx[end - 1] = (uint8_t)(-sum & 0x7F);
        }
        at = end + 1;
    }
}

// 1 + the line of a list whose tab-separated field is text, 0 if none.
// Field n (from 1) of line `line` (from 1) of a text data key; "" when it has none.
static std::string fieldOf(const Rig& a, const char* key, int line, int n) {
    const std::string d = a.data(key);
    size_t p = 0;
    for (int k = 1; k < line && p < d.size(); ++k) p = std::min(d.find('\n', p), d.size()) + 1;
    const std::string l = p < d.size() ? d.substr(p, std::min(d.find('\n', p), d.size()) - p) : std::string();
    size_t at = 0;
    for (int k = 1; k < n && at <= l.size(); ++k) at = std::min(l.find('\t', at), l.size()) + 1;
    return at <= l.size() ? l.substr(at, std::min(l.find('\t', at), l.size()) - at) : std::string();
}

static int rowOf(const Rig& a, const char* key, const std::string& text, int field = 0) {
    std::string d = a.data(key);
    int n = 1;
    for (size_t p = 0; p < d.size(); ++n) {
        const size_t e = std::min(d.find('\n', p), d.size());
        std::string line = d.substr(p, e - p);
        for (int k = 0; k < field; ++k) line = line.find('\t') == std::string::npos ? std::string() : line.substr(line.find('\t') + 1);
        if (line.substr(0, line.find('\t')) == text) return n;
        p = e + 1;
    }
    return 0;
}

// The fundamental of a held C4 in Hz: the left channel's last 4096 samples after a third of a second,
// from silence, by autocorrelation over 40 Hz to 1.2 kHz.
static double pitchOf(Rig& a) {
    a.set("gui.panic", 1);
    a.run(8);
    a.set("gui.panic", 0);
    a.run(20);
    a.midi({0x90, 60, 100});
    std::vector<float> x;
    for (int b = 0; b < 40; ++b) {
        a.run();
        if (b >= 32) x.insert(x.end(), a.l.begin(), a.l.end());
    }
    a.midi({0x80, 60, 0});
    a.run(4);
    int best = 40;
    double top = -1e30;
    for (int lag = 40; lag < 1200; ++lag) {
        double s = 0;
        for (size_t i = 0; i + (size_t)lag < x.size(); ++i) s += x[i] * x[i + (size_t)lag];
        if (s > top) { top = s; best = lag; }
    }
    return 48000.0 / best;
}

// A DX7 32-voice bank (VMEM): every voice an init voice (op 1 loud), named TEST01..TEST32.
static std::vector<uint8_t> dx7Bank() {
    std::vector<uint8_t> b = {0xF0, 0x43, 0x00, 0x09, 0x20, 0x00};
    for (int v = 0; v < 32; ++v) {
        uint8_t d[128] = {};
        for (int op = 0; op < 6; ++op) {
            uint8_t* p = d + op * 17;
            for (int k = 0; k < 4; ++k) { p[k] = 99; p[4 + k] = k < 3 ? 99 : 0; }
            p[14] = op == 5 ? 99 : 0;   // OP1 (stored last) carries the sound
            p[15] = 1 << 1;             // coarse 1
            p[12] = 7 << 3;             // detune centred
        }
        for (int k = 0; k < 4; ++k) { d[102 + k] = 99; d[106 + k] = 50; }
        d[117] = 24;
        char name[11];
        std::snprintf(name, sizeof name, "TEST%02d    ", v + 1);
        std::memcpy(d + 118, name, 10);
        b.insert(b.end(), d, d + 128);
    }
    int sum = 0;
    for (size_t i = 6; i < b.size(); ++i) sum += b[i];
    b.push_back((uint8_t)(-sum & 0x7F));
    b.push_back(0xF7);
    return b;
}

// A DX7II bank's supplements (AMEM): every slot the default (pitch bend range 2), but slot 2's amp mod sense on OP6.
static std::vector<uint8_t> dx7iiAmem() {
    std::vector<uint8_t> b = {0xF0, 0x43, 0x00, 0x06, 0x08, 0x60};
    for (int v = 0; v < 32; ++v) {
        uint8_t s[35] = {};
        s[5] = 2 << 2;
        if (v == 1) s[1] = 5;
        b.insert(b.end(), s, s + 35);
    }
    int sum = 0;
    for (size_t i = 6; i < b.size(); ++i) sum += b[i];
    b.push_back((uint8_t)(-sum & 0x7F));
    b.push_back(0xF7);
    return b;
}

// One second of a 150 Hz voice-like tone: harmonics shaped by formant bumps at 700 and 1200 Hz, then a
// noise burst, 16-bit mono WAV at 44.1 kHz.
static std::vector<uint8_t> vowelWav() {
    const int sr = 44100, n = sr;
    std::vector<int16_t> s((size_t)n);
    uint32_t noise = 1;
    for (int i = 0; i < n; ++i) {
        double t = (double)i / sr, v = 0;
        if (i < n * 3 / 4) {
            for (int h = 1; h * 150 < 5000; ++h) {
                const double f = h * 150.0;
                const double a = std::exp(-std::pow((f - 700) / 150, 2)) + 0.6 * std::exp(-std::pow((f - 1200) / 200, 2)) + 0.02;
                v += a * std::sin(2 * 3.14159265358979 * f * t);
            }
            v *= 0.25;
        } else {
            noise = noise * 1664525u + 1013904223u;
            v = ((noise >> 9) / double(1 << 23) - 1) * 0.3;
        }
        s[(size_t)i] = (int16_t)std::clamp(v * 32767, -32767.0, 32767.0);
    }
    std::vector<uint8_t> w;
    auto u32 = [&](uint32_t x) { for (int k = 0; k < 4; ++k) w.push_back((uint8_t)(x >> (8 * k))); };
    auto u16 = [&](uint16_t x) { w.push_back((uint8_t)x); w.push_back((uint8_t)(x >> 8)); };
    w.insert(w.end(), {'R', 'I', 'F', 'F'});
    u32(36 + (uint32_t)n * 2);
    w.insert(w.end(), {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '});
    u32(16); u16(1); u16(1); u32(sr); u32(sr * 2); u16(2); u16(16);
    w.insert(w.end(), {'d', 'a', 't', 'a'});
    u32((uint32_t)n * 2);
    const uint8_t* p = (const uint8_t*)s.data();
    w.insert(w.end(), p, p + n * 2);
    return w;
}

int main() {
    const fs::path tmp = fs::temp_directory_path() / ("fsvr_check_plugin_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));   // runs side by side
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "Library");
#ifdef _WIN32
    _putenv_s("FSVR_LIBRARY", (tmp / "Library").u8string().c_str());
    _putenv_s("FSVR_LIBRARY_FORMAT", "syx");   // a bank is one .syx here; the library of patch files has its own part below
#else
    setenv("FSVR_LIBRARY", (tmp / "Library").u8string().c_str(), 1);
    setenv("FSVR_LIBRARY_FORMAT", "syx", 1);
#endif

    Rig a;
    CHECK(a.st->size() > 3000, "the skin's params did not load (%zu)", a.st->size());
    CHECK(!a.data("library.dir").empty(), "no library.dir");
    CHECK(!a.data("fsvr.version").empty(), "no fsvr.version for the About box");
    // The CPU readout is busy time over audio time, steady while blocks alternate light and heavy: each block's
    // own ratio, as it was, swung between the two at the GUI's 30 Hz.
    for (int k = 0; k < 64; ++k) a.st->addLoad(k % 2 ? 0.75 / 64 : 0.25 / 64, 1.0 / 64);
    CHECK(a.st->load() == 0.5, "the CPU readout is %g over alternating 25 %% and 75 %% blocks, not 0.5", a.st->load());

    // A fresh instance plays what its LCD names: A001 "Zap !", B021 on part 1, a Sound FX.
    CHECK(a.until([&] { return a.is("part.bank.p1", 3) && a.is("part.program.p1", 21); }), "A001 did not load its part 1 voice B021 (bank %g, program %g)",
          a.get("part.bank.p1"), a.get("part.program.p1"));
    CHECK(a.is("perf.category", 16), "A001's category is %g, not Sound FX (16)", a.get("perf.category"));
    // the worker publishes the voice's name a moment after its bank and number, once the voice's params are in
    CHECK(a.until([&] { const std::string n = a.data("morph.p1.bl"); return !n.empty() && n != "InitEP"; }), "part 1's voice name is \"%s\"",
          a.data("morph.p1.bl").c_str());
    const std::string zapVoice = a.data("morph.p1.bl");

    // A note sounds, the monitor shows its harmonics, and panic silences it: B014 "Full Tines", a piano.
    a.set("perf.program", 141);
    CHECK(a.until([&] { return a.is("perf.category", 1); }), "B014 did not load");
    a.midi({0x90, 60, 100});
    a.run(20);
    CHECK(a.peak > 1e-4f, "the init voice made no sound (peak %g)", a.peak);
    CHECK(a.st->voices() >= 1, "no voice is playing");
    CHECK(a.until([&] { float v[64]; int n = a.st->scope(v, 64); return n == 32 && *std::max_element(v, v + n) > 0; }),
          "the monitor's harmonics never showed");
    // Part 1's operators and output light while it plays, and every level goes back to 0 once it is silenced.
    auto levels = [&] {
        std::vector<double> v;
        for (int p = 1; p <= 4; ++p) {
            const std::string at = "p" + std::to_string(p);
            for (const char* layer : {"v", "u"})
                for (int o = 1; o <= 8; ++o) v.push_back(std::atof(a.data(("live.oplevel." + std::string(layer) + "." + at + "." + std::to_string(o)).c_str()).c_str()));
            v.push_back(std::atof(a.data(("live.partlevel." + at).c_str()).c_str()));
        }
        return v;   // 17 a part: voiced, unvoiced, the part
    };
    CHECK(a.until([&] { auto v = levels(); return *std::max_element(v.begin(), v.begin() + 8) > 0 && v[16] > 0; }), "part 1's levels never showed");
    a.set("gui.panic", 1);
    CHECK(a.until([&] { return a.st->voices() == 0; }), "panic left %d notes", a.st->voices());
    a.set("gui.panic", 0);
    CHECK(a.until([&] { auto v = levels(); return *std::max_element(v.begin(), v.end()) == 0; }), "a level stayed lit after panic");
    CHECK(a.st->save().find("live.oplevel") == std::string::npos, "the levels were saved");

    // Another factory performance: A002 "Shaman" plays B095 on part 1, a Vocal.
    a.set("perf.program", 1);
    CHECK(a.until([&] { return a.is("part.bank.p1", 3) && a.is("part.program.p1", 95) && a.is("perf.category", 19); }),
          "A002 did not load (bank %g, program %g, category %g)", a.get("part.bank.p1"), a.get("part.program.p1"), a.get("perf.category"));
    CHECK(a.until([&] { return a.data("morph.p1.bl") != zapVoice; }), "part 1 still holds %s", zapVoice.c_str());

    // Program change: bank select Preset B (LSB 0x42) then program 6 is B006.
    a.midi({0xB0, 0, 0x3F});
    a.midi({0xB0, 32, 0x42});
    a.midi({0xC0, 5});
    CHECK(a.until([&] { return a.is("perf.program", 133) && a.is("perf.bank", 0); }), "program change reached performance %g", a.get("perf.program"));
    const std::string shaman = a.data("morph.p1.bl");
    CHECK(a.until([&] { return a.data("morph.p1.bl") != shaman; }), "B006 did not load its voices");

    // A param edit reaches the engine and comes back with the session, even saved and reopened at once
    // (saving() finishes what the worker has not reached yet).
    a.set("op.1.v.level.p1", 57);
    a.set("perf.volume", 101);
    a.run(4);
    a.proc->saving();
    const std::string named = a.data("part.voice.p4");
    a.st->setData("part.voice.p4", "");   // as a session saved before the names were published has it
    const std::string blob = a.st->save();
    a.st->setData("part.voice.p4", named);
    // A session that has just come back is not an edit: the format layer tells the host the instance is
    // modified whenever State says so, and a project would then read as changed the moment it opened.
    {
        const std::string whole = a.st->save();
        Rig c;
        c.st->load(whole);
        c.until([] { return false; }, 600);
        if (c.st->modified()) {   // name what moved: the lines of the session that are not as it came
            const std::string now = c.st->save();
            std::string moved;
            for (size_t p = 0; p < now.size();) {
                const size_t e = std::min(now.find('\n', p), now.size());
                const std::string line = now.substr(p, e - p);
                if (whole.find(line + "\n") == std::string::npos && moved.size() < 600) moved += "\n    " + line.substr(0, 160);
                p = e + 1;
            }
            CHECK(false, "the session came back modified:%s", moved.c_str());
        }
    }
    {
        Rig b;
        CHECK(b.until([&] { return b.data("part.voice.p4") == "off"; }), "a fresh instance's part 4 reads \"%s\"", b.data("part.voice.p4").c_str());
        b.st->load(blob);   // part 4 is off in both: the name it published already is the one the session wants
        CHECK(b.is("op.1.v.level.p1", 57) && b.is("perf.volume", 101), "the session's params did not come back (level %g, volume %g)",
              b.get("op.1.v.level.p1"), b.get("perf.volume"));
        b.proc->saving();
        CHECK(b.data("fsvr.engine") == a.data("fsvr.engine"), "the engine did not come back the same");
        CHECK(b.is("perf.program", 133), "the performance number did not come back");
        b.run(20);
        b.proc->saving();
        CHECK(b.data("fsvr.engine") == a.data("fsvr.engine"), "the engine changed after the session came back");
        CHECK(b.until([&] { return b.data("part.voice.p4") == "off"; }), "a session that saved part 4's voice name empty kept it \"%s\"",
              b.data("part.voice.p4").c_str());
    }

    // The built-in banks lead the list, read only, under the factory's: the Bonus Tool Pack's four sets and the Templates.
    const std::string builtins = "Yamaha FS1R (Bonus)\nTemplates\n";
    CHECK(a.data("bank.list") == builtins && a.data("save.bank.list").empty(), "an empty library lists \"%s\", and Save offers \"%s\"",
          a.data("bank.list").c_str(), a.data("save.bank.list").c_str());
    const int nb = 2, bonusVoices = a.lines("voice.user.list");
    CHECK(a.lines("perf.user.list") == 4 * 128 + 7 && bonusVoices == 4 * 128 + 7, "the built-in banks hold %d performances and %d voices",
          a.lines("perf.user.list"), bonusVoices);
    a.set("browse.bank", 1);
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 512; }), "the Bonus bank lists %d performances", a.lines("browse.perf.list"));
    {   // a WX5 performance plays its own set's Int voices, not Best of DX's voice of the same number
        const int wx = rowOf(a, "browse.perf.list", "Wx BadMoog", 1);
        a.set("browse.perf", wx);
        CHECK(wx && a.until([&] { return a.data("perf.user.name") == "Wx BadMoog" && a.data("morph.p1.bl") == "Syn Bass"; }),
              "Wx BadMoog loaded \"%s\" on part 1", a.data("morph.p1.bl").c_str());
        a.st->setData("bank.context", "1\tYamaha FS1R (Bonus)");
        a.run(4);   // the worker describes the row before the request names it
        a.st->setData("live.message", "");
        a.st->setData("bank.request", "delete");
        CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }) && a.data("bank.list") == builtins,
              "deleting the Bonus bank said \"%s\"", a.data("live.message").c_str());
        a.st->setData("item.context", "0\tU" + std::to_string(rowOf(a, "perf.user.list", "Wx BadMoog")) + "\tWx BadMoog");
        CHECK(a.until([&] { return a.data("item.name") == "Wx BadMoog" && a.is("item.readonly", 1) && a.data("item.bank") == "Yamaha FS1R (Bonus)"; }),
              "a Bonus preset did not describe itself read only");
    }
    a.set("browse.bank", 2);
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 7; }), "the Templates bank lists %d performances", a.lines("browse.perf.list"));
    a.set("browse.perf", 1);
    CHECK(a.until([&] { return a.data("perf.user.name") == "Init Patch"; }), "the Init Patch template did not load");
    {
        const double hz = pitchOf(a);
        CHECK(hz > 255 && hz < 270, "the Init Patch plays C4 at %.1f Hz", hz);
    }
    // Every template sounds but the two silences, and they are exactly 0.0, on every platform: an operator at output
    // level 0 played -95.6 dB before the chip's cut, and the notes before left the effect section on -1 DAC step.
    for (int row = 1; row <= 7; ++row) {
        static const char* const kNames[7] = {"Init Patch", "Silence", "Silence EG 0", "FM Pair", "Additive", "Formant", "Noise"};
        a.set("browse.perf", row);
        CHECK(a.until([&] { return a.data("perf.user.name") == kNames[row - 1]; }), "template %d did not load as \"%s\"", row, kNames[row - 1]);
        a.set("gui.panic", 1);
        a.run(40);
        a.set("gui.panic", 0);
        a.peak = 0;
        for (int note : {0, 60, 127})
            for (int vel : {1, 127}) {
                a.midi({0x90, (uint8_t)note, (uint8_t)vel});
                a.run(30);
                a.midi({0x80, (uint8_t)note, 0});
                a.run(10);
            }
        if (row == 2 || row == 3) CHECK(a.peak == 0, "the \"%s\" template sounds (peak %g)", kNames[row - 1], a.peak);
        else CHECK(a.peak > 1e-3f, "template \"%s\" is silent (peak %g)", a.data("perf.user.name").c_str(), a.peak);
    }
    a.set("perf.bank", 0);
    a.set("perf.program", 0);
    CHECK(a.until([&] { return a.is("perf.category", 16) && a.data("perf.user.name").empty(); }), "A001 did not load again after the templates");

    // Import SysEx: a DX7 bank becomes a bank of its own, named after the file, and its first voice loads.
    const fs::path syx = tmp / "Test Bank.syx";
    writeBytes(syx, dx7Bank());
    a.st->setData("patch.import", syx.u8string());
    CHECK(a.until([&] { return a.data("bank.list") == builtins + "Test Bank\n"; }), "the bank list is \"%s\"", a.data("bank.list").c_str());
    CHECK(a.lines("voice.user.list") == bonusVoices + 32, "%d user voices, not %d", a.lines("voice.user.list"), bonusVoices + 32);
    CHECK(a.is("browse.bank", nb + 1), "the browser is not on the new bank");
    CHECK(a.until([&] { return a.is("part.bank.p1", 1) && a.is("part.user.p1", 1) && a.data("morph.p1.bl") == "TEST01"; }),
          "the first voice did not load (bank %g, user %g, \"%s\")", a.get("part.bank.p1"), a.get("part.user.p1"), a.data("morph.p1.bl").c_str());
    a.st->setData("patch.import", syx.u8string());
    CHECK(a.until([&] { return a.data("bank.list") == builtins + "Test Bank\nTest Bank 2\n"; }), "a second import did not make \"Test Bank 2\"");
    CHECK(a.lines("voice.user.list") == bonusVoices + 64, "%d user voices, not %d", a.lines("voice.user.list"), bonusVoices + 64);
    CHECK(a.data("live.message").rfind("Imported", 0) == 0, "no import message (\"%s\")", a.data("live.message").c_str());
    CHECK(a.until([&] { return a.data("live.message").empty(); }), "the import message stayed up");

    // A pick from the browsed user bank: its third voice into part 2.
    a.set("browse.bank", nb + 1);
    CHECK(a.until([&] { return a.lines("browse.voice.list") == 32; }), "the browsed bank lists %d voices", a.lines("browse.voice.list"));
    a.set("browse.voice.p2", 3);
    CHECK(a.until([&] { return a.is("part.bank.p2", 1) && a.is("part.user.p2", 3) && a.data("morph.p2.bl") == "TEST03"; }), "the pick did not load TEST03");
    // A pick is the processor's own change, made where the host cannot see it, and still marks the instance
    // modified, so the host saves it with the project.
    a.proc->saving();
    a.st->save();
    a.set("browse.voice.p2", 4);
    CHECK(a.until([&] { return a.data("morph.p2.bl") == "TEST04"; }), "the pick did not load TEST04");
    CHECK(a.st->modified(), "a pick from the browser left the instance unmodified");

    // Rename and Delete on a voice of a 32-voice bank work on its slot: the file keeps its 4104 bytes, the name
    // goes into the slot with the checksum redone, and Delete leaves INIT VOICE there.
    {
        const std::string ui = a.st->ui();
        a.st->setUi("{\"vars\":{\"browse\":\"voice\"}}");
        auto onDisk = [&](int slot, const char* name) {
            std::ifstream f(tmp / "Library" / "Test Bank.syx", std::ios::binary);
            const std::vector<uint8_t> b((std::istreambuf_iterator<char>(f)), {});
            if (b.size() != 4104) return false;
            int sum = 0;
            for (size_t i = 6; i < 6 + 4096; ++i) sum += b[i];
            return b[6 + 4096] == (uint8_t)(-sum & 0x7F) && std::memcmp(b.data() + 6 + 128 * slot + 118, name, 10) == 0;
        };
        a.st->setData("item.context", "1\tU" + std::to_string(rowOf(a, "voice.user.list", "TEST03")) + "\tTEST03");
        CHECK(a.until([&] { return a.data("item.name") == "TEST03"; }), "the VMEM voice row did not describe itself (\"%s\")", a.data("item.name").c_str());
        a.st->setData("item.new_name", "Revoiced");
        a.st->setData("live.message", "");
        a.st->setData("item.request", "rename");
        CHECK(a.until([&] { return onDisk(2, "Revoiced  "); }), "Rename did not write the name into slot 3 of the VMEM (%s)", a.data("live.message").c_str());
        CHECK(a.until([&] { return rowOf(a, "voice.user.list", "Revoiced") == 3 && rowOf(a, "voice.user.list", "TEST01") == 1; }), "the renamed voice moved in the list");
        a.st->setData("item.context", "1\tU4\tTEST04");
        CHECK(a.until([&] { return a.data("item.name") == "TEST04"; }), "the fourth VMEM voice did not describe itself");
        a.st->setData("item.request", "delete");
        CHECK(a.until([&] { return onDisk(3, "INIT VOICE"); }), "Delete did not leave INIT VOICE in slot 4 of the VMEM (%s)", a.data("live.message").c_str());
        CHECK(a.until([&] { return rowOf(a, "voice.user.list", "INIT VOICE") == 4 && rowOf(a, "voice.user.list", "TEST05") == 5; }), "the bank lost its numbering");
        a.st->setUi(ui);
    }

    // Morph is off until it works: a voice picked with corner A chosen reaches every corner, and moving the
    // square changes nothing.
    // a.set("part.morph_edit.p1", 0);
    // a.run(2);
    // a.set("part.bank.p1", 1);
    // a.set("part.user.p1", 5);
    // CHECK(a.until([&] { return a.data("morph.p1.tl") == "TEST05" && a.data("morph.p1.bl") == "TEST01"; }), "corner A is \"%s\", C \"%s\"",
    //       a.data("morph.p1.tl").c_str(), a.data("morph.p1.bl").c_str());
    // a.proc->saving();
    // const std::string atC = a.data("fsvr.engine");
    // a.set("part.morph_y.p1", 100);   // the top left corner: A
    // a.run(4);
    // a.proc->saving();
    // CHECK(a.data("fsvr.engine") != atC, "moving the morph square did not change the voice");
    // a.st->setData("morph.request.p1", "normalize");
    // CHECK(a.until([&] { return a.data("morph.p1.bl") == "TEST05" && a.data("morph.p1.br") == "TEST05"; }), "Normalize did not copy corner A");
    a.set("part.morph_edit.p1", 0);
    a.run(2);
    a.set("part.bank.p1", 1);
    a.set("part.user.p1", 5);
    CHECK(a.until([&] { return a.data("morph.p1.tl") == "TEST05" && a.data("morph.p1.bl") == "TEST05"; }), "corner A is \"%s\", C \"%s\"",
          a.data("morph.p1.tl").c_str(), a.data("morph.p1.bl").c_str());
    a.proc->saving();
    const std::string still = a.data("fsvr.engine");
    a.set("part.morph_y.p1", 100);
    a.run(4);
    a.proc->saving();
    CHECK(a.data("fsvr.engine") == still, "moving the morph square changed the voice");

    // Import Audio: a vowel at 150 Hz becomes a user Fseq, loaded, its pitch the word for 150 Hz.
    const fs::path wav = tmp / "Vowel.wav";
    writeBytes(wav, vowelWav());
    const std::string shown = a.data("fseq.display");   // the list line comes before the load, the display after it
    a.st->setData("fseq.import_audio", wav.u8string());
    CHECK(a.until([&] { return a.lines("fseq.user.list") == 1 && a.data("fseq.display") != shown && !a.data("fseq.display").empty(); }, 20000),
          "Import Audio made no Fseq (%s)", a.data("live.message").c_str());
    CHECK(a.is("fseq.bank", 0) && a.is("fseq.user", 1), "the new Fseq is not selected");
    const std::string disp = a.data("fseq.display");
    const size_t p = disp.find("\"pitch\":\"");
    if (p != std::string::npos) {
        const int hi = std::stoi(disp.substr(p + 9 + 20, 2), nullptr, 16);   // frame 10, well inside the tone
        CHECK(std::abs(hi - 0x62) <= 1, "the pitch word's high byte is %02x, 150 Hz is 62", hi);
    }

    // The Fseq plays from a note on its part, and the page's playback line follows it.
    a.set("fseq.part", 1);
    a.set("fseq.play_mode", 1);   // Fseq, not Scratch
    a.run(2);
    a.midi({0x90, 60, 100});
    CHECK(a.until([&] { return a.get("fseq.position") > 5; }), "the Fseq playback position stayed at %g (speed %g, delay %g, part %g, mode %g, voices %d)", a.get("fseq.position"), a.get("fseq.speed"), a.get("fseq.delay"), a.get("fseq.part"), a.get("fseq.play_mode"), a.st->voices());
    a.midi({0x80, 60, 0});

    // On MIDI clock it stands while the host is stopped and runs on the clock the transport makes once it plays (#108).
    {
        const double speed = a.get("fseq.speed");
        a.set("fseq.speed", 0.2);   // MIDI 1/1, a frame a clock
        a.proc->transport = {true, false, 120, 0};
        a.run(2);
        a.midi({0x90, 60, 100});
        a.until([] { return false; }, 400);
        const double still = a.get("fseq.position");
        a.until([] { return false; }, 400);
        CHECK(a.get("fseq.position") == still, "an Fseq on MIDI clock ran from %g to %g with the host stopped", still, a.get("fseq.position"));
        a.proc->transport.playing = true;
        CHECK(a.until([&] { a.proc->transport.beats += 512 / 48000.0 * 2; return a.get("fseq.position") > still + 5; }),
              "an Fseq on MIDI clock stayed at %g while the host played (it stood at %g stopped)", a.get("fseq.position"), still);
        a.midi({0x80, 60, 0});
        a.proc->transport = {};
        a.set("fseq.speed", speed);
    }

    // Export writes a hardware-shaped dump.
    a.st->setData("sysex.export", (tmp / "out.syx").u8string());
    CHECK(a.until([&] { return fs::exists(tmp / "out.syx") && fs::file_size(tmp / "out.syx") > 3000; }), "Export SysEx wrote nothing");

    // Save to Bank, as the Save modal asks for it: an edit marks the performance edited, the modal opens
    // on its name, and the save makes a new bank holding it as a user performance.
    auto lineOf = [&](const char* key, const std::string& first) { return rowOf(a, key, first); };   // 1 + the line whose first field is first, 0 if none
    auto request = [&](const char* key, const std::string& v) { a.st->setData("live.message", ""); a.st->setData(key, v); };
    auto settle = [&] { a.until([] { return false; }, 400); };   // a right-click's row reaches the worker before its modal opens
    a.set("perf.program", 1);
    CHECK(a.until([&] { return a.is("perf.category", 19) && a.is("gui.edited", 0); }), "A002 did not load clean");
    a.set("perf.volume", 90);
    CHECK(a.until([&] { return a.is("gui.edited", 1); }), "an edit did not mark the performance edited");
    a.st->setData("save.open", "1");
    CHECK(a.until([&] { return a.data("save.name") == "Shaman"; }), "the Save modal opened on \"%s\"", a.data("save.name").c_str());
    a.set("save.bank", 0);
    a.st->setData("save.bank_name", "Saved");
    a.st->setData("save.name", "My Shaman");
    request("save.request", "1");
    CHECK(a.until([&] { return lineOf("bank.list", "Saved") && a.is("perf.bank", 1) && a.data("perf.user.name") == "My Shaman"; }),
          "Save to a new bank did not make \"Saved\" (%s)", a.data("live.message").c_str());
    CHECK(a.is("gui.edited", 0), "the saved performance still reads as edited");
    const int saved = lineOf("bank.list", "Saved");
    a.set("browse.bank", saved);
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 1; }), "the new bank lists %d performances", a.lines("browse.perf.list"));
    a.set("save.bank", rowOf(a, "save.bank.list", "Saved"));
    request("save.request", "1");   // the same name again replaces it
    CHECK(a.until([&] { return !a.data("live.message").empty(); }) && a.lines("browse.perf.list") == 1, "saving \"My Shaman\" again left %d performances (%s)",
          a.lines("browse.perf.list"), a.data("live.message").c_str());
    a.st->setData("save.name", "Second");
    request("save.request", "1");
    // The list shows it before the save is done: Save to Bank then selects what it saved, so wait for that too.
    CHECK(a.until([&] { return a.lines("browse.perf.list") == 2 && a.is("perf.bank", 1) && a.data("perf.user.name") == "Second"; }), "a second name did not add a performance (%s)",
          a.data("live.message").c_str());
    // Ctrl+S (save.quick) writes the loaded performance over itself in its own bank: the bank's file changes, the bank
    // still holds two, and what plays is the one saved. A factory preset cannot be written: Ctrl+S opens Save to Bank
    // on its name and says why.
    {
        auto bankBytes = [&] {   // the bank's file, or a folder's files one after another
            std::vector<uint8_t> all;
            auto add = [&](const fs::path& p) { std::ifstream in(p, std::ios::binary); all.insert(all.end(), std::istreambuf_iterator<char>(in), {}); };
            std::error_code ec;
            if (fs::exists(tmp / "Library" / "Saved.syx", ec)) add(tmp / "Library" / "Saved.syx");
            else {
                std::vector<fs::path> files;
                for (auto& e : fs::directory_iterator(tmp / "Library" / "Saved", ec)) files.push_back(e.path());
                std::sort(files.begin(), files.end());
                for (auto& p : files) add(p);
            }
            return all;
        };
        const auto was = bankBytes();
        const double user = a.get("perf.user");
        a.set("perf.volume", 95);
        CHECK(a.until([&] { return a.is("gui.edited", 1); }), "an edit of \"Second\" did not mark it edited");
        request("save.quick", "1");
        CHECK(a.until([&] { return a.data("live.message") == "Saved \"Second\" to Saved"; }), "Ctrl+S on \"Second\" said \"%s\"", a.data("live.message").c_str());
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 2 && a.is("perf.user", user) && a.data("perf.user.name") == "Second" && a.is("gui.edited", 0); }),
              "Ctrl+S left %d performances, U%g \"%s\" playing", a.lines("browse.perf.list"), a.get("perf.user"), a.data("perf.user.name").c_str());
        CHECK(bankBytes() != was && bankBytes().size() == was.size(), "Ctrl+S did not write \"Second\" over itself (%zu bytes, were %zu)", bankBytes().size(), was.size());
        a.set("perf.bank", 0);
        a.set("perf.program", 1);
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman"; }), "A002 did not load for Ctrl+S");
        a.st->setData("hollow.modal", "");
        a.st->setData("save.name", "");
        request("save.quick", "1");
        CHECK(a.until([&] { return a.data("hollow.modal") == "dialog_save" && a.data("save.name") == "Shaman"; }) &&
                  a.data("live.message") == "\"Shaman\" is a factory preset, read only: save it to a bank of yours",
              "Ctrl+S on a factory preset opened \"%s\" on \"%s\", saying \"%s\"", a.data("hollow.modal").c_str(), a.data("save.name").c_str(), a.data("live.message").c_str());
        CHECK(a.data("bank.list").find("Saved") != std::string::npos && a.data("save.bank.tip").rfind("Banks FSVR cannot write are not listed: Yamaha FS1R, ", 0) == 0 &&
                  a.data("save.bank.tip").find(" (the factory's)") != std::string::npos,
              "the Save modal's tip is \"%s\"", a.data("save.bank.tip").c_str());
        a.st->setData("hollow.modal", "");
    }

    // A saved preset loads back as it was saved: its performance, its four voices and its Fseq, byte for
    // byte but the name, after another performance in between.
    auto unb64 = [](const std::string& s) {
        static const std::string k = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        std::vector<uint8_t> o;
        uint32_t v = 0;
        int bits = 0;
        for (char c : s) {
            size_t p = k.find(c);
            if (p == std::string::npos) continue;
            v = v << 6 | (uint32_t)p;
            if ((bits += 6) >= 8) o.push_back((uint8_t)(v >> (bits -= 8)));
        }
        return o;
    };
    auto bulks = [](const std::vector<uint8_t>& d) {   // address high and data of each bulk but the system's
        std::vector<std::pair<int, std::vector<uint8_t>>> out;
        for (size_t i = 0; i + 11 < d.size();) {
            size_t j = i + 1;
            while (j < d.size() && d[j] != 0xF7) ++j;
            if (d[i + 6] != 0x00) out.push_back({d[i + 6], std::vector<uint8_t>(d.begin() + (long)i + 9, d.begin() + (long)j - 1)});
            i = j + 1;
        }
        return out;
    };
    auto engine = [&] { a.run(4); a.proc->saving(); return bulks(unb64(a.data("fsvr.engine"))); };
    auto saveAs = [&](int bank, const std::string& name) {
        a.st->setData("save.name", "");
        a.st->setData("save.open", "1");
        CHECK(a.until([&] { return a.data("save.name") == a.data("perf.name"); }), "the Save modal did not open on \"%s\"", a.data("perf.name").c_str());
        a.set("save.bank", bank);
        a.st->setData("save.name", name);
        request("save.request", "1");
        CHECK(a.until([&] { return a.data("perf.user.name") == name && a.is("gui.edited", 0); }), "\"%s\" did not save (%s)", name.c_str(), a.data("live.message").c_str());
    };
    auto sound = [&] {   // a note's RMS in dB over three seconds, long enough to average out the free-running effect LFOs
        a.set("gui.panic", 1);
        a.run(8);
        a.set("gui.panic", 0);
        a.run(40);
        a.midi({0x90, 60, 100});
        double sum = 0;
        int n = 0;
        for (int b = 0; b < 288; ++b) {
            a.run();
            for (float v : a.l) { sum += (double)v * v; ++n; }
        }
        a.midi({0x80, 60, 0});
        return 10 * std::log10(sum / n + 1e-20);
    };
    auto same = [&](const char* what, const std::vector<std::pair<int, std::vector<uint8_t>>>& was, std::vector<std::pair<int, std::vector<uint8_t>>> now) {
        CHECK(was.size() == now.size(), "%s: %zu bulks, then %zu", what, was.size(), now.size());
        for (size_t k = 0; k < std::min(was.size(), now.size()); ++k) {
            if (now[k].first == 0x10 && now[k].second.size() >= 12 && was[k].second.size() >= 12)   // but the name
                std::copy(was[k].second.begin(), was[k].second.begin() + 12, now[k].second.begin());
            size_t diff = 0, first = 0;
            for (size_t b = 0; b < std::min(was[k].second.size(), now[k].second.size()); ++b)
                if (was[k].second[b] != now[k].second[b] && !diff++) first = b;
            CHECK(was[k].first == now[k].first && !diff, "%s: bulk %02x has %zu bytes changed, the first at %zu (%d, was %d)", what, was[k].first, diff, first,
                  diff ? now[k].second[first] : 0, diff ? was[k].second[first] : 0);
        }
    };
    auto sameAfterReload = [&](const char* what, double loud, const std::vector<std::pair<int, std::vector<uint8_t>>>& edited) {
        const double afterSave = sound();
        CHECK(std::fabs(afterSave - loud) < 1.0, "%s: saving changed the sound, %.1f dB from %.1f", what, afterSave, loud);
        const auto was = engine();
        same((std::string(what) + ", saving").c_str(), edited, was);
        const int n = (int)a.get("perf.user");
        const std::string name = a.data("perf.user.name");
        a.set("perf.bank", 0);
        a.set("perf.program", 1);
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman"; }), "%s: A002 did not load in between", what);
        a.set("perf.user", n);
        a.set("perf.bank", 1);
        CHECK(a.until([&] { return a.data("perf.name") == name; }), "%s: it did not load back (\"%s\")", what, a.data("perf.name").c_str());
        const auto now = engine();
        const double again = sound();
        CHECK(std::fabs(again - loud) < 1.0, "%s: a note is %.1f dB after the reload, %.1f dB when saved", what, again, loud);
        CHECK(was.size() == now.size(), "%s: %zu bulks saved, %zu loaded", what, was.size(), now.size());
        for (size_t k = 0; k < std::min(was.size(), now.size()); ++k) {
            size_t diff = 0, first = 0;
            for (size_t b = 0; b < std::min(was[k].second.size(), now[k].second.size()); ++b)
                if (was[k].second[b] != now[k].second[b] && !diff++) first = b;
            CHECK(was[k].first == now[k].first && !diff, "%s: bulk %02x came back with %zu bytes changed, the first at %zu (%d, was %d)", what, was[k].first, diff, first,
                  diff ? now[k].second[first] : 0, diff ? was[k].second[first] : 0);
        }
    };

    // A performance whose file holds its own Fseq: as it loads, the Fseq page selects that Fseq by its U number, the
    // file's own, not the number the page had (Vocal Snippets' words are each such a file, and the page lit U1).
    {
        a.set("fseq.bank", 0);
        a.set("fseq.user", 1);   // the vowel Import Audio made
        a.set("fseq.part", 1);
        a.run(4);
        a.st->setData("save.name", "");
        a.st->setData("save.open", "1");
        CHECK(a.until([&] { return !a.data("save.name").empty(); }), "the Save modal did not open for \"Own Fseq\"");
        a.set("save.bank", 0);
        a.st->setData("save.bank_name", "Own");
        a.st->setData("save.name", "Own Fseq");
        request("save.request", "1");
        CHECK(a.until([&] { return lineOf("bank.list", "Own") && a.data("perf.user.name") == "Own Fseq"; }), "Save made no bank \"Own\" (%s)", a.data("live.message").c_str());
        a.set("browse.bank", lineOf("bank.list", "Own"));
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 1 && a.lines("browse.fseq.list") == 1; }), "\"Own Fseq\"'s file lists %d Fseqs", a.lines("browse.fseq.list"));
        const int own = std::atoi(a.data("browse.fseq.list").c_str() + 1);   // "U<n>\t..."
        a.set("perf.bank", 0);
        a.set("perf.program", 1);
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman"; }), "A002 did not load before \"Own Fseq\"");
        a.set("fseq.bank", 0);
        a.set("fseq.user", own == 1 ? 2 : 1);
        a.run(4);
        a.set("browse.perf", 1);
        CHECK(a.until([&] { return a.data("perf.user.name") == "Own Fseq"; }), "\"Own Fseq\" did not load back (\"%s\")", a.data("perf.name").c_str());
        CHECK(own > 0 && a.is("fseq.bank", 0) && a.is("fseq.user", own), "the Fseq page shows Fseq bank %g U%g, where \"Own Fseq\" plays its own, U%d", a.get("fseq.bank"),
              a.get("fseq.user"), own);
        std::error_code gone;   // the bank a folder, or a .syx where the library writes no patch files
        fs::remove_all(tmp / "Library" / "Own", gone);
        fs::remove(tmp / "Library" / "Own.syx", gone);
        a.set("browse.bank", 0);
        CHECK(a.until([&] { return !lineOf("bank.list", "Own"); }, 4000), "the bank \"Own\" stayed");
    }

    // A factory performance, edited in a voice and in the performance, saved into a user bank.
    a.set("perf.bank", 0);
    a.set("perf.program", 12);   // A013 Dirt Vocoder
    CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load (\"%s\")", a.data("perf.name").c_str());
    a.set("op.1.v.level.p1", 42);
    a.set("perf.volume", 77);
    a.set("part.note_shift.p2", 30);
    a.run(4);
    const double edited = sound();
    const auto editedBytes = engine();
    saveAs(rowOf(a, "save.bank.list", "Saved"), "Round Trip");
    CHECK(a.until([&] { return a.is("browse.bank", saved) && a.get("browse.perf") == lineOf("browse.perf.list", "U" + std::to_string((int)a.get("perf.user"))); }),
          "the saved preset's row is not the lit one (row %g)", a.get("browse.perf"));
    sameAfterReload("a saved factory performance", edited, editedBytes);

    // A bank shaped like a whole FS1R's dump: a performance at 11 00 05 whose parts play the bank's own internal voices (Int, 51 00 nn), loaded, edited and saved back over itself.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 12);
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load again");
        const auto parts = engine();
        std::vector<uint8_t> unit;
        for (auto& b : parts) {
            if (b.first != 0x10) continue;
            std::vector<uint8_t> d = b.second;
            std::memcpy(d.data(), "Int Perf    ", 12);
            for (int p = 0; p < 4; ++p) { d[192 + 52 * p + 1] = 1; d[192 + 52 * p + 2] = (uint8_t)(10 + p); }
            addBulk(unit, 0x11, 5, d);
        }
        for (auto& b : parts)
            if (b.first >= 0x40 && b.first <= 0x43) addBulk(unit, 0x51, 10 + b.first - 0x40, b.second);
        const fs::path unitSyx = tmp / "Unit.syx";
        writeBytes(unitSyx, unit);
        a.st->setData("patch.import", unitSyx.u8string());
        CHECK(a.until([&] { return a.data("perf.name") == "Int Perf" && a.data("perf.user.name") == "Int Perf"; }), "the unit bank's performance did not load (\"%s\")",
              a.data("perf.name").c_str());
        const auto loaded = engine();
        for (size_t k = 0; k < loaded.size() && k < parts.size(); ++k)
            if (loaded[k].first >= 0x40 && loaded[k].first <= 0x43)
                CHECK(loaded[k].second == parts[k].second, "part %d did not load the bank's Int voice", loaded[k].first - 0x40 + 1);
        auto voiceName = [&](int n) {   // line n of the user voice list, its name
            std::string d = a.data("voice.user.list");
            size_t p = 0;
            for (int k = 1; k < n && p < d.size(); ++k) p = d.find('\n', p) + 1;
            return p >= d.size() ? std::string() : d.substr(p, d.find('\t', p) - p);
        };
        CHECK(a.is("part.bank.p1", 1) && voiceName((int)a.get("part.user.p1")) == a.data("morph.p1.bl"), "part 1 plays \"%s\" but shows U%g, \"%s\"",
              a.data("morph.p1.bl").c_str(), a.get("part.user.p1"), voiceName((int)a.get("part.user.p1")).c_str());
        a.set("op.2.v.level.p1", 11);
        a.set("perf.volume", 66);
        a.run(4);
        const double intEdited = sound();
        const auto intBytes = engine();
        saveAs(rowOf(a, "save.bank.list", "Unit"), "Int Perf");
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 1; }), "saving over \"Int Perf\" left %d performances in its bank", a.lines("browse.perf.list"));
        sameAfterReload("a unit bank's performance saved over itself", intEdited, intBytes);

        // Another bank opens on All: a category left from the factory bank never hides a bank's presets.
        a.set("browse.bank", 0);
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 0; }), "the factory bank did not open");   // the worker has seen the change
        a.set("browse.category", 7);   // Guitar
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.is("browse.category", 0) && a.lines("browse.perf.list") == 1; }), "the bank opened on category %g with %d rows",
              a.get("browse.category"), a.lines("browse.perf.list"));
        // ... and with the browser's filter box empty, for the same reason: text typed for one bank never hides another's.
        a.set("browse.bank", 0);
        CHECK(a.until([&] { return a.lines("browse.perf.list") == 0; }), "the factory bank did not open again");
        a.st->setData("live.browse.filter", "zap");
        a.set("browse.bank", lineOf("bank.list", "Unit"));
        CHECK(a.until([&] { return a.data("live.browse.filter").empty() && a.lines("browse.perf.list") == 1; }), "the bank opened with \"%s\" in the filter box",
              a.data("live.browse.filter").c_str());
    }

    // Export Preset writes a .synp, a patch file; importing it loads it and opens the Save modal on its name.
    const fs::path preset = tmp / "Int Perf.synp";
    request("fsvr.export", preset.u8string());
    CHECK(a.until([&] { std::ifstream f(preset, std::ios::binary); const std::vector<uint8_t> x((std::istreambuf_iterator<char>(f)), {});
                        fsvr::PatchFile p;
                        return fsvr::readPatchFile(x, p) && p.kind == "performance" && p.name == "Int Perf" && bulks(p.syx).size() >= 5; }), "Export Preset wrote no .synp");
    // Its sysex is split by what each file holds, the performance and each part's voice, as its payload list names
    // them, and deflated; exported again as it is, the file is not written again.
    {
        auto bytesOf = [](const fs::path& p) { std::ifstream f(p, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {}); };
        const std::vector<uint8_t> first = bytesOf(preset);
        fsvr::PatchFile p;
        std::string files;
        if (fsvr::readPatchFile(first, p))
            if (const synp::json::Value* list = p.file.meta.get("payload"))
                for (auto& pl : list->items) files += (files.empty() ? "" : ",") + pl.get("file")->str() + (pl.get("holds") ? "=" + pl.get("holds")->stringList()[0] : "");
        const size_t stored = synp::writeStored(fsvr::patchOf(p)).size();
        CHECK(files.rfind("data/performance.syx=performance,data/voice-1.syx=voice,", 0) == 0 && !p.file.entry("patch.syx") && first.size() < stored,
              "the exported .synp holds %s, %zu bytes (stored %zu)", files.c_str(), first.size(), stored);
        const auto when = fs::last_write_time(preset);
        a.st->setData("live.message", "");
        request("fsvr.export", preset.u8string());
        CHECK(a.until([&] { return a.data("live.message").rfind("Exported", 0) == 0; }), "the second Export Preset said \"%s\"", a.data("live.message").c_str());
        CHECK(bytesOf(preset) == first && fs::last_write_time(preset) == when, "Export Preset of the same patch wrote its file again");
    }
    a.st->setData("hollow.modal", "");
    request("patch.import", preset.u8string());
    CHECK(a.until([&] { return a.data("hollow.modal") == "dialog_save" && a.data("save.name") == "Int Perf"; }), "one .synp did not open the Save modal (%s)",
          a.data("live.message").c_str());
    a.st->setData("hollow.modal", "");

    // The one Import takes anything, picked or dropped: several .synp, a mix, a folder walked through its
    // subfolders. Each becomes one bank named after its folder, its first performance plays, and no Save opens.
    // A file nothing can be read in is named on the status line with the reason.
    {
        auto file = [&](const fs::path& p, const std::vector<uint8_t>& b) { fs::create_directories(p.parent_path(), ec); writeBytes(p, b); };
        std::vector<uint8_t> presetBytes;
        { std::ifstream f(preset, std::ios::binary); presetBytes.assign(std::istreambuf_iterator<char>(f), {}); }
        const std::string junkText = "Not a patch, just words.\n";
        const std::vector<uint8_t> junk(junkText.begin(), junkText.end());
        auto imported = [&](const char* bank, int perfs, int voices) {
            a.set("browse.category", 0);
            return a.until([&] { return lineOf("bank.list", bank) > 0 && a.is("browse.bank", lineOf("bank.list", bank)) && a.lines("browse.perf.list") == perfs &&
                                        a.lines("browse.voice.list") == voices && a.data("perf.user.name") == "Int Perf"; });
        };

        file(tmp / "Presets" / "One.synp", presetBytes);
        file(tmp / "Presets" / "Two.synp", presetBytes);
        request("patch.import", (tmp / "Presets" / "One.synp").u8string() + "\n" + (tmp / "Presets" / "Two.synp").u8string());
        CHECK(imported("Presets", 2, 8), "two .synp made no bank \"Presets\" of 2 performances (%d, %s)", a.lines("browse.perf.list"), a.data("live.message").c_str());
        CHECK(a.data("hollow.modal").empty(), "two .synp opened %s", a.data("hollow.modal").c_str());

        file(tmp / "Mixed" / "One.synp", presetBytes);
        file(tmp / "Mixed" / "Bank.syx", dx7Bank());
        file(tmp / "Mixed" / "Junk.txt", junk);
        request("patch.import", (tmp / "Mixed" / "One.synp").u8string() + "\n" + (tmp / "Mixed" / "Bank.syx").u8string() + "\n" + (tmp / "Mixed" / "Junk.txt").u8string());
        CHECK(imported("Mixed", 1, 36), "a .synp, a .syx and a .txt made no bank \"Mixed\" (%d voices, %s)", a.lines("browse.voice.list"), a.data("live.message").c_str());
        CHECK(a.data("live.message").find("nothing FSVR can read in Junk.txt (not a patch file FSVR knows)") != std::string::npos, "the mixed import said \"%s\"",
              a.data("live.message").c_str());
        CHECK(a.data("hollow.modal").empty(), "a mixed import opened %s", a.data("hollow.modal").c_str());

        file(tmp / "Deep" / "a" / "One.synp", presetBytes);
        file(tmp / "Deep" / "a" / "b" / "Bank", dx7Bank());   // no extension
        file(tmp / "Deep" / "Junk.txt", junk);
        file(tmp / "Deep" / "Junk2.txt", junk);
        request("patch.import", (tmp / "Deep").u8string());
        CHECK(imported("Deep", 1, 36), "a folder made no bank \"Deep\" (%d voices, %s)", a.lines("browse.voice.list"), a.data("live.message").c_str());
        CHECK(a.data("live.message").find("nothing FSVR can read in 2 files") != std::string::npos, "the folder's import said \"%s\"", a.data("live.message").c_str());

        // A file that reads as nothing is named even while another file's AMEM waits for a bank, and an AMEM
        // no bank followed is named at the end.
        file(tmp / "Waiting" / "A.syx", dx7iiAmem());
        file(tmp / "Waiting" / "B.txt", junk);
        request("patch.import", (tmp / "Waiting").u8string());
        CHECK(a.until([&] { const std::string m = a.data("live.message");
                            return m.find("FSVR can read in B.txt") != std::string::npos && m.find("A.syx: an AMEM with no voice bank after it") != std::string::npos; }),
              "an AMEM and a junk file said \"%s\"", a.data("live.message").c_str());

        // A DX7II dump of a bank and its performances: they import as FS1R performances, and the first plays its
        // two voices on parts 1 and 2, found by number in the bank (#122).
        {
            std::vector<uint8_t> pmem = {0xF0, 0x43, 0x00, 0x7E, (10 + 32 * 51) >> 7, (10 + 32 * 51) & 0x7F, 'L', 'M', ' ', ' ', '8', '9', '7', '3', 'P', 'M'};
            for (int k = 0; k < 32; ++k) {
                uint8_t r[51] = {};
                r[0] = k == 0 ? 1 : 0;   // dual, then singles
                r[1] = 1;                // voice A: TEST02
                r[2] = 2;                // voice B: TEST03
                r[13] = r[14] = 24;
                r[15] = 50;
                r[16] = 99;
                std::memcpy(r + 31, k == 0 ? "DX7II Dual          " : "DX7II Single        ", 20);
                pmem.insert(pmem.end(), r, r + 51);
            }
            int sum = 0;
            for (size_t i = 6; i < pmem.size(); ++i) sum += pmem[i];
            pmem.push_back((uint8_t)(-sum & 0x7F));
            pmem.push_back(0xF7);
            std::vector<uint8_t> dump = dx7iiAmem(), bank = dx7Bank();
            dump.insert(dump.end(), bank.begin(), bank.end());
            dump.insert(dump.end(), pmem.begin(), pmem.end());
            file(tmp / "DX7II" / "DX7II.syx", dump);
            request("patch.import", (tmp / "DX7II" / "DX7II.syx").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "DX7II") > 0 && a.lines("browse.perf.list") == 32 && a.data("perf.user.name") == "DX7II Dual" &&
                                       a.data("morph.p1.bl") == "TEST02" && a.data("morph.p2.bl") == "TEST03"; }),
                  "a DX7II PMEM did not load its first performance (%d performances, \"%s\", parts \"%s\" \"%s\", %s)", a.lines("browse.perf.list"),
                  a.data("perf.user.name").c_str(), a.data("morph.p1.bl").c_str(), a.data("morph.p2.bl").c_str(), a.data("live.message").c_str());

            const fs::path kept = tmp / "Library" / "DX7II.syx";
            auto onDisk = [&] { std::ifstream f(kept, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), {}); };
            auto uOf = [&](const char* list, const std::string& name) {   // the U number of a browsed row
                const int row = rowOf(a, list, name, 1);
                std::string d = a.data(list);
                size_t p = 0;
                for (int k = 1; k < row && p < d.size(); ++k) p = d.find('\n', p) + 1;
                return row ? d.substr(p, d.find('\t', p) - p) : std::string();
            };
            const std::vector<uint8_t> amem = dx7iiAmem();
            const size_t vmemAt = amem.size();

            // Delete on a voice of a bank with supplements takes its AMEM slot back to the default as well, so
            // the slot loads as a plain INIT VOICE.
            const std::string ui = a.st->ui();
            a.st->setUi("{\"vars\":{\"browse\":\"voice\"}}");
            a.st->setData("item.context", "1\t" + uOf("browse.voice.list", "TEST02") + "\tTEST02");
            CHECK(a.until([&] { return a.data("item.name") == "TEST02"; }), "the DX7II bank's voice row did not describe itself");
            request("item.request", "delete");
            CHECK(a.until([&] {
                      const std::vector<uint8_t> b = onDisk();
                      int sum = 0;
                      for (size_t i = 6; i < 6 + 1120 && i < b.size(); ++i) sum += b[i];
                      return b.size() == dump.size() && b[6 + 35 + 1] == 0 && b[6 + 35 + 5] == 8 && b[6 + 1120] == (uint8_t)(-sum & 0x7F) &&
                             std::memcmp(b.data() + vmemAt + 6 + 128 + 118, "INIT VOICE", 10) == 0;
                  }),
                  "deleting a voice left its AMEM slot (%s)", a.data("live.message").c_str());
            a.st->setUi(ui);

            // A performance built from the DX7II's PMEM is not a bulk of its own in the file: Delete, Rename and
            // Edit Attributes leave the file as it is and say so, and Save over it adds an FS1R performance.
            const std::vector<uint8_t> pmemKept = onDisk();
            a.st->setData("item.context", "0\t" + uOf("browse.perf.list", "DX7II Single") + "\tDX7II Single");
            CHECK(a.until([&] { return a.data("item.name") == "DX7II Single"; }), "the DX7II performance row did not describe itself");
            for (const char* r : {"delete", "rename", "attributes"}) {
                a.st->setData("item.new_name", "Other");
                a.set("item.category", 5);
                request("item.request", r);
                CHECK(a.until([&] { return a.data("live.message").find("a DX performance") != std::string::npos; }), "%s on a DX7II performance said \"%s\"", r,
                      a.data("live.message").c_str());
                CHECK(onDisk() == pmemKept, "%s on a DX7II performance changed its file", r);
            }
            saveAs(rowOf(a, "save.bank.list", "DX7II"), "DX7II Dual");
            CHECK(a.until([&] { return onDisk().size() > pmemKept.size(); }), "saving over a DX7II performance added nothing (%s)", a.data("live.message").c_str());
            const std::vector<uint8_t> saved = onDisk();
            CHECK(std::equal(pmemKept.begin(), pmemKept.end(), saved.begin()) && a.until([&] { return a.lines("browse.perf.list") == 33; }),
                  "saving over a DX7II performance did not leave the PMEM and add one (%zu bytes, were %zu; %d performances)", saved.size(), pmemKept.size(),
                  a.lines("browse.perf.list"));

            // A folder of DX files, the supplements, the bank and the performances apart, is kept as the files
            // were, one after the other, so the bank keeps its own bytes and each voice is there once.
            file(tmp / "DXSet" / "1 AMEM.syx", dx7iiAmem());
            file(tmp / "DXSet" / "2 VMEM.syx", dx7Bank());
            file(tmp / "DXSet" / "3 PMEM.syx", pmem);
            request("patch.import", (tmp / "DXSet").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "DXSet") > 0 && a.is("browse.bank", lineOf("bank.list", "DXSet")) && a.lines("browse.perf.list") == 32 &&
                                       a.lines("browse.voice.list") == 32; }),
                  "a folder of DX files made no bank of 32 performances and 32 voices (%d, %d, %s)", a.lines("browse.perf.list"), a.lines("browse.voice.list"),
                  a.data("live.message").c_str());
            std::vector<uint8_t> whole = dx7iiAmem(), vmem = dx7Bank();
            whole.insert(whole.end(), vmem.begin(), vmem.end());
            whole.insert(whole.end(), pmem.begin(), pmem.end());
            std::vector<uint8_t> setBytes;
            { std::ifstream f(tmp / "Library" / "DXSet.syx", std::ios::binary); setBytes.assign(std::istreambuf_iterator<char>(f), {}); }
            CHECK(setBytes == whole, "a folder of DX files was not kept as its files (%zu bytes, not %zu)", setBytes.size(), whole.size());

            // The performances bind whatever order the files come in: a folder whose PMEM sorts first, and a drag
            // that hands the PMEM first, are read and kept with the bank before it, as the TX802 factory set's
            // P.SYX and perf_1-64.syx must be.
            auto boundAndKept = [&](const char* bank) {
                a.set("browse.category", 0);
                const bool bound = a.until([&] { return lineOf("bank.list", bank) > 0 && a.is("browse.bank", lineOf("bank.list", bank)) &&
                                                        a.lines("browse.perf.list") == 32 && a.lines("browse.voice.list") == 32; });
                std::vector<uint8_t> b;
                { std::ifstream f(tmp / "Library" / (std::string(bank) + ".syx"), std::ios::binary); b.assign(std::istreambuf_iterator<char>(f), {}); }
                return bound && b == whole;
            };
            file(tmp / "DXFirst" / "0 PMEM.syx", pmem);
            file(tmp / "DXFirst" / "1 AMEM.syx", dx7iiAmem());
            file(tmp / "DXFirst" / "2 VMEM.syx", dx7Bank());
            request("patch.import", (tmp / "DXFirst").u8string());
            CHECK(boundAndKept("DXFirst"), "a folder whose PMEM sorts first lost its performances (%d, %d, %s)", a.lines("browse.perf.list"),
                  a.lines("browse.voice.list"), a.data("live.message").c_str());
            file(tmp / "DXDrag" / "A.syx", dx7iiAmem());
            file(tmp / "DXDrag" / "B.syx", dx7Bank());
            file(tmp / "DXDrag" / "P.syx", pmem);
            request("patch.import", (tmp / "DXDrag" / "P.syx").u8string() + "\n" + (tmp / "DXDrag" / "A.syx").u8string() + "\n" + (tmp / "DXDrag" / "B.syx").u8string());
            CHECK(boundAndKept("DXDrag"), "a drag handing the PMEM first lost its performances (%d, %d, %s)", a.lines("browse.perf.list"),
                  a.lines("browse.voice.list"), a.data("live.message").c_str());

            // A TX802 performance naming a ROM preset its files lack plays the library's presets, taken from a bank
            // that imported them with its performances, and those banks are kept first in the new bank.
            std::vector<uint8_t> tx = {0xF0, 0x43, 0x00, 0x7E};
            {
                uint8_t r[84] = {};
                r[8] = 0x82;                        // TG1 plays preset A03
                r[24] = 99;
                r[32] = 7 << 3 | 3;                 // no detune, both outputs
                for (int t = 0; t < 8; ++t) { r[t] = (uint8_t)(t << 5); r[48 + t] = 127; r[56 + t] = 24; }
                std::memcpy(r + 64, "TX Preset           ", 20);
                const char* hex = "0123456789ABCDEF";
                std::vector<uint8_t> frame = {'L', 'M', ' ', ' ', '8', '9', '5', '2', 'P', 'M'};
                for (uint8_t b : r) { frame.push_back((uint8_t)hex[b >> 4]); frame.push_back((uint8_t)hex[b & 15]); }
                int sum = 0;
                for (uint8_t b : frame) sum += b;
                tx.push_back(0x01);
                tx.push_back(0x28);
                tx.insert(tx.end(), frame.begin(), frame.end());
                tx.push_back((uint8_t)(-sum & 0x7F));
                tx.push_back(0xF7);
            }
            file(tmp / "TXPresets" / "A.syx", dx7Bank());
            file(tmp / "TXPresets" / "B.syx", dx7Bank());
            file(tmp / "TXPresets" / "P.syx", tx);
            request("patch.import", (tmp / "TXPresets").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "TXPresets") > 0 && a.lines("browse.perf.list") == 1; }), "the TX802 presets with a performance did not import (%s)",
                  a.data("live.message").c_str());
            const std::vector<uint8_t> select = {0xF0, 0x43, 0x10, 0x19, 0x4D, 0x00, 0xF7};
            std::vector<uint8_t> own = select, v = dx7Bank();
            own.insert(own.end(), v.begin(), v.end());
            file(tmp / "TXUnit" / "I.syx", own);
            file(tmp / "TXUnit" / "P.syx", tx);
            request("patch.import", (tmp / "TXUnit").u8string());
            a.set("browse.category", 0);
            CHECK(a.until([&] { return lineOf("bank.list", "TXUnit") > 0 && a.is("browse.bank", lineOf("bank.list", "TXUnit")) && a.lines("browse.perf.list") == 1 &&
                                       a.lines("browse.voice.list") == 96 && a.data("perf.user.name") == "TX Preset" && a.data("morph.p1.bl") == "TEST03"; }),
                  "a TX802 performance did not play the library's presets (%d performances, %d voices, %s)", a.lines("browse.perf.list"), a.lines("browse.voice.list"),
                  a.data("live.message").c_str());
            std::vector<uint8_t> unit, want = v;
            want.insert(want.end(), v.begin(), v.end());
            want.insert(want.end(), own.begin(), own.end());
            want.insert(want.end(), tx.begin(), tx.end());
            { std::ifstream f(tmp / "Library" / "TXUnit.syx", std::ios::binary); unit.assign(std::istreambuf_iterator<char>(f), {}); }
            CHECK(unit == want, "the library's presets were not kept before the TX802 set (%zu bytes, not %zu)", unit.size(), want.size());
        }

        for (int k = 0; k <= 2000; ++k) file(tmp / "Huge" / ("f" + std::to_string(k) + ".syx"), {});
        request("patch.import", (tmp / "Huge").u8string());
        CHECK(a.until([&] { return a.data("live.message").find("More than 2,000 files") != std::string::npos; }), "a folder of 2,001 files said \"%s\"",
              a.data("live.message").c_str());
        CHECK(lineOf("bank.list", "Huge") == 0, "a folder of 2,001 files was imported");

        file(tmp / "Junk.txt", junk);
        request("patch.import", (tmp / "Junk.txt").u8string());
        CHECK(a.until([&] { return a.data("live.message") == "Nothing FSVR can read in Junk.txt: not a patch file FSVR knows"; }), "an unreadable file said \"%s\"",
              a.data("live.message").c_str());
    }

    // The right-click menu on a user performance: Rename, Edit Attributes, Paste Attributes, Delete.
    const std::string second = "0\tU" + std::to_string(lineOf("perf.user.list", "Second")) + "\tSecond";
    a.st->setData("item.context", second);
    CHECK(a.until([&] { return a.data("item.name") == "Second" && a.is("item.readonly", 0); }), "the row did not describe itself (\"%s\")", a.data("item.name").c_str());
    a.st->setData("item.new_name", "Renamed");
    request("item.request", "rename");
    CHECK(a.until([&] { return lineOf("perf.user.list", "Renamed") > 0; }), "Rename did not rename (%s)", a.data("live.message").c_str());
    const std::string renamed = "0\tU" + std::to_string(lineOf("perf.user.list", "Renamed")) + "\tRenamed";
    a.st->setData("item.context", renamed);
    settle();
    a.set("item.category", 5);
    request("item.request", "attributes");
    CHECK(a.until([&] { return a.data("perf.user.list").find("Renamed\tBass") != std::string::npos; }), "Edit Attributes did not set Bass (%s)", a.data("live.message").c_str());
    a.st->setData("item.context", "0\tA001\tZap !");   // a factory row: read only, but its attributes copy
    CHECK(a.until([&] { return a.data("item.name") == "Zap !" && a.is("item.readonly", 1) && a.is("item.category", 16); }), "A001 did not describe itself read only");
    request("item.request", "delete");
    CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }), "deleting a factory preset said \"%s\"", a.data("live.message").c_str());
    request("item.request", "copy");
    CHECK(a.until([&] { return a.data("live.message").rfind("Copied", 0) == 0; }), "Copy Attributes said \"%s\"", a.data("live.message").c_str());
    a.st->setData("item.context", renamed);
    CHECK(a.until([&] { return a.data("item.name") == "Renamed"; }), "back on the user row");
    request("item.request", "paste");
    CHECK(a.until([&] { return a.data("perf.user.list").find("Renamed\tSound FX") != std::string::npos; }), "Paste Attributes did not paste Sound FX");
    request("item.request", "delete");
    CHECK(a.until([&] { return !lineOf("perf.user.list", "Renamed") && lineOf("perf.user.list", "My Shaman"); }), "Delete did not delete only \"Renamed\"");

    // The right-click menu on a bank: Rename Bank, then Delete Bank, which keeps its file in Deleted.
    a.st->setData("bank.context", std::to_string(lineOf("bank.list", "Saved")) + "\tSaved");
    settle();
    a.st->setData("bank.new_name", "Kept");
    request("bank.request", "rename");
    CHECK(a.until([&] { return lineOf("bank.list", "Kept") && !lineOf("bank.list", "Saved"); }), "Rename Bank did not rename (%s)", a.data("live.message").c_str());
    a.st->setData("bank.context", "0\tYamaha FS1R");
    settle();
    request("bank.request", "delete");
    CHECK(a.until([&] { return a.data("live.message").find("read only") != std::string::npos; }), "deleting the factory bank said \"%s\"", a.data("live.message").c_str());
    a.st->setData("bank.context", std::to_string(lineOf("bank.list", "Kept")) + "\tKept");
    settle();
    request("bank.request", "delete");
    CHECK(a.until([&] { return !lineOf("bank.list", "Kept"); }) && fs::exists(tmp / "Library" / "Deleted" / "Kept.syx"), "Delete Bank did not move \"Kept\" to Deleted");

    // A performance with no Fseq part, saved while the engine held an Fseq, plays at its own pitch when its copy is picked after a close and reopen. The preset carries that Fseq, and the engine's Fseq loader gives a performance without a part the first one, so the copy once played every part 1 note at the frame's pitch, its sequence running. The bank is shaped like an FS1R's dump again, from B014 "Full Tines" (a piano) in Fseq play mode with the Fseq pitch on part 1 alone, as the performance reported was; the Fseq the engine holds is the factory's 43 "ChuckRtm".
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 141);
        CHECK(a.until([&] { return a.data("perf.name") == "Full Tines" && a.is("gui.edited", 0); }), "B014 did not load (\"%s\")", a.data("perf.name").c_str());
        const std::string vowel = a.data("fseq.display");
        a.set("fseq.bank", 1);
        a.set("fseq.number", 42);
        CHECK(a.until([&] { return a.data("fseq.display") != vowel; }), "the factory Fseq did not load");
        std::vector<uint8_t> unit;
        for (auto& b : engine()) {
            if (b.first >= 0x40 && b.first <= 0x43) addBulk(unit, 0x51, 20 + b.first - 0x40, b.second);
            if (b.first != 0x10) continue;
            std::vector<uint8_t> d = b.second;
            std::memcpy(d.data(), "Tines Int   ", 12);
            d[0x15] = 0;   // Fseq part off
            d[0x21] = 2;   // Fseq play mode
            d[0x23] = 0;   // Fseq pitch
            for (int p = 0; p < 4; ++p) { d[192 + 52 * p + 1] = 1; d[192 + 52 * p + 2] = (uint8_t)(20 + p); d[192 + 52 * p + 4] = p ? 127 : 16; }   // part 1 alone, on the Perf channel
            addBulk(unit, 0x11, 7, d);
        }
        const fs::path unitSyx = tmp / "Unit Two.syx";
        writeBytes(unitSyx, unit);
        a.st->setData("patch.import", unitSyx.u8string());
        CHECK(a.until([&] { return a.data("perf.user.name") == "Tines Int" && a.is("gui.edited", 0); }), "Unit Two's performance did not load (\"%s\")", a.data("perf.name").c_str());
        CHECK(a.is("fseq.part", 0), "Tines Int loaded with Fseq part %g", a.get("fseq.part"));
        const double hz = pitchOf(a);
        CHECK(hz > 200 && hz < 330, "Tines Int plays C4 at %.1f Hz", hz);
        a.set("part.attack.p1", 63);
        a.run(4);
        saveAs(rowOf(a, "save.bank.list", "Unit Two"), "Tines Copy");
        a.proc->saving();
        const std::string session = a.st->save();
        Rig b;
        b.st->load(session);
        b.proc->saving();
        CHECK(b.data("fsvr.engine") == a.data("fsvr.engine"), "the engine did not come back with the session");
        b.set("browse.category", 0);
        b.set("browse.bank", rowOf(b, "bank.list", "Unit Two"));
        CHECK(b.until([&] { return b.lines("browse.perf.list") == 2; }), "the reopened instance lists %d performances in Unit Two", b.lines("browse.perf.list"));
        // The session came back with the saved row lit, so the original first: the copy is then a pick, not
        // the engine the session restored.
        b.set("browse.perf", rowOf(b, "browse.perf.list", "Tines Int", 1));
        CHECK(b.until([&] { return b.data("perf.user.name") == "Tines Int"; }), "the reopened instance did not load \"Tines Int\" (\"%s\")", b.data("perf.name").c_str());
        b.set("browse.perf", rowOf(b, "browse.perf.list", "Tines Copy", 1));
        CHECK(b.until([&] { return b.data("perf.user.name") == "Tines Copy" && b.is("part.attack.p1", 63); }), "the pick did not load \"Tines Copy\" (\"%s\")", b.data("perf.name").c_str());
        CHECK(b.is("fseq.part", 0), "Tines Copy came back with Fseq part %g", b.get("fseq.part"));
        const double back = pitchOf(b);
        CHECK(std::fabs(back - hz) < 0.02 * hz, "Tines Copy plays C4 at %.1f Hz after the reopen, %.1f Hz when saved", back, hz);
        const double step = b.get("fseq.position");   // the worker publishes the Fseq's step every tick
        b.midi({0x90, 60, 100});
        b.until([&] { return b.get("fseq.position") != step; }, 400);
        b.midi({0x80, 60, 0});
        CHECK(b.get("fseq.position") == step, "the Fseq ran on Tines Copy, which has no Fseq part (step %g, was %g)", b.get("fseq.position"), step);
    }

    // A performance bulk from the host with no voices behind it plays the voices its parts name, as the FS1R does from its memory: an editor sends A002's performance alone over A013.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 1);
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman"; }), "A002 did not load for the bulk");
        std::vector<uint8_t> shamanPerf;
        for (auto& b : engine())
            if (b.first == 0x10) shamanPerf = b.second;
        const std::string shamanVoice = a.data("morph.p1.bl");
        a.set("perf.program", 12);
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.data("morph.p1.bl") != shamanVoice; }), "A013 did not load before the bulk");
        std::vector<uint8_t> m;
        addBulk(m, 0x10, 0, shamanPerf);
        a.proc->midi(0, m.data(), (int)m.size());
        CHECK(a.until([&] { return a.data("perf.name") == "Shaman" && a.data("morph.p1.bl") == shamanVoice; }),
              "the host's performance bulk left part 1 on \"%s\", not \"%s\"", a.data("morph.p1.bl").c_str(), shamanVoice.c_str());
    }

    // The Parts page's lamp brings back the voice its part held, edits and all. It once reloaded the factory
    // voice the part's bank and number name, so an edited part came back as the stock voice.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 4);   // away first: the bulk above left the param on A013 and the engine on A002
        CHECK(a.until([&] { return a.data("perf.name") == "Snow Decay"; }), "A005 did not load before the lamp");
        a.set("perf.program", 12);   // A013 Dirt Vocoder, parts 1 and 2 on
        CHECK(a.until([&] { return a.data("perf.name") == "Dirt Vocoder" && a.is("gui.edited", 0); }), "A013 did not load for the lamp (\"%s\", edited %g)",
              a.data("perf.name").c_str(), a.get("gui.edited"));
        auto voiceOf = [&](int bulk) {
            for (auto& b : engine())
                if (b.first == bulk) return b.second;
            return std::vector<uint8_t>();
        };
        const auto stock = voiceOf(0x40);
        a.set("op.1.v.level.p1", 42);
        std::vector<uint8_t> held;   // the voice with the edit in it, once the engine has it, however busy the machine
        CHECK(a.until([&] { return !(held = voiceOf(0x40)).empty() && held != stock; }), "part 1's voice did not take the edit");
        a.set("part.on.p1", 0);
        CHECK(a.until([&] { return a.is("part.bank.p1", 0); }), "the lamp did not turn part 1 off");
        a.set("part.on.p1", 1);
        CHECK(a.until([&] { return !a.is("part.bank.p1", 0); }), "the lamp did not turn part 1 back on");
        CHECK(a.until([&] { return voiceOf(0x40) == held; }), "part 1 came back with another voice than the one it held");
        CHECK(a.is("op.1.v.level.p1", 42), "part 1's edit did not come back (level %g)", a.get("op.1.v.level.p1"));
    }

    // A controller set on a part byte moves that byte, and the editor with it: A088 Fat Line sends KN1 and the wheel to part 1's cutoff at +16 (Synth::ctrl_write writes the byte), and it once swept the filter with the Cutoff shown standing still.
    {
        a.set("perf.bank", 0);
        a.set("perf.program", 87);
        CHECK(a.until([&] { return a.data("perf.name") == "Fat Line"; }), "A088 did not load (\"%s\")", a.data("perf.name").c_str());
        const double rest = a.get("part.cutoff.p1");
        a.midi({0xB0, 1, 127});
        CHECK(a.until([&] { return a.get("part.cutoff.p1") > rest; }), "the wheel left the Cutoff at %g", a.get("part.cutoff.p1"));
        a.midi({0xB0, 1, 0});
        CHECK(a.until([&] { return a.get("part.cutoff.p1") == rest; }), "the Cutoff did not come back to %g with the wheel (%g)", rest, a.get("part.cutoff.p1"));
    }

    // A bank past 16,384 voices: every row loads. A merged DX7 .syx can hold 40,000, and the browser's row
    // params stopped at 16,384, so every row past it loaded row 16,384.
    {
        std::vector<uint8_t> big;
        for (int k = 0; k < 520; ++k) {
            std::vector<uint8_t> b = dx7Bank();
            for (int v = 0; v < 32; ++v) {
                char name[11];
                std::snprintf(name, sizeof name, "B%03dV%02d   ", k, v + 1);
                std::memcpy(b.data() + 6 + v * 128 + 118, name, 10);
            }
            int sum = 0;
            for (size_t i = 6; i + 2 < b.size(); ++i) sum += b[i];
            b[b.size() - 2] = (uint8_t)(-sum & 0x7F);
            big.insert(big.end(), b.begin(), b.end());
        }
        const fs::path bigSyx = tmp / "Zz Big.syx";
        writeBytes(bigSyx, big);
        a.st->setData("patch.import", bigSyx.u8string());
        CHECK(a.until([&] { return lineOf("bank.list", "Zz Big") > 0; }, 30000), "the big bank did not import (%s)", a.data("live.message").c_str());
        a.set("browse.category", 0);
        a.set("browse.bank", lineOf("bank.list", "Zz Big"));
        CHECK(a.until([&] { return a.lines("browse.voice.list") == 520 * 32; }, 30000), "the big bank lists %d voices", a.lines("browse.voice.list"));
        a.set("browse.voice.p1", 16500);
        CHECK(a.is("browse.voice.p1", 16500), "row 16500 became %g", a.get("browse.voice.p1"));
        CHECK(a.until([&] { return a.data("morph.p1.bl") == "B515V20"; }), "row 16500 loaded \"%s\"", a.data("morph.p1.bl").c_str());
    }

    a.proc.reset();
    // Options: a new instance plays the Init Patch. The standalone's app brings back the state it closed with, as a
    // session, as it starts: Load Last Patch keeps it, and otherwise the Init Patch plays over it. A host's session stays.
    {
        std::string closed;   // a standalone's state as its app saves it at the close
        {
            Rig s(true);
            s.set("perf.program", 4);
            CHECK(s.until([&] { return s.data("perf.name") == "Snow Decay"; }), "A005 did not load in the standalone");
            s.st->setData("opt.request", "init_set");
            CHECK(s.until([&] { return fs::exists(tmp / "Init.synp") && s.data("opt.init_name") == "Snow Decay"; }), "Use Current wrote no Init.synp");
            s.set("perf.program", 2);
            CHECK(s.until([&] { return s.data("perf.name") == "Nightmare"; }), "A003 did not load in the standalone");
            s.set("master.volume", 100);
            s.proc->saving();
            closed = s.st->save();
        }
        {
            Rig s;
            CHECK(s.until([&] { return s.data("perf.user.name") == "Snow Decay" && s.is("perf.bank", 1); }), "a new instance did not play the Init Patch (\"%s\")",
                  s.data("perf.user.name").c_str());
        }
        {   // an Init.fsvr as FSVR wrote it before the patch library, XML, is the Init Patch while there is no Init.synp; Use Current
            // then writes an Init.synp and the older one goes, and Use Factory takes both away
            std::vector<uint8_t> kept;
            { std::ifstream f(tmp / "Init.synp", std::ios::binary); kept.assign(std::istreambuf_iterator<char>(f), {}); }
            fsvr::PatchFile init;
            CHECK(fsvr::readPatchFile(kept, init), "Init.synp does not read as a patch file");
            const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<fsvr version=\"1\" type=\"performance\">\n  <name>Old Init</name>\n"
                                    "  <sysex encoding=\"base64\">" + base64(init.syx) + "</sysex>\n</fsvr>\n";
            fs::remove(tmp / "Init.synp", ec);
            writeBytes(tmp / "Init.fsvr", std::vector<uint8_t>(xml.begin(), xml.end()));
            {
                Rig s;
                CHECK(s.until([&] { return s.data("perf.user.name") == "Old Init" && s.data("opt.init_name") == "Old Init"; }),
                      "an XML Init.fsvr did not play as the Init Patch (\"%s\", \"%s\")", s.data("perf.user.name").c_str(), s.data("opt.init_name").c_str());
                s.set("perf.bank", 0);   // the Init Patch plays in the user's bank
                s.set("perf.program", 4);
                CHECK(s.until([&] { return s.is("perf.bank", 0) && s.data("perf.name") == "Snow Decay"; }), "A005 did not load over the older Init Patch");
                s.st->setData("opt.request", "init_set");
                CHECK(s.until([&] { return fs::exists(tmp / "Init.synp") && !fs::exists(tmp / "Init.fsvr") && s.data("opt.init_name") == "Snow Decay"; }),
                      "Use Current over an Init.fsvr left %s and %s, the Init Patch \"%s\"", fs::exists(tmp / "Init.synp") ? "Init.synp" : "no Init.synp",
                      fs::exists(tmp / "Init.fsvr") ? "Init.fsvr" : "no Init.fsvr", s.data("opt.init_name").c_str());
                writeBytes(tmp / "Init.fsvr", std::vector<uint8_t>(xml.begin(), xml.end()));
                s.st->setData("opt.request", "init_clear");
                CHECK(s.until([&] { return !fs::exists(tmp / "Init.synp") && !fs::exists(tmp / "Init.fsvr") && s.data("opt.init_name") == "A001 Zap ! (factory)"; }),
                      "Use Factory left an Init Patch (\"%s\")", s.data("opt.init_name").c_str());
            }
            writeBytes(tmp / "Init.synp", kept);   // the rest goes on with Snow Decay's
        }
        {
            Rig s;   // a host that picks a performance as the instance starts gets that one, not the Init Patch
            s.set("perf.program", 2);
            CHECK(s.until([&] { return s.data("perf.name") == "Nightmare" && s.is("perf.bank", 0); }), "a performance the host picked at the start gave way to \"%s\"",
                  s.data("perf.name").c_str());
        }
        {
            Rig s(true);
            s.st->load(closed);
            CHECK(s.until([&] { return s.data("perf.name") == "Snow Decay" && s.data("perf.user.name") == "Snow Decay"; }),
                  "Load Last Patch off, the standalone reopened on \"%s\", not the Init Patch", s.data("perf.name").c_str());
            CHECK(s.is("master.volume", 100), "Master Volume came back as %g in the reopened standalone, not 100", s.get("master.volume"));
        }
        std::string settings = "{\"loadLast\": 1}\n";
        writeBytes(tmp / "Settings.json", std::vector<uint8_t>(settings.begin(), settings.end()));
        {
            Rig s(true);
            CHECK(s.is("opt.load_last", 1), "Settings.json's Load Last Patch did not reach the instance");
            s.st->load(closed);
            s.until([] { return false; }, 400);
            CHECK(s.data("perf.name") == "Nightmare", "Load Last Patch on, the standalone reopened on \"%s\"", s.data("perf.name").c_str());
        }
        // Polyphony (Options > Special) reaches the instance from Settings.json, and the engine then plays past the FS1R's 32 channels: A020 Vox Morph layers two parts, so forty keys are eighty channels at 128 voices.
        settings = "{\"poly\": 3}\n";
        writeBytes(tmp / "Settings.json", std::vector<uint8_t>(settings.begin(), settings.end()));
        {
            Rig s;
            CHECK(s.is("opt.poly", 3), "Settings.json's Polyphony did not reach the instance");
            s.set("perf.program", 19);
            CHECK(s.until([&] { return s.data("perf.name") == "Vox Morph"; }), "A020 did not load for the polyphony check");
            for (int k = 0; k < 40; ++k) s.midi({0x90, (uint8_t)(36 + k), 100});
            s.run(4);
            CHECK(s.st->voices() == 80, "at 128 voices, forty keys of a two-part performance left %d channels playing, not 80", s.st->voices());
        }
        settings = "{\"loadLast\": 1}\n";
        writeBytes(tmp / "Settings.json", std::vector<uint8_t>(settings.begin(), settings.end()));
        {
            Rig s;   // a host's session is the session
            s.st->load(closed);
            s.until([] { return false; }, 400);
            CHECK(s.data("perf.name") == "Nightmare", "a host's session came back as \"%s\"", s.data("perf.name").c_str());
            CHECK(s.is("master.volume", 100), "Master Volume came back as %g in a host's session, not 100", s.get("master.volume"));
        }
    }

    // Master Volume is a level on the output: 64 unity, 24 dB down at 0 and up at 128 (#67). The same note on three
    // fresh instances, so each renders the same samples before its level.
    {
        auto peakAt = [&](double vol) {
            Rig s;
            s.set("master.volume", vol);
            s.run(4);
            s.midi({0x90, 60, 100});
            s.peak = 0;
            s.run(20);
            return (double)s.peak;
        };
        const double down = peakAt(0), unity = peakAt(64), up = peakAt(128);
        CHECK(unity > 0 && std::fabs(20 * std::log10(up / unity) - 24) < 0.01 && std::fabs(20 * std::log10(down / unity) + 24) < 0.01,
              "Master Volume 0 and 128 are %+.2f and %+.2f dB from 64, not -24 and +24", 20 * std::log10(down / unity), 20 * std::log10(up / unity));
    }

    // ---- a library of patch files ----------------------------------------------------------------------
    // Everything above keeps a bank as one .syx (FSVR_LIBRARY_FORMAT=syx, set at the top). Without it a new bank
    // is a folder with one .synp a patch: a zip of meta.json and the sysex that loads it alone, and a pack.json.
    {
        auto env = [](const char* key, const std::string& v) {
#ifdef _WIN32
            _putenv_s(key, v.c_str());
#else
            setenv(key, v.c_str(), 1);
#endif
        };
        const fs::path lib = tmp / "Files";
        fs::create_directories(lib);
        env("FSVR_LIBRARY_FORMAT", "");
        env("FSVR_LIBRARY", lib.u8string());
        {
            Rig f;
            const auto npos = std::string::npos;
            auto row = [&](const char* key, const std::string& first) { return rowOf(f, key, first); };
            auto ask = [&](const char* key, const std::string& v) { f.st->setData("live.message", ""); f.st->setData(key, v); };
            auto pause = [&](int ms = 400) { f.until([] { return false; }, ms); };
            auto file = [&](const fs::path& p, const std::vector<uint8_t>& b) { fs::create_directories(p.parent_path(), ec); writeBytes(p, b); };
            auto patchFile = [&](const fs::path& p, fsvr::PatchFile& out) {
                std::ifstream in(p, std::ios::binary);
                const std::vector<uint8_t> b((std::istreambuf_iterator<char>(in)), {});
                return fsvr::readPatchFile(b, out);
            };
            auto engineOf = [&](Rig& r) { r.run(4); r.proc->saving(); return bulks(unb64(r.data("fsvr.engine"))); };
            auto context = [&](const std::string& name, const char* lead = "0") {   // a right-click on the performance's row
                f.st->setData("item.context", std::string(lead) + "\tU" + std::to_string(row("perf.user.list", name)) + "\t" + name);
                CHECK(f.until([&] { return f.data("item.name") == name; }), "the row of \"%s\" did not describe itself (\"%s\")", name.c_str(), f.data("item.name").c_str());
                pause();
            };
            CHECK(f.until([&] { return !f.data("perf.name").empty() && f.is("gui.edited", 0); }), "the instance did not start");
            pause();

            // A dump shaped like an FS1R's: two performances whose parts name the bank's Int voices by number, the
            // second playing two of the first's, and a voice neither plays.
            const auto init = engineOf(f);
            std::vector<uint8_t> unit;
            std::vector<std::vector<uint8_t>> voice;
            for (auto& b : init)
                if (b.first >= 0x40 && b.first <= 0x43) {
                    std::vector<uint8_t> d = b.second;
                    const std::string n = std::string("Voice ") + char('A' + voice.size()) + "   ";
                    std::memcpy(d.data(), n.data(), 10);
                    voice.push_back(d);
                }
            CHECK(voice.size() == 4, "the engine dumped %zu voices", voice.size());
            for (auto& b : init)
                if (b.first == 0x10)
                    for (int k = 0; k < 2; ++k) {
                        std::vector<uint8_t> d = b.second;
                        std::memcpy(d.data(), k ? "Other Perf  " : "Solo Perf   ", 12);
                        for (int p = 0; p < 4; ++p) { d[192 + 52 * p + 1] = 1; d[192 + 52 * p + 2] = (uint8_t)(10 + (k ? p % 2 : p)); }
                        addBulk(unit, 0x11, 5 + k, d);
                    }
            for (size_t p = 0; p < voice.size(); ++p) addBulk(unit, 0x51, 10 + (int)p, voice[p]);
            std::vector<uint8_t> loose = voice[0];
            std::memcpy(loose.data(), "Loose     ", 10);
            addBulk(unit, 0x51, 20, loose);
            writeBytes(tmp / "Unit2.syx", unit);

            ask("patch.import", (tmp / "Unit2.syx").u8string());
            CHECK(f.until([&] { return f.data("perf.name") == "Solo Perf" && row("bank.list", "Unit2") > 0; }), "the dump did not import as a bank (%s)", f.data("live.message").c_str());
            const fs::path bank = lib / "Unit2";
            CHECK(fs::is_directory(bank) && !fs::exists(lib / "Unit2.syx"), "the bank is not a folder");
            CHECK(fs::exists(bank / "001 Solo Perf.synp") && fs::exists(bank / "002 Other Perf.synp") && fs::exists(bank / "V001 Loose.synp") && fs::exists(bank / "pack.json"),
                  "the folder does not hold a file a patch, and pack.json");
            CHECK(f.data("live.bank.kind").find("Unit2\t1\n") != npos, "the bank's row is not a folder's (%s)", f.data("live.bank.kind").c_str());
            CHECK(f.data("live.message").find("3 patch files") != npos, "the import said \"%s\"", f.data("live.message").c_str());
            // Chosen in the browser, its cover is the right column's picture, made at most 480 px wide
            writeBytes(bank / "cover.png", testPng(600, 400));
            const double wasBank = f.get("browse.bank"), wasAll = f.get("browse.all");
            f.set("browse.all", 0);
            f.set("browse.bank", row("bank.list", "Unit2"));
            int cw = 0, chh = 0;
            CHECK(f.until([&] { return f.data("live.info.bank") == "Unit2" && pngSize(f.data("live.info.cover"), cw, chh); }, 4000) && cw == 480 && chh == 320,
                  "the bank's cover is \"%s\" (%dx%d), the column on \"%s\"", f.data("live.info.cover").c_str(), cw, chh, f.data("live.info.bank").c_str());
            f.set("browse.bank", 0);
            CHECK(f.until([&] { return f.data("live.info.cover").empty(); }), "the factory bank kept the cover \"%s\"", f.data("live.info.cover").c_str());
            f.set("browse.bank", wasBank);
            f.set("browse.all", wasAll);
            {   // A pack of schema 1 (its creator the vendor, its cover an SVG): the cover drawn, 480 px square; the card
                // says what pack.json says and what the pack holds, its README for a description; and a sound for another
                // synth (no sysex, as FS1x's own) is counted, not listed, and no error. A folder of only those is no bank.
                const fs::path pack = lib / "Wave Pack";
                auto text = [&](const fs::path& p, const std::string& s) { file(p, std::vector<uint8_t>(s.begin(), s.end())); };
                text(pack / "pack.json", R"({"schema": 1, "name": "Wave Pack", "creator": "Wave Co", "cover": "art.svg", "subtitle": "Waves to play", )"
                                         R"("version": "1.2", "released": "2025-03-01", "licence": "CC BY 4.0", "homepage": "https://example.com/waves", "tags": ["Pads", "Bells"]})");
                text(pack / "art.svg", R"x(<?xml version="1.0"?><svg xmlns="http://www.w3.org/2000/svg" width="600" height="600" viewBox="0 0 600 600">)x"
                                       R"x(<defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1"><stop offset="0" stop-color="#204060"/>)x"
                                       R"x(<stop offset="1" stop-color="#60a0c0"/></linearGradient></defs><rect width="600" height="600" fill="url(#g)"/>)x"
                                       R"x(<circle cx="300" cy="300" r="180" fill="#f0c040"/><text x="300" y="560">Waves</text></svg>)x");
                text(pack / "README.md", "# Wave Pack\r\n\r\nSounds made of waves.\r\n");
                fs::copy_file(bank / "001 Solo Perf.synp", pack / "Solo.synp", ec);
                const std::string meta = R"({"format": "synp", "version": 1, "name": "Take Off", "kind": "performance", "synth": "fs1x"})", empty = "{}";
                const std::vector<uint8_t> other = synp::zip::write({{"meta.json", {meta.begin(), meta.end()}}, {"fs1x.json", {empty.begin(), empty.end()}}});
                file(pack / "Take Off.synp", other);
                file(pack / "Others" / "Take Two.synp", other);
                file(pack / "Others" / "Take Three.synp", other);
                f.set("browse.all", 0);
                f.set("browse.bank", 0);
                CHECK(f.until([&] { return row("bank.list", "Wave Pack") > 0; }), "the pack is no bank");
                CHECK(row("bank.list", "Others") == 0, "a folder of FS1x-only sounds is a bank");
                CHECK(f.data("live.message").find("Cannot read") == npos, "an FS1x-only sound is an error: \"%s\"", f.data("live.message").c_str());
                f.set("browse.bank", row("bank.list", "Wave Pack"));
                CHECK(f.until([&] { return f.data("live.info.bank") == "Wave Pack" && pngSize(f.data("live.info.cover"), cw, chh); }, 4000) && cw == 480 && chh == 480,
                      "the SVG cover is \"%s\" (%dx%d)", f.data("live.info.cover").c_str(), cw, chh);
                {   // drawn: the circle's yellow in the middle, and the gradient from #204060 at the top left corner to #60a0c0 at
                    // the bottom right (its 0 and 1 fractions of the box, which nanosvg as it came took for pixels: all #60a0c0)
                    int w = 0, h = 0, n = 0;
                    unsigned char* px = stbi_load(f.data("live.info.cover").c_str(), &w, &h, &n, 4);
                    auto at = [&](int x, int y, int c) { return px && x < w && y < h ? (int)px[(y * w + x) * 4 + c] : -1; };
                    CHECK(at(240, 240, 0) > 200 && at(240, 240, 2) < 100 && at(4, 4, 0) < 0x30 && at(w - 5, h - 5, 0) > 0x58,
                          "the SVG did not draw: the middle is %d,%d,%d, the corners' red %d and %d", at(240, 240, 0), at(240, 240, 1), at(240, 240, 2), at(4, 4, 0),
                          at(w - 5, h - 5, 0));
                    stbi_image_free(px);
                }
                const std::string notes = f.data("live.info.bank_notes"), facts = f.data("live.info.bank_facts");
                CHECK(facts == "by Wave Co", "the card's facts are \"%s\"", facts.c_str());
                const std::string before = "Waves to play\nHolds 1 performance", after = "\nVersion 1.2, released 2025-03-01\nLicence: CC BY 4.0\nhttps://example.com/waves\n"
                                                                                               "Tags: Pads, Bells\n3 FS1x-only sounds not shown\n\nWave Pack\n\nSounds made of waves.";
                CHECK(notes.rfind(before, 0) == 0 && notes.size() > after.size() && notes.compare(notes.size() - after.size(), after.size(), after) == 0,
                      "the card's details are \"%s\"", notes.c_str());

                // Set Cover Image...: a PNG copied in as cover.png, pack.json (schema 2 now, all else kept) naming it
                const fs::path picture = tmp / "New Cover.png";
                writeBytes(picture, testPng(600, 400));
                f.st->setData("bank.context", std::to_string(row("bank.list", "Wave Pack")) + "\tWave Pack");
                pause();
                ask("bank.cover", picture.u8string());
                CHECK(f.until([&] { return pngSize(f.data("live.info.cover"), cw, chh) && cw == 480 && chh == 320; }, 4000), "Set Cover Image left the cover at %dx%d (%s)", cw, chh,
                      f.data("live.message").c_str());
                const std::string json = [&] {   // closed again, so the folder can go below
                    std::ifstream in(pack / "pack.json", std::ios::binary);
                    return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                }();
                CHECK(fs::exists(pack / "cover.png") && json.find("\"image\": \"cover.png\"") != npos && json.find("\"schema\": 2") != npos &&
                      json.find("\"vendor\": \"Wave Co\"") != npos && json.find("\"licence\": \"CC BY 4.0\"") != npos,
                      "Set Cover Image wrote %s", json.c_str());
                CHECK(f.data("live.message").find("is the cover of \"Wave Pack\"") != npos, "Set Cover Image said \"%s\"", f.data("live.message").c_str());
                // Analyse Sounds on the pack: Solo.synp's performance keeps its analysis in its own meta.analysis, and its part
                // voices (entries of the file) theirs in analysis.json. Asked again, nothing is left to analyse.
                // The bank's row counts the sounds Analyse would measure (its menu's "Analyse N New Sounds"), none after it ran
                const auto waveNew = [&] { return fieldOf(f, "live.bank.rows", row("bank.list", "Wave Pack"), 7); };
                CHECK(std::atoi(waveNew().c_str()) >= 1, "Wave Pack's row counts \"%s\" new sounds", waveNew().c_str());
                ask("bank.request", "analyse");
                CHECK(f.until([&] { return f.data("live.message").rfind("Analysed ", 0) == 0 && f.data("live.message").find(" sounds of Wave Pack: ") != npos; }, 30000),
                      "Analyse Sounds said \"%s\"", f.data("live.message").c_str());
                CHECK(f.until([&] { return waveNew() == "0"; }), "Wave Pack's row counts \"%s\" new sounds after its run", waveNew().c_str());
                {
                    synp::Patch solo;
                    const std::vector<uint8_t> bytes = [&] {
                        std::ifstream in(pack / "Solo.synp", std::ios::binary);
                        return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    }();
                    std::string err;
                    const synp::json::Value* a = synp::read(bytes, solo, err) ? solo.meta.get("analysis") : nullptr;
                    const synp::json::Value* d = a ? a->get("descriptors") : nullptr;
                    CHECK(fsvr::analysis::current(a) && d && d->get("centroidHz") && d->get("centroidHz")->n > 0 && a->get("tags"),
                          "Solo.synp's meta.analysis is %s", a ? synp::json::stringify(*a).c_str() : "missing");
                    CHECK(solo.text("name") == "Solo Perf" && !solo.text("uid").empty(), "Solo.synp's meta.json lost its name or uid: %s",
                          synp::json::stringify(solo.meta).c_str());
                }
                ask("bank.request", "analyse");
                CHECK(f.until([&] { return f.data("live.message") == "Every sound in Wave Pack is analysed already (Analyse All Again measures them again)"; }),
                      "Analyse Sounds again said \"%s\"", f.data("live.message").c_str());
                // the factory's bank takes none
                f.st->setData("bank.context", "0\tYamaha FS1R");
                pause();
                ask("bank.cover", picture.u8string());
                CHECK(f.until([&] { return f.data("live.message") == "The Yamaha FS1R bank is read only"; }), "a cover for the factory's bank said \"%s\"", f.data("live.message").c_str());
                fs::remove_all(pack, ec);
                f.set("browse.bank", 0);
                CHECK(!ec && f.until([&] { return row("bank.list", "Wave Pack") == 0; }), "the pack stayed (%s)", ec.message().c_str());
            }
            f.set("browse.bank", wasBank);
            f.set("browse.all", wasAll);

            // A performance's file holds the performance and its four voices, sent to the parts they play on:
            // nothing in it names another file.
            fsvr::PatchFile solo;
            CHECK(patchFile(bank / "001 Solo Perf.synp", solo) && solo.kind == "performance" && solo.name == "Solo Perf" && solo.meta.source == "Unit2.syx" &&
                  solo.meta.imported.size() == 10, "the file does not say what it is (%s, %s, from %s on %s)", solo.kind.c_str(), solo.name.c_str(), solo.meta.source.c_str(),
                  solo.meta.imported.c_str());
            const auto inFile = bulks(solo.syx);
            CHECK(inFile.size() == 5 && inFile[0].first == 0x10, "the file holds %zu bulks", inFile.size());
            for (size_t p = 0; p < 4 && p + 1 < inFile.size(); ++p)
                CHECK(inFile[p + 1].first == 0x40 + (int)p && inFile[p + 1].second == voice[p], "part %zu's voice is not in the file", p + 1);
            // And it plays them: the engine holds the dump's Int voices.
            for (auto& b : engineOf(f))
                if (b.first >= 0x40 && b.first <= 0x43) CHECK(b.second == voice[(size_t)(b.first - 0x40)], "part %d does not play its file's voice", b.first - 0x40 + 1);
            // The bank lists what its files hold, a voice two performances took along once.
            CHECK(f.until([&] { return f.lines("browse.perf.list") == 2 && f.lines("browse.voice.list") == 5; }), "the bank lists %d performances and %d voices",
                  f.lines("browse.perf.list"), f.lines("browse.voice.list"));

            // A star on a patch file's patch is kept by the file's uid, so it stays with the patch through a rename.
            auto stateText = [&] {
                std::ifstream in(tmp / "library-state.json", std::ios::binary);
                return std::string((std::istreambuf_iterator<char>(in)), {});
            };
            auto starOf = [&](int n) {   // the browser's row n's star cell
                std::string line = f.data("live.browse.rows");
                for (int k = 1; k < n && line.find('\n') != npos; ++k) line = line.substr(line.find('\n') + 1);
                line = line.substr(0, line.find('\n'));
                line = line.find('\t') == npos ? std::string() : line.substr(line.find('\t') + 1);
                return line.substr(0, line.find('\t'));
            };
            auto starred = [&](const std::string& name) {   // the browser finds the name in every bank, its row starred
                f.st->setData("live.browse.filter", name);
                return f.until([&] { const int n = rowOf(f, "live.browse.rows", name, 3); return n > 0 && starOf(n) == "1"; });
            };
            f.set("browse.all", 1);
            f.st->setData("live.browse.filter", "Solo Perf");
            int soloRow = 0;
            CHECK(f.until([&] { return (soloRow = rowOf(f, "live.browse.rows", "Solo Perf", 3)) > 0; }), "the browser does not find Solo Perf (%s)",
                  f.data("live.browse.rows").c_str());
            f.st->setData("live.browse.star.click", std::to_string(soloRow) + "\t1\t1");
            CHECK(starred("Solo Perf"), "Solo Perf's star did not light (%s)", f.data("live.browse.rows").c_str());
            CHECK(f.until([&] { return stateText().find("\"u:" + solo.meta.uid + "\"") != npos; }), "the star is not kept by the file's uid (%s)", stateText().c_str());

            // Rename: the file takes the new name after its number, and keeps what it said about the patch.
            context("Solo Perf");
            CHECK(f.is("item.file", 1) && f.is("item.readonly", 0), "the row is not a patch file's");
            f.st->setData("item.new_name", "Renamed");
            ask("item.request", "rename");
            CHECK(f.until([&] { return row("perf.user.list", "Renamed") > 0; }) && fs::exists(bank / "001 Renamed.synp") && !fs::exists(bank / "001 Solo Perf.synp"),
                  "Rename did not rename the file (%s)", f.data("live.message").c_str());
            CHECK(starred("Renamed"), "the rename lost the star (%s)", f.data("live.browse.rows").c_str());
            f.st->setData("live.browse.filter", "");
            f.set("browse.all", 0);

            // Edit Attributes: tags, creators and description go into the file, and the row shows the tags.
            const std::vector<std::string> tags = {"Live", "Bass"};
            context("Renamed");
            f.st->setData("item.tags", "Live, Bass ,Live");
            f.st->setData("item.author", "A Tester");
            f.st->setData("item.description", "Hold a chord");
            ask("item.request", "attributes");
            CHECK(f.until([&] { return f.data("browse.perf.list").find("\tLive, Bass\n") != npos; }), "the row does not show the tags (%s)", f.data("live.message").c_str());
            fsvr::PatchFile tagged;
            CHECK(patchFile(bank / "001 Renamed.synp", tagged) && tagged.name == "Renamed" && tagged.meta.tags == tags && tagged.meta.creators == std::vector<std::string>{"A Tester"} &&
                  tagged.meta.description == "Hold a chord" && tagged.meta.source == "Unit2.syx", "the file does not hold what Edit Attributes set");

            // What a later version adds to a patch file survives an edit by this one: a member of meta.json it
            // does not know, another file in the zip.
            tagged.file.meta.set("colour", synp::json::Value::string("teal"));
            tagged.file.put("notes/readme.txt", {'h', 'i'});
            writeBytes(bank / "001 Renamed.synp", fsvr::writePatchFile(tagged));
            pause(1500);   // the library looks at its folder about once a second
            context("Renamed", "1");
            f.set("item.category", 5);
            ask("item.request", "attributes");
            CHECK(f.until([&] { return f.data("perf.user.list").find("Renamed\tBass") != npos; }), "Edit Attributes did not set Bass (%s)", f.data("live.message").c_str());
            fsvr::PatchFile kept;
            auto colour = [](const fsvr::PatchFile& p) { const synp::json::Value* v = p.file.meta.get("colour"); return v ? v->str() : std::string(); };
            CHECK(patchFile(bank / "001 Renamed.synp", kept) && kept.category == 5 && kept.meta.tags == tags && colour(kept) == "teal" && kept.file.entry("notes/readme.txt") &&
                  kept.file.text("categoryNative") == "Ba" && kept.file.list("category") == std::vector<std::string>{"Bass"} && kept.meta.uid == solo.meta.uid,
                  "an edit lost what the file held beside the patch (colour \"%s\", category %d, %s, [%s], notes %d, uid %s for %s)", colour(kept).c_str(), kept.category,
                  kept.file.text("categoryNative").c_str(), fsvr::joinTags(kept.file.list("category")).c_str(), kept.file.entry("notes/readme.txt") != nullptr,
                  kept.meta.uid.c_str(), solo.meta.uid.c_str());

            // Save to Bank: over a patch of that name its file is written again and keeps its tags; a new name is a new file.
            auto saveAs = [&](const std::string& name) {
                f.st->setData("save.name", "");
                f.st->setData("save.open", "1");
                CHECK(f.until([&] { return f.data("save.name") == f.data("perf.name"); }), "the Save modal did not open on \"%s\"", f.data("perf.name").c_str());
                f.set("save.bank", rowOf(f, "save.bank.list", "Unit2"));
                f.st->setData("save.name", name);
                ask("save.request", "1");
                CHECK(f.until([&] { return f.data("perf.user.name") == name && f.data("live.message").rfind("Saved", 0) == 0; }), "\"%s\" did not save (%s)", name.c_str(),
                      f.data("live.message").c_str());
            };
            f.set("perf.volume", 71);
            saveAs("Renamed");
            fsvr::PatchFile saved;
            CHECK(patchFile(bank / "001 Renamed.synp", saved) && saved.meta.tags == tags && colour(saved) == "teal" && saved.syx != kept.syx, "saving over a patch lost what its file said");
            saveAs("Fresh");
            CHECK(fs::exists(bank / "Fresh.synp") && f.lines("browse.perf.list") == 3, "a new name did not save as a new file (%d performances)", f.lines("browse.perf.list"));
            // Ctrl+S over a folder's patch: its .synp file is written again in place, its tags kept
            {
                auto bytesOf = [](const fs::path& p) { std::ifstream in(p, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), {}); };
                const auto was = bytesOf(bank / "Fresh.synp");
                fsvr::PatchFile before;
                patchFile(bank / "Fresh.synp", before);
                f.set("perf.volume", 66);
                // the edit reaches the engine, whose dump the save writes, before the save is asked for: the worker takes
                // both on its tick (33 ms), and one tick could take the save first
                f.until([] { return false; }, 150);
                ask("save.quick", "1");
                CHECK(f.until([&] { return f.data("live.message") == "Saved \"Fresh\" to Unit2"; }), "Ctrl+S on Fresh said \"%s\"", f.data("live.message").c_str());
                fsvr::PatchFile now;
                CHECK(f.until([&] { return bytesOf(bank / "Fresh.synp") != was && patchFile(bank / "Fresh.synp", now) && now.meta.uid == before.meta.uid && now.syx != before.syx; }),
                      "Ctrl+S did not write Fresh.synp over itself (%s, uid %s, sysex %s)", bytesOf(bank / "Fresh.synp") != was ? "written" : "not written",
                      now.meta.uid == before.meta.uid ? "kept" : "changed", now.syx != before.syx ? "changed" : "the same");
                CHECK(f.lines("browse.perf.list") == 3, "Ctrl+S on Fresh left %d performances", f.lines("browse.perf.list"));
            }

            // Delete: the file goes to the library's Deleted folder.
            context("Other Perf");
            ask("item.request", "delete");
            CHECK(f.until([&] { return !row("perf.user.list", "Other Perf"); }) && !fs::exists(bank / "002 Other Perf.synp") && fs::exists(lib / "Deleted" / "002 Other Perf.synp"),
                  "Delete did not move the file to Deleted (%s)", f.data("live.message").c_str());

            // A folder of bank files comes in as a folder of banks, under the folders they were in, and its row
            // shows what is in all of them. A file nothing reads in is named.
            file(tmp / "Carts" / "A.syx", dx7Bank());
            file(tmp / "Carts" / "More" / "B.syx", dx7Bank());
            file(tmp / "Carts" / "notes.txt", {'h', 'i', '\n'});
            ask("patch.import", (tmp / "Carts").u8string());
            CHECK(f.until([&] { return row("bank.list", "Carts") > 0 && row("bank.list", "  A") > 0 && row("bank.list", "  More") > 0 && row("bank.list", "    B") > 0; }),
                  "the folder did not come in as a tree (%s)", f.data("live.message").c_str());
            CHECK(f.until([&] { return f.is("browse.bank", row("bank.list", "Carts")) && f.lines("browse.perf.list") == 64 && f.lines("browse.voice.list") == 32; }),
                  "the folder's row shows %d performances and %d voices", f.lines("browse.perf.list"), f.lines("browse.voice.list"));
            CHECK(f.data("live.message").find("64 patch files in 2 banks") != npos && f.data("live.message").find("nothing FSVR can read in notes.txt") != npos,
                  "the import said \"%s\"", f.data("live.message").c_str());
            fsvr::PatchFile dx;
            CHECK(patchFile(lib / "Carts" / "A" / "001 TEST01.synp", dx) && dx.kind == "voice" && dx.meta.tags == std::vector<std::string>{"DX7"} && dx.meta.source == "A.syx" &&
                  dx.syx.size() == 163 && dx.syx[3] == 0x00, "a DX voice's file is not its VCED (%s, %zu bytes)", dx.kind.c_str(), dx.syx.size());
            CHECK(f.data("browse.perf.list").find("\tDX7\n") != npos, "the rows do not show the DX7 tag");
            f.set("browse.bank", row("bank.list", "    B"));
            CHECK(f.until([&] { return f.lines("browse.perf.list") == 32; }), "one bank of the folder shows %d performances", f.lines("browse.perf.list"));

            // A .syx put into the library by hand is a bank as it always was, and Convert makes a folder of it.
            writeBytes(lib / "Old.syx", dx7Bank());
            CHECK(f.until([&] { return f.data("live.bank.kind").find("Old\t2\n") != npos; }, 4000), "a .syx in the library is not a bank (%s)", f.data("live.bank.kind").c_str());
            // its row: the tooltip, and the bank menu's Convert to Patch Files, Rename, Delete and Set Cover Image..., which
            // a writable .syx takes
            {
                const int r = row("bank.list", "Old");
                CHECK(fieldOf(f, "live.bank.rows", r, 3) == "Old: a .syx file, " + (lib / "Old.syx").u8string() && fieldOf(f, "live.bank.rows", r, 4) == "Convert to Patch Files" &&
                          fieldOf(f, "live.bank.rows", r, 5) == "Rename" && fieldOf(f, "live.bank.rows", r, 6) == "Delete" && fieldOf(f, "live.bank.rows", r, 8) == "Set Cover Image...",
                      "a .syx bank's row is \"%s\", \"%s\"", fieldOf(f, "live.bank.rows", r, 3).c_str(), fieldOf(f, "live.bank.rows", r, 4).c_str());
            }
            f.st->setData("bank.context", std::to_string(row("bank.list", "Old")) + "\tOld\tOld");
            pause();
            ask("bank.request", "convert");
            CHECK(f.until([&] { return f.data("live.bank.kind").find("Old\t1\n") != npos; }) && fs::is_directory(lib / "Old") && fs::exists(lib / "Old" / "032 TEST32.synp") &&
                  fs::exists(lib / "Deleted" / "Old.syx") && !fs::exists(lib / "Old.syx"), "Convert did not make a folder of the .syx (%s)", f.data("live.message").c_str());
            {   // a folder of patch files converts no more
                const int r = row("bank.list", "Old");
                CHECK(fieldOf(f, "live.bank.rows", r, 3).rfind("Old: a folder of patch files, ", 0) == 0 && fieldOf(f, "live.bank.rows", r, 4).empty() &&
                          fieldOf(f, "live.bank.rows", r, 5) == "Rename",
                      "a folder bank's row is \"%s\", \"%s\"", fieldOf(f, "live.bank.rows", r, 3).c_str(), fieldOf(f, "live.bank.rows", r, 4).c_str());
            }

            // A folder renames and deletes as a bank does, with the folders in it.
            f.st->setData("bank.context", std::to_string(row("bank.list", "Carts")) + "\tCarts\tCarts");
            pause();
            f.st->setData("bank.new_name", "Carts 82");
            ask("bank.request", "rename");
            CHECK(f.until([&] { return row("bank.list", "Carts 82") > 0 && !row("bank.list", "Carts"); }) && fs::exists(lib / "Carts 82" / "More" / "B" / "001 TEST01.synp"),
                  "Rename Bank did not rename the folder (%s)", f.data("live.message").c_str());
            f.st->setData("bank.context", std::to_string(row("bank.list", "Carts 82")) + "\tCarts 82\tCarts 82");
            pause();
            ask("bank.request", "delete");
            CHECK(f.until([&] { return !row("bank.list", "Carts 82") && !row("bank.list", "    B"); }) && fs::is_directory(lib / "Deleted" / "Carts 82" / "More" / "B"),
                  "Delete Bank did not move the folder to Deleted (%s)", f.data("live.message").c_str());

            // A version 1 .fsvr, XML with the sysex in base64, still plays and opens Save on its name.
            const std::string xml = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<fsvr version=\"1\" type=\"performance\">\n  <name>Old Format</name>\n  <category>Bass</category>\n"
                                    "  <sysex encoding=\"base64\">" + base64(saved.syx) + "</sysex>\n</fsvr>\n";
            writeBytes(tmp / "Old Format.fsvr", std::vector<uint8_t>(xml.begin(), xml.end()));
            f.st->setData("hollow.modal", "");
            ask("patch.import", (tmp / "Old Format.fsvr").u8string());
            CHECK(f.until([&] { return f.data("hollow.modal") == "dialog_save" && f.data("save.name") == "Old Format"; }), "a version 1 .fsvr did not open the Save modal (%s)",
                  f.data("live.message").c_str());
            f.st->setData("hollow.modal", "");

            // A pack zipped, a .synpack, imports as it is into the library's own folder, where it is a bank and a bank for each folder in it, read
            // only; a patch in it a .synp, or a folder named so that holds its entries.
            {
                std::vector<synp::zip::Entry> pack;
                const std::string manifest = "{\n  \"schema\": 2,\n  \"id\": \"zipped\",\n  \"title\": \"Zipped Pack\"\n}\n";
                pack.push_back({"pack.json", std::vector<uint8_t>(manifest.begin(), manifest.end())});
                std::ifstream in(bank / "Fresh.synp", std::ios::binary);
                const std::vector<uint8_t> fresh((std::istreambuf_iterator<char>(in)), {});
                pack.push_back({"Sub/One.synp", fresh});
                pack.push_back({"Two.synp", fresh});
                std::vector<synp::zip::Entry> exploded;   // and one patch as a folder of its entries
                synp::zip::read(fresh, exploded);
                for (auto& e : exploded) pack.push_back({"Sub/Three.synp/" + e.name, e.data});
                writeBytes(tmp / "Zipped.synpack", synp::zip::write(pack));
            }
            ask("patch.import", (tmp / "Zipped.synpack").u8string());
            CHECK(f.until([&] { return row("bank.list", "Zipped Pack") > 0 && row("bank.list", "  Sub") > 0; }, 4000) && fs::exists(lib / "Zipped.synpack"),
                  "an imported .synpack is not a bank (%s)", f.data("live.message").c_str());
            // its rows: a box with a lock, a tooltip that says why (its pack.json names no owner: a third party's, library.md
            // 3.4), no menu item that would write it, and Make It Mine
            for (const char* name : {"Zipped Pack", "  Sub"}) {
                const int r = row("bank.list", name);
                const std::string tip = fieldOf(f, "live.bank.rows", r, 3);
                const std::string want = std::string(name).substr(name[0] == ' ' ? 2 : 0) + (name[0] == ' ' ? ": a folder in a .synpack pack file" : ": a .synpack pack file") +
                                         "; read only: a third party's pack (Make It Mine on its menu makes it yours to edit)";
                CHECK(fieldOf(f, "live.bank.rows", r, 9) == "Make It Mine", "the .synpack's row %s offers no Make It Mine (\"%s\")", name,
                      fieldOf(f, "live.bank.rows", r, 9).c_str());
                CHECK(f.data("live.bank.kind").find(std::string(name) + "\t7\n") != npos && tip == want, "the .synpack's row %s is kind %s, its tooltip \"%s\"", name,
                      f.data("live.bank.kind").c_str(), tip.c_str());
                for (int n : {4, 5, 6, 8}) CHECK(fieldOf(f, "live.bank.rows", r, n).empty(), "the .synpack's row %s offers \"%s\"", name, fieldOf(f, "live.bank.rows", r, n).c_str());
            }
            // Every row of the Banks column opens the bank it names: the pack file's banks, read only, listed after the
            // built-in ones, are the library's there too, though Zipped.synpack sorts after the folders beside it.
            {
                const std::string list = f.data("bank.list");
                int n = 1;
                for (size_t p = 0; p < list.size(); ++n) {
                    const size_t e = std::min(list.find('\n', p), list.size());
                    const std::string line = list.substr(p, e - p), name = line.substr(std::min(line.find_first_not_of(' '), line.size()));   // set in by depth
                    p = e + 1;
                    f.set("browse.bank", n);
                    CHECK(f.until([&] { return f.data("live.info.bank") == name; }), "the Banks column's row %d, \"%s\", opened \"%s\"", n, name.c_str(),
                          f.data("live.info.bank").c_str());
                }
            }
            f.set("browse.bank", row("bank.list", "Zipped Pack"));
            CHECK(f.until([&] { return f.lines("browse.perf.list") == 3; }), "the .synpack's bank shows %d performances", f.lines("browse.perf.list"));
            const std::string zipped = f.data("browse.perf.list").substr(0, f.data("browse.perf.list").find('\t'));   // its first row's U number
            f.st->setData("item.context", "0\t" + zipped + "\tFresh");
            CHECK(f.until([&] { return f.data("item.name") == "Fresh" && f.is("item.readonly", 1); }), "the .synpack's patch is not read only");
            // Ctrl+S on a .synpack's patch opens Save to Bank, saying why
            f.set("browse.perf", 1);
            CHECK(f.until([&] { return f.data("perf.user.name") == "Fresh" && f.is("perf.bank", 1); }), "the .synpack's Fresh did not load");
            f.st->setData("hollow.modal", "");
            ask("save.quick", "1");
            CHECK(f.until([&] { return f.data("hollow.modal") == "dialog_save"; }) && f.data("live.message").find("Zipped Pack is a third party's pack") == 0,
                  "Ctrl+S on a .synpack's patch opened \"%s\", saying \"%s\"", f.data("hollow.modal").c_str(), f.data("live.message").c_str());
            f.st->setData("hollow.modal", "");
            // Make It Mine: the pack file the user's (editPack owner own). FSVR then writes into it through synp's library
            // alone, which writes the pack file again whole, with a new index.json (library.md 8.5), and whose undo gives
            // the file back byte for byte
            {
                const fs::path zipPath = lib / "Zipped.synpack";
                auto bytesOf = [](const fs::path& p) { std::ifstream in(p, std::ios::binary); return std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), {}); };
                auto sha = [](const std::vector<uint8_t>& b) { return synp::sha256(b.data(), b.size()); };
                const std::vector<uint8_t> theirs = bytesOf(zipPath);
                f.st->setData("bank.context", std::to_string(row("bank.list", "Zipped Pack")) + "\tZipped Pack\tZipped Pack");
                pause();
                ask("bank.request", "take_over");
                CHECK(f.until([&] { return f.data("live.message") == "Zipped Pack is yours now: FSVR saves into it"; }), "Make It Mine said \"%s\"",
                      f.data("live.message").c_str());
                const int mine = row("bank.list", "Zipped Pack");
                const std::string tip = mine > 0 ? fieldOf(f, "live.bank.rows", mine, 3) : std::string();
                CHECK(mine > 0 && f.data("live.bank.kind").find("Zipped Pack\t3\n") != npos && tip.rfind("Zipped Pack: a .synpack pack file, ", 0) == 0 &&
                          tip.find("Zipped.synpack") != npos && fieldOf(f, "live.bank.rows", mine, 5) == "Rename" && fieldOf(f, "live.bank.rows", mine, 9).empty(),
                      "after Make It Mine the pack's row is kind %s, its tooltip \"%s\"", f.data("live.bank.kind").c_str(), tip.c_str());
                // Ctrl+S over its patch: the pack file written again, the edit in it when it is read again, its index.json new
                const std::vector<uint8_t> was = bytesOf(zipPath);
                f.set("browse.bank", mine);
                CHECK(f.until([&] { return f.lines("browse.perf.list") == 3; }), "the pack's bank shows %d performances after Make It Mine", f.lines("browse.perf.list"));
                f.set("browse.perf", 0);   // the row may show as chosen already: chosen again, it loads
                f.until([] { return false; }, 150);
                f.set("browse.perf", 1);
                CHECK(f.until([&] { return f.data("perf.user.name") == "Fresh" && f.is("perf.bank", 1); }), "the pack's Fresh did not load again");
                f.until([] { return false; }, 300);   // Fresh played already: the load of the row lands first
                const double volume = f.get("perf.volume") == 77 ? 78 : 77;
                f.set("perf.volume", volume);
                f.until([] { return false; }, 150);   // the worker takes the edit before the save, as above
                ask("save.quick", "1");
                CHECK(f.until([&] { return f.data("live.message") == "Saved \"Fresh\" to Zipped Pack"; }, 20000), "Ctrl+S on the pack's Fresh said \"%s\"",
                      f.data("live.message").c_str());
                const std::vector<uint8_t> saved = bytesOf(zipPath);
                CHECK(!saved.empty() && sha(saved) != sha(was), "Ctrl+S left Zipped.synpack as it was (%zu bytes)", saved.size());
                std::vector<synp::zip::Entry> entries;
                std::string index;
                CHECK(synp::zip::read(saved, entries), "Zipped.synpack does not read after the save");
                for (auto& e : entries)
                    if (e.name == "zipped/index.json" || e.name == "index.json") index.assign(e.data.begin(), e.data.end());
                CHECK(index.find("Two.synp") != npos && index.find("Sub/One.synp") != npos, "the pack's index.json lists \"%s\"", index.substr(0, 300).c_str());
                f.set("browse.perf", 2);
                CHECK(f.until([&] { return f.is("perf.bank", 1) && f.get("perf.volume") != volume; }), "the pack's second patch did not load");
                f.set("browse.perf", 1);
                CHECK(f.until([&] { return f.data("perf.user.name") == "Fresh" && f.get("perf.volume") == volume; }), "the pack read again holds volume %g, not %g",
                      f.get("perf.volume"), volume);
                // a drop on a Category row of the Filters column: the patch's own category byte, written into the pack file
                // through the library too. The row of Two.synp, the one saved (the browser folds Sub's two, the same sound)
                const double all = f.get("browse.all");
                f.set("browse.all", 0);
                f.st->setData("live.browse.filter", "");
                f.set("browse.bank", mine);
                int two = 0;
                // (a row's fields: rowOf counts from 0, fieldOf from 1; the name is the fourth, the category the fifth, the bank the sixth)
                CHECK(f.until([&] { return (two = rowOf(f, "live.browse.rows", "Zipped Pack", 5)) > 0 && fieldOf(f, "live.browse.rows", two, 4) == "Fresh"; }),
                      "the pack's browser rows: %s", f.data("live.browse.rows").c_str());
                const std::string had = fieldOf(f, "live.browse.rows", two, 5), want = had == "Guitar" ? "Organ" : "Guitar";
                f.st->setData("live.browse.drop", std::string(want == "Guitar" ? "c:6" : "c:5") + "\t\t\t" + std::to_string(two));
                std::string said;   // the status line clears itself after five seconds: what it said last
                CHECK(f.until([&] {
                          if (const std::string m = f.data("live.message"); !m.empty()) said = m;
                          return said == "\"Fresh\" is now " + want;
                      }, 20000),
                      "the drop on %s said \"%s\"", want.c_str(), said.c_str());
                const std::vector<uint8_t> recategorized = bytesOf(zipPath);
                CHECK(sha(recategorized) != sha(saved), "the drop on %s left Zipped.synpack as it was", want.c_str());
                CHECK(f.until([&] { const int r = rowOf(f, "live.browse.rows", "Zipped Pack", 5); return r > 0 && fieldOf(f, "live.browse.rows", r, 5) == want; }),
                      "after the drop the pack's rows are %s", f.data("live.browse.rows").c_str());
                f.set("browse.all", all);
                // undo, through the library FSVR has open (one per folder in a process): the pack file as it was, byte for
                // byte, after the drop, the save and then Make It Mine, a third party's again for the catalog's checks below
                synp::LibraryConfig same;
                same.userData = lib.parent_path().u8string();
                std::string err;
                const std::shared_ptr<synp::Library> open = synp::Library::open(same, err);
                CHECK(open != nullptr, "the library FSVR has open did not open: %s", err.c_str());
                if (open) {
                    for (const std::vector<uint8_t>* back : {&saved, &was, &theirs}) {
                        synp::json::Value u = synp::json::Value::object();
                        u.set("op", synp::json::Value::string("undo"));
                        const synp::json::Value a = open->callNow(std::move(u));
                        CHECK(a.get("ok") != nullptr, "undo answered %s", synp::json::stringify(a).c_str());
                        CHECK(sha(bytesOf(zipPath)) == sha(*back), "undo %s left Zipped.synpack with SHA-256 %s, not the %s it had",
                              back == &saved ? "of the drop" : back == &was ? "of the save" : "of Make It Mine",
                              sha(bytesOf(zipPath)).c_str(), sha(*back).c_str());
                    }
                    synp::json::Value q = synp::json::Value::object();
                    q.set("op", synp::json::Value::string("packs"));
                    const synp::json::Value packs = open->callNow(std::move(q));
                    std::string seen = "nothing";
                    if (const synp::json::Value* ok = packs.get("ok"))
                        if (const synp::json::Value* list = ok->get("packs"))
                            for (auto& one : list->items)
                                if (const synp::json::Value* id = one.get("id"); id && id->str() == "zipped") {
                                    const synp::json::Value *w = one.get("writable"), *why = one.get("reason");
                                    seen = std::string(w && w->b ? "writable" : "read only") + ", reason " + (why ? why->str() : "none");
                                }
                    CHECK(seen == "read only, reason owner", "after the undos the library lists the pack as %s", seen.c_str());
                }
                // and FSVR, at its next look at the folder, a third party's pack again, among the read-only banks
                CHECK(f.until([&] { return f.data("live.bank.kind").find("Zipped Pack\t7\n") != npos; }, 8000), "after the undos FSVR lists the banks as %s",
                      f.data("live.bank.kind").c_str());
                f.set("browse.perf", 0);
                f.set("perf.bank", 0);
            }
            // A bank chosen in the Banks column (a press or a key, which the list writes to live.bank.chosen) plays its
            // first patch once its rows come: a bank of one sound is heard at once. A bank opened otherwise (a session,
            // the processor, the param alone as here) loads nothing.
            {
                f.set("perf.bank", 0);
                f.set("perf.program", 0);
                CHECK(f.until([&] { return f.data("perf.name") == "Zap !"; }), "A001 did not load (\"%s\")", f.data("perf.name").c_str());
                const int unit = row("bank.list", "Unit2");
                f.set("browse.bank", unit);
                std::string first;   // the name of the bank's first row
                CHECK(f.until([&] {
                          const std::string rows = f.data("live.browse.rows");
                          std::vector<std::string> cells;
                          for (size_t c = 0, e = std::min(rows.find('\n'), rows.size()); c <= e && !rows.empty();) {
                              const size_t t = std::min(rows.find('\t', c), e);
                              cells.push_back(rows.substr(c, t - c));
                              c = t + 1;
                          }
                          first = cells.size() > 5 && cells[5] == "Unit2" ? cells[3] : "";
                          return !first.empty();
                      }), "Unit2's rows did not come");
                f.until([] { return false; }, 500);
                CHECK(f.data("perf.name") == "Zap !", "opening Unit2 by its param alone loaded \"%s\"", f.data("perf.name").c_str());
                f.st->setData("live.bank.chosen", std::to_string(unit) + "\t1");
                CHECK(f.until([&] { return f.data("perf.user.name") == first && f.is("browse.row", 1); }), "choosing Unit2 played \"%s\" (row %g), not its first, \"%s\"",
                      f.data("perf.name").c_str(), f.get("browse.row"), first.c_str());
            }
            // A bank's view lists all it holds: a group's two variants are two rows, where synp folds them into the group's
            // row unless asked not to, and the browser has no way to open a group. A search of every bank still folds them.
            {
                auto grouped = [&](const fs::path& from, bool primary) {   // the file in the group "pair", a sound of its own (its own uid)
                    std::ifstream in(from, std::ios::binary);
                    synp::Patch p;
                    std::string err;
                    CHECK(synp::read(std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), {}), p, err), "%s does not read: %s", from.u8string().c_str(), err.c_str());
                    p.meta.set("group", synp::json::Value::string("pair"));
                    p.meta.set("primary", synp::json::Value::boolean(primary));
                    p.meta.set("uid", synp::json::Value::string(synp::newUid()));
                    return synp::write(p);
                };
                const fs::path pair = lib / "Pair";
                fs::create_directories(pair, ec);
                writeBytes(pair / "Fresh.synp", grouped(bank / "Fresh.synp", true));
                writeBytes(pair / "Renamed.synp", grouped(bank / "001 Renamed.synp", false));
                CHECK(f.until([&] { return row("bank.list", "Pair") > 0; }, 4000), "the folder Pair is no bank");
                f.set("browse.bank", row("bank.list", "Pair"));
                CHECK(f.until([&] { return f.data("live.info.bank") == "Pair" && f.lines("live.browse.rows") == 2; }), "the bank Pair lists %d rows of its group's 2 variants",
                      f.lines("live.browse.rows"));
                fs::remove_all(pair, ec);
                f.set("browse.bank", 0);
                CHECK(f.until([&] { return row("bank.list", "Pair") == 0; }, 4000), "the folder Pair stayed");
            }

            // Ratings kept by FSVR before, in Ratings.json by the bytes, are read once into library-state.json by the items' keys.
            fsvr::PatchFile loosePatch;
            CHECK(patchFile(bank / "V001 Loose.synp", loosePatch), "no V001 Loose.synp");
            uint64_t h = 1469598103934665603ull;
            for (uint8_t b : loosePatch.syx) h = (h ^ b) * 1099511628211ull;
            char old[64];
            std::snprintf(old, sizeof old, "{\"v%016llx\": 2}\n", (unsigned long long)h);
            fs::remove(tmp / "library-state.json", ec);
            writeBytes(tmp / "Ratings.json", std::vector<uint8_t>(old, old + std::strlen(old)));

            // Another instance reads the same folders.
            Rig g;
            CHECK(rowOf(g, "bank.list", "Unit2") > 0 && rowOf(g, "bank.list", "Old") > 0 && g.lines("perf.user.list") == f.lines("perf.user.list"),
                  "a second instance lists %d performances, the first %d", g.lines("perf.user.list"), f.lines("perf.user.list"));
            auto ratedInState = [&](const std::string& uid, int stars) {   // the item's rating in library-state.json
                const std::string s = stateText();
                const size_t at = s.find("\"u:" + uid);
                return at != npos && s.find("\"rating\": " + std::to_string(stars), at) < s.find('}', at);
            };
            CHECK(g.until([&] { return ratedInState(loosePatch.meta.uid, 2); }), "Ratings.json was not read into library-state.json (%s)", stateText().c_str());

            // The catalog: every bank a pack of the patch library's tables, its items by the keys the ratings use, their
            // entries, tags and words.
            {
                const fs::path cat = tmp / "catalog.sqlite";
                // The first column of the first row, as text; "?" when the query fails. The file is open only meanwhile,
                // so an instance can put a new catalog in its place.
                auto one = [&](const std::string& sql) {
                    std::string out = "?";
                    sqlite3* db = nullptr;
                    sqlite3_stmt* s = nullptr;
                    if (fs::exists(cat) && sqlite3_open_v2(cat.u8string().c_str(), &db, SQLITE_OPEN_READONLY, nullptr) == SQLITE_OK &&
                        sqlite3_prepare_v2(db, sql.c_str(), -1, &s, nullptr) == SQLITE_OK) {
                        out.clear();
                        if (sqlite3_step(s) == SQLITE_ROW && sqlite3_column_text(s, 0)) out = (const char*)sqlite3_column_text(s, 0);
                    }
                    sqlite3_finalize(s);
                    sqlite3_close(db);
                    return out;
                };
                // one made after the undos of Zipped.synpack above: an instance may have made one of the pack as it stood before them
                const fs::file_time_type undone = fs::last_write_time(lib / "Zipped.synpack", ec);
                CHECK(g.until([&] { return fs::last_write_time(cat, ec) > undone && one("SELECT count(*) FROM packs WHERE slug = 'zipped'") == "1"; }, 10000),
                      "no catalog.sqlite of the library as it is (%s)", g.data("live.message").c_str());
                std::string got;
                CHECK(one("SELECT value FROM meta WHERE key = 'schema'") == "5" && one("SELECT value FROM meta WHERE key = 'builder'").rfind("FSVR ", 0) == 0,
                      "the catalog's meta says schema %s, builder %s", one("SELECT value FROM meta WHERE key = 'schema'").c_str(), one("SELECT value FROM meta WHERE key = 'builder'").c_str());
                CHECK((got = one("SELECT id || ' ' || root || ' ' || owner || ' ' || flags || ' ' || writable || ' ' || items FROM packs WHERE slug = 'yamaha-fs1r'")) == "1 packs yamaha 1 0 1883",
                      "the factory set's pack: %s", got.c_str());
                CHECK((got = one("SELECT root || ' ' || owner || ' ' || flags || ' ' || writable || ' ' || title FROM packs WHERE path = 'Unit2'")) == "user own 2 1 Unit2",
                      "a folder's pack: %s", got.c_str());
                CHECK((got = one("SELECT root || ' ' || writable || ' ' || title || ' ' || slug FROM packs WHERE path = 'Zipped.synpack'")) == "added 0 Zipped Pack zipped",
                      "a .synpack's pack: %s", got.c_str());
                CHECK((got = one("SELECT group_concat(f.path || '@' || f.section || '@' || f.format, ',') FROM files f JOIN packs p ON p.id = f.pack WHERE p.slug = 'zipped'")) ==
                          "Two.synp@@synp,Sub/One.synp@Sub@synp,Sub/Three.synp@Sub@synp",
                      "the .synpack's files: %s", got.c_str());
                const std::string renamed = "u:" + tagged.meta.uid;
                CHECK((got = one("SELECT name || '|' || kind || '|' || synth || '|' || category || '|' || category_native || '|' || creators || '|' || (entry IS NULL) FROM items WHERE key = '" + renamed + "'")) ==
                          "Renamed|performance|fs1r|Bass|Ba|A Tester|1",
                      "a performance's patch file: %s", got.c_str());
                fsvr::PatchFile now;   // the voices of the parts it plays, as its file lists them
                CHECK(patchFile(bank / "001 Renamed.synp", now), "no 001 Renamed.synp");
                std::string parts;
                if (const synp::json::Value* c = now.file.meta.get("contents"))
                    for (auto& e : c->items) parts += (parts.empty() ? "" : ",") + synp::json::numberText(e.get("part") ? e.get("part")->n : 0);
                CHECK(!parts.empty() && (got = one("SELECT group_concat(e.program, ',' ORDER BY e.id) FROM items e JOIN items p ON p.id = e.parent WHERE p.key = '" + renamed +
                                                   "' AND e.kind = 'voice' AND e.key = '" + renamed + "/' || e.entry")) == parts,
                      "the voices its parts play: %s, where its file lists parts %s", got.c_str(), parts.c_str());
                // The part each plays too (catalog schema 3), which makes the file one sound: none of its voices is a
                // program of its own.
                CHECK((got = one("SELECT group_concat(e.part, ',' ORDER BY e.id) FROM items e JOIN items p ON p.id = e.parent WHERE p.key = '" + renamed +
                                 "' AND e.kind = 'voice' AND e.key = '" + renamed + "/' || e.entry")) == parts,
                      "the parts its voices play: %s, where its file lists parts %s", got.c_str(), parts.c_str());
                CHECK((got = one("SELECT count(*) FROM items WHERE part IS NOT NULL AND pack = 1")) == "0", "%s entries of the factory set carry a part", got.c_str());
                CHECK((got = one("SELECT group_concat(t.key || '=' || t.value, ',') FROM tags t JOIN items i ON i.id = t.item WHERE i.key = '" + renamed + "' AND t.source = 'creator'")) == "=Live,=Bass",
                      "its creator's tags: %s", got.c_str());
                // Each patch's content hash: a file's as it is, a .synp in a .synpack's and a patch exploded in it alike.
                std::string content;
                {
                    std::ifstream in(bank / "001 Renamed.synp", std::ios::binary);
                    synp::fileContent(std::vector<uint8_t>((std::istreambuf_iterator<char>(in)), {}), content);
                }
                CHECK(!content.empty() && (got = one("SELECT f.content FROM files f JOIN items i ON i.file = f.id WHERE i.key = '" + renamed + "'")) == content,
                      "its file's content in the catalog is %s, the file's %s", got.c_str(), content.c_str());
                CHECK((got = one("SELECT count(DISTINCT content) || ' ' || count(content) FROM files f JOIN packs p ON p.id = f.pack WHERE p.slug = 'zipped'")) == "1 3",
                      "the .synpack's three copies of one patch have %s contents", got.c_str());
                CHECK((got = one("SELECT i.name FROM items_fts JOIN items i ON i.id = items_fts.rowid WHERE items_fts MATCH 'renam* tester* unit*'")) == "Renamed",
                      "a search by its name, creator and pack found \"%s\"", got.c_str());
                CHECK((got = one("SELECT kind || ' ' || (entry IS NULL) || ' ' || (SELECT group_concat(e.key, ',') FROM items e WHERE e.parent = i.id) FROM items i WHERE key = 'u:" + loosePatch.meta.uid + "'")) ==
                          "voice 1 u:" + loosePatch.meta.uid + "/0",
                      "a voice's patch file, which lists the voice as its one entry: %s", got.c_str());
                CHECK((got = one("SELECT substr(key, 1, 2) || ' ' || kind || ' ' || program FROM items WHERE pack = 1 AND entry = 0")) == "h: performance 1",
                      "the factory set's first entry: %s", got.c_str());
                CHECK((got = one("SELECT (SELECT count(*) FROM items WHERE id / 16777216 != pack OR file / 16777216 != pack OR parent / 16777216 != pack) + "
                                 "(SELECT count(*) FROM files WHERE id / 16777216 != pack) + (SELECT count(*) FROM items WHERE key IS NULL)")) == "0",
                      "%s items or files out of their pack's range of ids, or with no key", got.c_str());
                // The catalog of a library carries the stamp of what it was made of, which is how an instance knows to leave it.
                fsvr::Library l;
                l.dir = lib.u8string();
                l.rescan(true);
                const fsvr::CatalogSource from{nullptr, &l, "check_plugin"};
                std::string err;
                const fs::path made = tmp / "made.sqlite";
                CHECK(fsvr::writeCatalog(made.u8string(), from, err) && synp::catalogStampAt(made.u8string()) == fsvr::catalogStamp(from) && !fsvr::catalogStamp(from).empty(),
                      "a catalog made of a library does not carry its stamp (%s)", err.c_str());
                CHECK(fsvr::writeCatalog(made.u8string(), from, err), "a catalog was not made over the one there (%s)", err.c_str());

                // An edit that changes nothing writes nothing; one that changes something writes the file.
                const fs::path renamedFile = bank / "001 Renamed.synp";
                const int k = l.bankOf(bank.u8string());
                int at = -1;
                for (size_t n = 0; k >= 0 && n < l.banks[(size_t)k].files.size(); ++n)
                    if (fs::u8path(l.banks[(size_t)k].files[n].path).filename() == renamedFile.filename()) at = (int)n;
                const fsvr::Library::FileRead r = at >= 0 ? l.fileRead(l.banks[(size_t)k].files[(size_t)at].path) : fsvr::Library::FileRead{};
                CHECK(r.file != nullptr, "the library has no 001 Renamed.synp");
                if (r.file) {
                    const auto when = fs::last_write_time(renamedFile);
                    fsvr::Meta meta = r.file->meta;
                    CHECK(l.setMeta(k, at, meta, err) && fs::last_write_time(renamedFile) == when, "an edit that changed nothing wrote the file (%s)", err.c_str());
                    meta.description = "Hold two chords";
                    fsvr::PatchFile edited;
                    CHECK(l.setMeta(k, at, meta, err) && fs::last_write_time(renamedFile) != when && patchFile(renamedFile, edited) &&
                              edited.meta.description == "Hold two chords" && edited.file.text("modified") == fsvr::today(),
                          "an edit did not write the file (%s)", err.c_str());
                }
            }
        }
        env("FSVR_LIBRARY_FORMAT", "syx");
        env("FSVR_LIBRARY", (tmp / "Library").u8string());
    }

    // ---- the browser on the patch library (synp's spec/browse.md): the library's search over the bank and view chosen,
    // the arrows through the view a patch was picked from and else its bank, stars, marks, junk, the filters, Similar, and the
    // quick list under the LCD.
    {
        Rig b;
        const auto npos = std::string::npos;
        const char* kRows = "live.browse.rows";
        // A row's field: n, star, mark (8 junk), name, category, bank, code.
        auto cell = [&](const char* key, int row, int field) {
            std::string line = b.data(key);
            for (int k = 1; k < row && line.find('\n') != npos; ++k) line = line.substr(line.find('\n') + 1);
            line = line.substr(0, line.find('\n'));
            for (int k = 0; k < field; ++k) line = line.find('\t') == npos ? std::string() : line.substr(line.find('\t') + 1);
            return line.substr(0, line.find('\t'));
        };
        auto named = [&](const char* key, const std::string& name) { return rowOf(b, key, name, 3); };
        auto coded = [&](const std::string& code) { return rowOf(b, kRows, code, 6); };   // A004 and C042 are both Acid King
        auto search = [&](const std::string& text) { b.st->setData("live.browse.filter", text); };
        auto menu = [&](int row, const char* request) {   // the row's right-click menu: the list's index, then its cells
            b.st->setData("browse.context", std::to_string(row - 1) + "\t" + std::to_string(row) + "\t" + cell(kRows, row, 1));
            b.st->setData("browse.request", request);
        };
        b.set("browse.all", 0);
        b.set("browse.bank", 0);
        b.set("browse.category", 0);
        CHECK(b.until([&] { return b.lines(kRows) == 384; }, 20000), "the factory bank lists %d performances, not 384 (%s)", b.lines(kRows),
              b.data("live.browse.status").c_str());
        CHECK(b.data("live.browse.status") == "384 performances", "the status reads \"%s\"", b.data("live.browse.status").c_str());
        // The search is the library's: words, in any case; a row picked loads, and the arrows then walk that view.
        search("shaman");
        CHECK(b.until([&] { return b.lines(kRows) == 1 && named(kRows, "Shaman") == 1; }), "\"shaman\" listed %d rows (%s)", b.lines(kRows), b.data(kRows).c_str());
        b.set("browse.row", 1);
        CHECK(b.until([&] { return b.data("perf.name") == "Shaman" && b.data("live.lcd.place") == "1 of 1"; }), "the row loaded \"%s\", placed \"%s\"",
              b.data("perf.name").c_str(), b.data("live.lcd.place").c_str());
        CHECK(b.is("browse.can_prev", 0) && b.is("browse.can_next", 0), "the arrows are live at either end of a one-row view");
        search("");
        CHECK(b.until([&] { return b.lines(kRows) == 384 && b.is("browse.row", 2); }), "Shaman is not lit as row 2 of 384 (row %g)", b.get("browse.row"));
        b.set("browse.row", 3);
        CHECK(b.until([&] { return b.data("perf.name") == "Nightmare" && b.data("live.lcd.place") == "3 of 384"; }), "row 3 loaded \"%s\", placed \"%s\"",
              b.data("perf.name").c_str(), b.data("live.lcd.place").c_str());
        b.st->setData("live.browse.step", "1");
        CHECK(b.until([&] { return b.data("perf.name") == "Acid King" && b.data("live.lcd.place") == "4 of 384" && b.is("browse.row", 4); }),
              "Next loaded \"%s\", placed \"%s\"", b.data("perf.name").c_str(), b.data("live.lcd.place").c_str());
        b.st->setData("live.browse.step", "-1");
        CHECK(b.until([&] { return b.data("perf.name") == "Nightmare"; }), "Previous loaded \"%s\"", b.data("perf.name").c_str());
        // Picked from a search that no longer holds it, the patch steps through its bank.
        search("nightmare");
        CHECK(b.until([&] { return b.lines(kRows) >= 1 && named(kRows, "Nightmare") >= 1; }), "\"nightmare\" did not list Nightmare");
        b.set("browse.row", named(kRows, "Nightmare"));
        b.until([] { return false; }, 300);
        search("shaman");
        b.until([&] { return named(kRows, "Shaman") == 1; });
        b.st->setData("live.browse.step", "1");
        CHECK(b.until([&] { return b.data("perf.name") != "Nightmare"; }), "Next out of a one-row view did nothing");
        search("");
        b.until([&] { return b.lines(kRows) == 384; });
        b.until([] { return false; }, 300);
        b.st->setData("live.browse.step", "1");
        CHECK(b.until([&] { return b.data("perf.name") == "Acid King"; }), "Next outside its view stepped to \"%s\", not the bank's next", b.data("perf.name").c_str());

        // Analyse Sound on a row: Acid King played as the probe and measured, its result kept in analysis.json beside the
        // library by its sysex's key, and its tags the library's then (the adapter gives them to the factory's bank, read
        // again as the store changed): Dark. Asked again, it is analysed already; Analyse Again measures it again.
        {
            auto count = [&](const std::string& id) {   // a Filters row's count, -1 for no such row
                const std::string d = b.data("live.browse.filters");
                for (size_t p = 0; p < d.size();) {
                    const size_t e = std::min(d.find('\n', p), d.size());
                    if (d.compare(p, id.size() + 1, id + "\t") == 0) {
                        size_t a = p;
                        for (int f = 0; f < 4; ++f) a = d.find('\t', a) + 1;
                        return std::atoi(d.c_str() + a);
                    }
                    p = e + 1;
                }
                return -1;
            };
            CHECK(count("f:6") == 0, "the factory has %d Dark performances before any analysis", count("f:6"));
            b.st->setData("live.message", "");
            menu(coded("A004"), "analyse");
            CHECK(b.until([&] { return b.data("live.message").rfind("Analysed 1 sound of \"Acid King\": 0 Bright, 1 Dark", 0) == 0; }, 20000),
                  "Analyse Sound said \"%s\"", b.data("live.message").c_str());
            const std::string kept = [&] {
                std::ifstream in(tmp / "analysis.json", std::ios::binary);
                return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            }();
            CHECK(kept.find("\"renderer\": \"fsvr probe C4\"") != npos && kept.find("\"centroidHz\"") != npos && kept.find("\"character:Dark\"") != npos,
                  "analysis.json holds %s", kept.c_str());
            CHECK(b.until([&] { return count("f:6") == 1; }, 10000), "the Dark filter counts %d performances after the analysis", count("f:6"));
            b.st->setData("live.message", "");
            menu(coded("A004"), "analyse");
            CHECK(b.until([&] { return b.data("live.message") == "Every sound in \"Acid King\" is analysed already (Analyse Again measures them again)"; }),
                  "Analyse Sound again said \"%s\"", b.data("live.message").c_str());
            b.st->setData("live.message", "");
            menu(coded("A004"), "analyse_again");
            CHECK(b.until([&] { return b.data("live.message").rfind("Analysed 1 sound of \"Acid King\"", 0) == 0; }, 20000), "Analyse Again said \"%s\"",
                  b.data("live.message").c_str());

            // A patch file's generated tags (synp's library.md, section 4): what the adapter reads in its sysex, then its
            // meta.analysis's in a group the adapter gave none of. A .synp with no analysis has its feature: tags; one of
            // FS1x's packs, analysed by FS1x's renderer, shows FS1x's character: tags until FSVR's own analysis of it
            // exists, and FSVR's then, its feature: tags FSVR's from the first. Snow Decay, which nothing here has analysed
            // yet: FSVR measures it Bright (3,942 Hz, 14 ms on 2026-12-11), and the pack says Dark and Slow. First in a
            // folder, whose .synp FSVR writes its analysis into, then in a .synpack, whose result goes to analysis.json.
            {
                using synp::json::Value;
                auto features = [&] { return count("f:3") + count("f:4"); };   // mono and poly: FSVR gives a patch one
                b.set("perf.program", 4);
                CHECK(b.until([&] { return b.data("perf.name") == "Snow Decay"; }), "A005 did not load");
                const fs::path plain = tmp / "Library" / "Plain", exported = plain / "Snow Decay.synp", fs1x = tmp / "Library" / "FS1x Like";
                fs::create_directories(plain, ec);
                b.st->setData("live.message", "");
                b.st->setData("fsvr.export", exported.u8string());
                CHECK(b.until([&] { return b.data("live.message").rfind("Exported", 0) == 0 && fs::exists(exported); }), "Export Preset said \"%s\"",
                      b.data("live.message").c_str());
                CHECK(b.until([&] { return rowOf(b, "bank.list", "Plain") > 0; }, 8000), "the folder Plain is no bank");
                b.set("browse.bank", rowOf(b, "bank.list", "Plain"));
                CHECK(b.until([&] { return b.lines(kRows) == 1 && features() == 1; }, 8000), "a .synp with no analysis: %d rows, %d mono, %d poly", b.lines(kRows),
                      count("f:3"), count("f:4"));
                CHECK(count("f:5") + count("f:6") + count("f:7") + count("f:8") == 0, "a .synp with no analysis has character tags: %d Bright, %d Dark, %d Fast, %d Slow",
                      count("f:5"), count("f:6"), count("f:7"), count("f:8"));
                std::vector<uint8_t> bytes;
                { std::ifstream in(exported, std::ios::binary); bytes.assign(std::istreambuf_iterator<char>(in), {}); }
                synp::Patch patch;
                std::string err;
                CHECK(synp::read(bytes, patch, err), "the exported .synp does not read: %s", err.c_str());
                Value an = Value::object(), d = Value::object();   // as FS1x's packs carry it: its render's measures, and tags it took from them
                d.set("centroidHz", Value::number(250));
                d.set("attackMs", Value::number(180));
                an.set("version", Value::number(1));
                an.set("renderer", Value::string("pack render"));
                an.set("descriptors", d);
                an.set("tags", Value::strings({"character:Dark", "character:Slow", "feature:mono", "feature:poly"}));
                patch.meta.set("analysis", an);
                patch.meta.set("uid", Value::string(synp::newUid()));
                const std::string manifest = "{\n  \"schema\": 2,\n  \"id\": \"fs1x-like\",\n  \"title\": \"FS1x Like\"\n}\n";
                fs::create_directories(fs1x, ec);
                writeBytes(fs1x / "pack.json", std::vector<uint8_t>(manifest.begin(), manifest.end()));
                writeBytes(fs1x / "Snow Decay.synp", synp::write(patch));
                synp::Patch fs1xPatch = patch;   // as FS1x wrote it, for the .synpack below
                CHECK(b.until([&] { return rowOf(b, "bank.list", "FS1x Like") > 0; }, 8000), "the pack FS1x Like is no bank");
                b.set("browse.bank", rowOf(b, "bank.list", "FS1x Like"));
                CHECK(b.until([&] { return b.lines(kRows) == 1 && count("f:6") == 1 && count("f:8") == 1; }, 8000),
                      "FS1x's pack before FSVR's analysis: %d rows, %d Dark, %d Slow (its own tags)", b.lines(kRows), count("f:6"), count("f:8"));
                CHECK(count("f:5") == 0 && features() == 1, "FS1x's pack before FSVR's analysis: %d Bright, %d mono, %d poly (FSVR's features)", count("f:5"),
                      count("f:3"), count("f:4"));
                b.st->setData("live.message", "");
                menu(1, "analyse");
                CHECK(b.until([&] { return b.data("live.message").rfind("Analysed 1 sound of \"Snow Decay\": 1 Bright, 0 Dark", 0) == 0; }, 20000),
                      "Analyse Sound on FS1x's pack said \"%s\"", b.data("live.message").c_str());
                CHECK(b.until([&] { return count("f:5") == 1 && count("f:6") == 0 && count("f:8") == 0; }, 10000),
                      "FS1x's pack after FSVR's analysis: %d Bright, %d Dark, %d Slow", count("f:5"), count("f:6"), count("f:8"));
                CHECK(features() == 1, "FS1x's pack after FSVR's analysis: %d mono, %d poly", count("f:3"), count("f:4"));
                {   // a writable folder's .synp keeps FSVR's analysis in its own meta.analysis, in FS1x's place
                    std::ifstream in(fs1x / "Snow Decay.synp", std::ios::binary);
                    bytes.assign(std::istreambuf_iterator<char>(in), {});
                }
                const Value* renderer = synp::read(bytes, patch, err) && patch.meta.get("analysis") ? patch.meta.get("analysis")->get("renderer") : nullptr;
                CHECK(renderer && renderer->str() == fsvr::analysis::kRenderer, "FS1x's pack's .synp after FSVR's analysis: its renderer is \"%s\"",
                      renderer ? renderer->str().c_str() : "");

                // The same patch in a .synpack, as FS1x's packs come (synp c0b4b08): its rows are its index.json's, and the
                // adapter reads its patches as it does a folder's, so its feature: tags are FSVR's from the first and its
                // index's character: tags (FS1x's) show until FSVR has analysed it. A pack file is not written: FSVR's
                // result goes into analysis.json, and its tags show then. synp's own export makes the pack, with its
                // index, from a folder holding the patch as FS1x wrote it; that library has no adapter, as FS1x's has none.
                auto analyses = [&] {   // analysis.json's results
                    std::ifstream in(tmp / "analysis.json", std::ios::binary);
                    const std::string s((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    int n = 0;
                    for (size_t at = s.find("\"renderer\""); at != npos; at = s.find("\"renderer\"", at + 1)) ++n;
                    return n;
                };
                const fs::path xsrc = tmp / "xlib" / "src", packed = tmp / "Library" / "FS1x Packed.synpack";
                fs::create_directories(xsrc / "FS1x Packed", ec);
                const std::string packedManifest = "{\n  \"schema\": 2,\n  \"id\": \"fs1x-packed\",\n  \"title\": \"FS1x Packed\"\n}\n";
                writeBytes(xsrc / "FS1x Packed" / "pack.json", std::vector<uint8_t>(packedManifest.begin(), packedManifest.end()));
                fs1xPatch.meta.set("uid", Value::string(synp::newUid()));
                writeBytes(xsrc / "FS1x Packed" / "Snow Decay.synp", synp::write(fs1xPatch));
                std::vector<uint8_t> zipped;
                std::string xerr;
                {
                    synp::LibraryConfig xc;
                    xc.userData = (tmp / "xlib" / "data").u8string();
                    xc.watch = 0;
                    synp::LibrarySource xs;
                    xs.id = "x";
                    xs.path = xsrc.u8string();
                    xc.sources = {xs};
                    if (const auto xl = synp::Library::open(xc, xerr)) {
                        Value ask = Value::object();
                        ask.set("op", Value::string("export"));
                        ask.set("pack", Value::string("x/fs1x-packed"));
                        ask.set("to", Value::string("synpack"));
                        const Value got = xl->callNow(ask);
                        const Value* ok = got.get("ok");
                        if (ok && ok->get("bytes")) zipped = ok->get("bytes")->bytes;
                        else xerr = synp::json::stringify(got, 0);
                    }
                }
                CHECK(!zipped.empty(), "synp's export of FS1x Packed: %s", xerr.c_str());
                const int analysedBefore = analyses();
                writeBytes(packed, zipped);
                CHECK(b.until([&] { return rowOf(b, "bank.list", "FS1x Packed") > 0; }, 8000), "the pack file FS1x Packed is no bank");
                b.set("browse.bank", rowOf(b, "bank.list", "FS1x Packed"));
                CHECK(b.until([&] { return b.lines(kRows) == 1 && count("f:6") == 1 && count("f:8") == 1; }, 8000),
                      "FS1x's .synpack before FSVR's analysis: %d rows, %d Dark, %d Slow (its index's tags)", b.lines(kRows), count("f:6"), count("f:8"));
                CHECK(count("f:5") == 0 && features() == 1, "FS1x's .synpack before FSVR's analysis: %d Bright, %d mono, %d poly (FSVR's features, not the index's two)",
                      count("f:5"), count("f:3"), count("f:4"));
                b.st->setData("live.message", "");
                menu(1, "analyse");
                CHECK(b.until([&] { return b.data("live.message").rfind("Analysed 1 sound of \"Snow Decay\": 1 Bright, 0 Dark", 0) == 0; }, 20000),
                      "Analyse Sound on FS1x's .synpack said \"%s\"", b.data("live.message").c_str());
                CHECK(b.until([&] { return count("f:5") == 1 && count("f:6") == 0 && count("f:8") == 0; }, 10000),
                      "FS1x's .synpack after FSVR's analysis: %d Bright, %d Dark, %d Slow", count("f:5"), count("f:6"), count("f:8"));
                CHECK(features() == 1, "FS1x's .synpack after FSVR's analysis: %d mono, %d poly", count("f:3"), count("f:4"));
                {
                    std::ifstream in(packed, std::ios::binary);
                    bytes.assign(std::istreambuf_iterator<char>(in), {});
                }
                CHECK(bytes == zipped, "FSVR's analysis wrote into FS1x Packed.synpack");
                CHECK(analyses() == analysedBefore + 1, "analysis.json holds %d results after the .synpack's analysis, %d before", analyses(), analysedBefore);
                fs::remove_all(plain, ec);
                fs::remove_all(fs1x, ec);
                fs::remove(packed, ec);
                fs::remove_all(tmp / "xlib", ec);
                b.set("browse.bank", 0);
                CHECK(b.until([&] { return rowOf(b, "bank.list", "Plain") == 0 && rowOf(b, "bank.list", "FS1x Like") == 0 && rowOf(b, "bank.list", "FS1x Packed") == 0 &&
                                           b.lines(kRows) == 384; }, 8000),
                      "Plain, FS1x Like and FS1x Packed stay, %d rows", b.lines(kRows));
            }
            // The measures alone: a 1 kHz sine's centroid among the bands around it; a step starts at once, a 100 ms
            // ramp (in amplitude) reaches 3 dB under its top at about 71 ms; and the tags at the thresholds' edges.
            std::vector<float> sine(48000), step(48000, 0.f), ramp(48000);
            for (size_t i = 0; i < sine.size(); ++i) sine[i] = 0.5f * (float)std::sin(2 * 3.14159265358979 * 1000 * (double)i / 48000);
            for (size_t i = 4800; i < step.size(); ++i) step[i] = sine[i];
            for (size_t i = 0; i < ramp.size(); ++i) ramp[i] = sine[i] * (float)std::min(1.0, (double)i / 4800);
            const double centroid = fsvr::analysis::centroidOf(sine);
            const int stepAttack = fsvr::analysis::attackOf(step), rampAttack = fsvr::analysis::attackOf(ramp);
            CHECK(centroid > 800 && centroid < 1200 && stepAttack <= 1 && rampAttack >= 65 && rampAttack <= 75,
                  "a 1 kHz sine's centroid is %.0f Hz; a step's attack %d ms, a 100 ms ramp's %d ms", centroid, stepAttack, rampAttack);
            const auto tags = [](double hz, int ms) {
                std::string s;
                for (auto& t : fsvr::analysis::tagsOf(hz, ms)) s += (s.empty() ? "" : " ") + t;
                return s;
            };
            CHECK(tags(1000, 1) == "character:Bright character:Fast" && tags(999, 2) == "" && tags(300, 50) == "character:Dark character:Slow" &&
                      tags(301, 49) == "" && tags(0, 0) == "character:Fast",
                  "the tags at the edges are \"%s\", \"%s\", \"%s\", \"%s\", \"%s\"", tags(1000, 1).c_str(), tags(999, 2).c_str(), tags(300, 50).c_str(),
                  tags(301, 49).c_str(), tags(0, 0).c_str());
            const fsvr::analysis::Character quiet = fsvr::analysis::measure(std::vector<float>(48000, 0.f));
            CHECK(quiet.silent && quiet.tags.empty(), "silence is measured as %d Hz, %d ms", quiet.centroidHz, quiet.attackMs);
        }

        // A star from the row's cell, kept by the library: the Starred view lists it.
        const int acid = coded("A004");
        b.st->setData("live.browse.star.click", std::to_string(acid) + "\t1\t1");
        CHECK(b.until([&] { return cell(kRows, acid, 1) == "1"; }), "the star did not light (\"%s\")", cell(kRows, acid, 1).c_str());
        // A session from before the Filters column kept Starred as its view (browse.category 30): it opens on Starred.
        b.set("browse.category", 30);
        CHECK(b.until([&] { return b.is("browse.show", 1) && b.is("browse.category", 0) && b.lines(kRows) == 1 && named(kRows, "Acid King") == 1; }),
              "category 30 became marks %g, category %g, %d rows", b.get("browse.show"), b.get("browse.category"), b.lines(kRows));
        // The Filters column's rows: each mark with how many of the view hold it, the one chosen lit
        auto filterCell = [&](const std::string& id, int field) {   // a field of the row of that id in live.browse.filters
            const std::string d = b.data("live.browse.filters");
            for (size_t p = 0; p < d.size();) {
                const size_t e = std::min(d.find('\n', p), d.size());
                if (d.compare(p, id.size() + 1, id + "\t") == 0) {
                    size_t a = p;
                    for (int f = 0; f < field && a < e; ++f) a = d.find('\t', a) + 1;
                    return d.substr(a, std::min(d.find('\t', a), e) - a);
                }
                p = e + 1;
            }
            return std::string("(none)");
        };
        CHECK(b.until([&] { return filterCell("s:1", 1) == "2" && filterCell("s:1", 4) == "1" && filterCell("s:0", 4) == "384"; }),
              "Starred's row has lamp %s, count %s; All's count %s", filterCell("s:1", 1).c_str(), filterCell("s:1", 4).c_str(), filterCell("s:0", 4).c_str());
        CHECK(filterCell("s:3", 3) == "Orange" && filterCell("s:3", 5) == "dim" && filterCell("h:0", 5) == "h", "Orange's row is \"%s\", \"%s\"",
              filterCell("s:3", 3).c_str(), filterCell("s:3", 5).c_str());
        // a press on a row, by its id: All again
        b.st->setData("live.browse.filter.click", "s:0\t1\t1");
        CHECK(b.until([&] { return b.is("browse.show", 0) && b.lines(kRows) == 384; }), "All left marks %g, %d rows", b.get("browse.show"), b.lines(kRows));
        // A mark from the menu, and its view.
        menu(acid, "mark.4");
        CHECK(b.until([&] { return cell(kRows, acid, 2) == "4"; }), "Mark Green left the mark \"%s\"", cell(kRows, acid, 2).c_str());
        b.set("browse.show", 5);
        CHECK(b.until([&] { return b.lines(kRows) == 1 && named(kRows, "Acid King") == 1; }), "Green lists %d rows", b.lines(kRows));
        b.set("browse.show", 0);
        b.until([&] { return b.lines(kRows) == 384; });
        // A category's view, and a library bank's rows by their U numbers.
        b.set("browse.category", 3);   // Piano
        CHECK(b.until([&] { return b.lines(kRows) > 0 && b.lines(kRows) < 384 && cell(kRows, 1, 4) == "Piano"; }), "the Piano view lists %d rows", b.lines(kRows));
        b.set("browse.category", 0);
        b.set("browse.bank", 1);   // Yamaha FS1R (Bonus)
        CHECK(b.until([&] { return b.lines(kRows) > 3 && cell(kRows, 1, 5) == "Yamaha FS1R (Bonus)"; }), "the Bonus bank lists %d rows", b.lines(kRows));
        CHECK(cell(kRows, 1, 6)[0] == 'U', "the Bonus bank's row is coded %s", cell(kRows, 1, 6).c_str());
        b.set("browse.bank", 0);
        b.until([&] { return b.lines(kRows) == 384; });
        // Junk is hidden but under Junk, where it is alone, with its own mark.
        menu(acid, "junk");
        CHECK(b.until([&] { return b.lines(kRows) == 383 && coded("A004") == 0; }), "junk left %d rows, A004 at row %d", b.lines(kRows), coded("A004"));
        b.set("browse.show", 9);
        CHECK(b.until([&] { return b.lines(kRows) == 1 && cell(kRows, coded("A004"), 2) == "8"; }), "Junk lists %d rows, not A004 as junk", b.lines(kRows));
        menu(coded("A004"), "unjunk");
        CHECK(b.until([&] { return b.lines(kRows) == 0; }), "Not Junk left %d rows in Junk", b.lines(kRows));
        b.set("browse.show", 0);
        CHECK(b.until([&] { return b.lines(kRows) == 384 && cell(kRows, coded("A004"), 2) == "4"; }), "Not Junk did not bring it back marked");

        // The filters: what the patches hold, read from their sysex, with how many of the view do.
        b.set("browse.f.fseq", 1);
        CHECK(b.until([&] { return b.lines(kRows) > 0 && b.lines(kRows) < 384 && b.data("live.browse.n.fseq") == std::to_string(b.lines(kRows)); }),
              "Has FSEQ listed %d rows, its count \"%s\"", b.lines(kRows), b.data("live.browse.n.fseq").c_str());
        b.set("browse.f.fseq", 0);
        b.set("browse.f.formant", 1);
        CHECK(b.until([&] { return b.lines(kRows) > 0 && b.lines(kRows) < 384; }), "Has Formant listed %d rows", b.lines(kRows));
        b.set("browse.f.formant", 0);
        b.until([&] { return b.lines(kRows) == 384; });
        // Similar: the patches most like one, it first; then the view again.
        menu(coded("A004"), "similar");
        CHECK(b.until([&] { return b.is("browse.similar", 1) && b.data("live.browse.similar") == "Acid King" && b.lines(kRows) >= 1 &&
                                   b.data("live.browse.status").find("like Acid King") != npos; }),
              "Similar to Acid King: %d rows, \"%s\"", b.lines(kRows), b.data("live.browse.status").c_str());
        b.st->setData("browse.request", "similar_off");
        CHECK(b.until([&] { return b.is("browse.similar", 0) && b.lines(kRows) == 384; }), "Similar did not let go");
        // The quick list: every bank, and a pick closes it.
        b.set("browse.quick", 1);
        search("nightmare");
        CHECK(b.until([&] { return named("live.quick.rows", "Nightmare") >= 1; }), "the quick list has no Nightmare (%s)", b.data("live.quick.rows").c_str());
        b.set("quick.row", named("live.quick.rows", "Nightmare"));
        CHECK(b.until([&] { return b.data("perf.name") == "Nightmare" && b.is("browse.quick", 0); }), "the quick pick loaded \"%s\", the form %g",
              b.data("perf.name").c_str(), b.get("browse.quick"));
        search("");
        menu(coded("A004"), "mark.0");
        menu(coded("A004"), "star");
        b.until([] { return false; }, 300);
    }

    // A rating (#41) is no longer shown or set, but one kept from before stays with its item: the library's next write
    // to the item, a star, leaves it in library-state.json.
    {
        const char* kRows = "live.browse.rows";
        auto stateNow = [&] {
            std::ifstream in(tmp / "library-state.json", std::ios::binary);
            return std::string((std::istreambuf_iterator<char>(in)), {});
        };
        auto read = [&](synp::State& s) {
            const std::string t = stateNow();
            std::string err;
            return s.read(std::vector<uint8_t>(t.begin(), t.end()), err);
        };
        auto starOf = [&](Rig& r, int n) {
            std::string line = r.data(kRows);
            for (int k = 1; k < n && line.find('\n') != std::string::npos; ++k) line = line.substr(line.find('\n') + 1);
            line = line.substr(0, line.find('\n'));
            line = line.find('\t') == std::string::npos ? std::string() : line.substr(line.find('\t') + 1);
            return line.substr(0, line.find('\t'));
        };
        auto factory = [&](Rig& r) {
            r.set("browse.all", 0);
            r.set("browse.bank", 0);
            r.set("browse.category", 0);
            return r.until([&] { return r.lines(kRows) == 384; }, 20000);
        };
        std::string key;   // A004's: the item whose star its click moves, whatever the checks above left it at
        {
            Rig s;
            CHECK(factory(s), "the factory bank lists %d performances, not 384", s.lines(kRows));
            synp::State before, after;
            read(before);
            const int acid = rowOf(s, kRows, "A004", 6);
            const std::string was = starOf(s, acid);
            s.st->setData("live.browse.star.click", std::to_string(acid) + "\t1\t1");
            CHECK(s.until([&] { return starOf(s, acid) != was && read(after) && after.text() != before.text(); }), "A004's star did not move (%s)",
                  stateNow().c_str());
            for (const synp::State* in : {&before, &after})
                for (auto& m : in->items().members)
                    if (after.star(m.first) != before.star(m.first)) key = m.first;
            if (was == "1") {   // it was starred, and the click took it off: once more
                s.st->setData("live.browse.star.click", std::to_string(acid) + "\t1\t2");
                CHECK(s.until([&] { return starOf(s, acid) == "1" && read(after) && after.star(key); }), "A004 is not starred again (%s)", stateNow().c_str());
            }
        }
        synp::State kept;
        CHECK(!key.empty(), "no key for A004 in library-state.json (%s)", stateNow().c_str());
        CHECK(read(kept) && kept.star(key), "library-state.json has no star for A004 (%s)", stateNow().c_str());
        kept.setRating(key, 3);   // as an earlier FSVR would have kept it
        const std::string text = kept.text();
        if (!key.empty() && kept.star(key)) writeBytes(tmp / "library-state.json", std::vector<uint8_t>(text.begin(), text.end()));
        {
            Rig s;
            CHECK(factory(s), "the factory bank lists %d performances again, not 384", s.lines(kRows));
            const int acid = rowOf(s, kRows, "A004", 6);
            CHECK(s.until([&] { return starOf(s, acid) == "1"; }), "A004 came back unstarred");
            s.st->setData("live.browse.star.click", std::to_string(acid) + "\t1\t2");
            synp::State now;
            CHECK(s.until([&] { return starOf(s, acid) == "0" && read(now) && !now.star(key); }), "A004's star did not go out (%s)", stateNow().c_str());
            CHECK(read(now) && now.rating(key) == 3, "the library's write lost A004's rating (%s)", stateNow().c_str());
            const std::string rows = s.data(kRows);
            CHECK(std::count(rows.begin(), rows.end(), '\t') == 9 * std::count(rows.begin(), rows.end(), '\n'), "the browser's rows are not of ten cells");
            // the factory's are read only: their ninth cell says so (a drag of them copies); the tenth is 1 for a sound
            // with no analysis (the row menu adds them up), and A004 has one
            CHECK(fieldOf(s, kRows, acid, 9) == "1" && fieldOf(s, kRows, acid, 10) == "0", "A004's row ends \"%s\", \"%s\"", fieldOf(s, kRows, acid, 9).c_str(),
                  fieldOf(s, kRows, acid, 10).c_str());
            // A005 Snow Decay is analysed too, as the FS1x pack's copy of it above (the same sound); A007 Yes No is not
            const int a5 = rowOf(s, kRows, "A005", 6), a7 = rowOf(s, kRows, "A007", 6);
            CHECK(a5 > 0 && fieldOf(s, kRows, a5, 10) == "0" && a7 > 0 && fieldOf(s, kRows, a7, 10) == "1", "A005's and A007's rows end \"%s\", \"%s\"",
                  fieldOf(s, kRows, a5, 10).c_str(), fieldOf(s, kRows, a7, 10).c_str());
        }
    }

    // ---- Play (browse.request info.riff; Space on the Browser page): the riff of the patch playing. A .synp's first riff
    // that reads, once; else its category's (plugin/riffs) in whole passes until it has lasted 5 s, at most four. Its
    // messages are queued block by block on the audio thread; a second press, a load, panic and its end stop it, every
    // note it held let go.
    {
        auto library = [](const fs::path& p, const char* format) {
#ifdef _WIN32
            _putenv_s("FSVR_LIBRARY", p.u8string().c_str());
            _putenv_s("FSVR_LIBRARY_FORMAT", format);
#else
            setenv("FSVR_LIBRARY", p.u8string().c_str(), 1);
            setenv("FSVR_LIBRARY_FORMAT", format, 1);
#endif
        };
        const fs::path lib = tmp / "Riffs" / "Library";   // its own parent: the library's catalog and state are kept beside it
        fs::create_directories(lib / "Mine");
        {   // Fresh, the performance the library's check saved, as Riff Perf (in its sysex too, so the library does not take it
            // for one of Fresh's copies): a riff that is no MIDI file, then Chord
            std::ifstream in(tmp / "Files" / "Unit2" / "Fresh.synp", std::ios::binary);
            const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), {});
            fsvr::PatchFile fresh;
            CHECK(fsvr::readPatchFile(bytes, fresh) && fresh.kind == "performance", "Fresh.synp does not read as a performance");
            renamePerf(fresh.syx, "Riff Perf");
            fresh.name = "Riff Perf";
            fresh.meta.uid.clear();   // a uid of its own: Fresh's would name Fresh
            fresh.file.meta.erase("uid");
            synp::Patch p = fsvr::patchOf(fresh);
            synp::json::Value riffs = synp::json::Value::array();
            for (const auto& r : {std::pair<const char*, const char*>{"riffs/broken.mid", "Broken"}, {"riff.mid", "Chord"}}) {
                synp::json::Value one = synp::json::Value::object();
                one.set("file", synp::json::Value::string(r.first));
                one.set("name", synp::json::Value::string(r.second));
                riffs.items.push_back(one);
            }
            p.meta.set("riffs", riffs);
            const std::string broken = "not a MIDI file";
            p.put("riffs/broken.mid", std::vector<uint8_t>(broken.begin(), broken.end()));
            p.put("riff.mid", chordRiff());
            writeBytes(lib / "Mine" / "Riff Perf.synp", synp::write(p));
        }
        library(lib, "");
        {
            Rig f;
            auto held = [&] {
                int n = 0;
                for (int k = 0; k < 128; ++k) n += f.st->noteHeld(k) ? 1 : 0;
                return n;
            };
            auto press = [&] { f.st->setData("browse.request", "info.riff"); };
            auto blockPeak = [&] {
                float p = 0;
                for (float v : f.l) p = std::max(p, std::fabs(v));
                return p;
            };
            int mine = 0;   // its row among the user performances, after the built-in banks'
            CHECK(f.until([&] { return (mine = rowOf(f, "perf.user.list", "Riff Perf")) > 0; }, 20000), "Riff Perf is not among the user performances");
            f.set("perf.user", mine);
            f.set("perf.bank", 1);
            CHECK(f.until([&] { return f.data("perf.name") == "Riff Perf" && f.data("live.info.riff") == "Play riff: Chord"; }, 20000),
                  "Riff Perf (\"%s\" playing) names its riff \"%s\", not Chord past the broken one", f.data("perf.name").c_str(), f.data("live.info.riff").c_str());

            // Play: the chord queued and heard, held its second, then let go; at the riff's end the button goes out
            press();
            CHECK(f.until([&] { return f.is("info.riff", 1) && f.st->noteHeld(60) && f.st->noteHeld(64) && f.st->noteHeld(67) && held() == 3; }, 3000),
                  "Play did not play the chord (info.riff %g, %d notes held)", f.get("info.riff"), held());
            float loud = 0;
            for (int b = 0; b < 40; ++b) {   // 0.43 s of the second it is held
                f.run();
                loud = std::max(loud, blockPeak());
            }
            CHECK(loud > 1e-3f && held() == 3 && f.is("info.riff", 1), "the riff's chord is silent or let go early (peak %g, %d held)", loud, held());
            CHECK(f.until([&] { return f.is("info.riff", 0); }, 6000) && held() == 0, "the riff did not end by itself (info.riff %g, %d held)", f.get("info.riff"), held());

            // a second press stops it at once, its notes let go; within the release the output dies away (a voice in its
            // release still counts as sounding a while below that)
            press();
            CHECK(f.until([&] { return f.is("info.riff", 1) && held() == 3; }, 3000), "Play again did not start the riff (%d held)", held());
            press();
            CHECK(f.until([&] { return f.is("info.riff", 0) && held() == 0; }, 1000), "a second press did not stop the riff (info.riff %g, %d held)", f.get("info.riff"), held());
            float tail = 1;
            int quiet = 0;   // blocks in a row 40 dB under the riff's loudest
            for (int b = 0; b < 300 && quiet < 10; ++b) {   // 3.2 s
                f.run();
                tail = blockPeak();
                quiet = tail <= loud * 1e-2f ? quiet + 1 : 0;
            }
            CHECK(quiet >= 10 && held() == 0, "3.2 s after the stop the output is at %g of %g (%d voices, %d notes held)", tail, loud, f.st->voices(), held());

            // panic stops it
            press();
            CHECK(f.until([&] { return f.is("info.riff", 1) && held() == 3; }, 3000), "Play did not start the riff before panic");
            f.set("gui.panic", 1);
            CHECK(f.until([&] { return f.is("info.riff", 0) && held() == 0; }, 1000), "panic did not stop the riff (%d held)", held());
            f.set("gui.panic", 0);
            f.run(4);

            // a load stops it: A004, Acid King, whose category is Bass, which then plays its category's riff
            press();
            CHECK(f.until([&] { return f.is("info.riff", 1) && held() == 3; }, 3000), "Play did not start the riff before a load");
            f.set("perf.bank", 0);
            f.set("perf.program", 3);
            CHECK(f.until([&] { return f.data("perf.name") == "Acid King" && f.is("info.riff", 0) && !f.st->noteHeld(60) && !f.st->noteHeld(64) && !f.st->noteHeld(67); }),
                  "a load left the riff playing (\"%s\", info.riff %g, %d held)", f.data("perf.name").c_str(), f.get("info.riff"), held());
            CHECK(f.until([&] { return f.data("live.info.riff") == "Play category riff: Bass"; }), "Acid King names \"%s\", not its category's riff",
                  f.data("live.info.riff").c_str());
            // two passes of the bass's 2.55 s: lit for 5.1 s of audio, a pass's notes heard in each half
            press();
            int blocks = 0, notesFirst = 0, notesSecond = 0;
            CHECK(f.until([&] { return held() > 0; }, 3000), "Play did not play Acid King's category riff");
            for (; blocks < 1000 && !(blocks > 20 && f.is("info.riff", 0)); ++blocks) {
                f.run();
                (blocks * 512 < 48000 * 2.5 ? notesFirst : notesSecond) += held() > 0 ? 1 : 0;
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
            const double seconds = blocks * 512.0 / 48000;
            CHECK(seconds > 4.9 && seconds < 6.2 && notesFirst > 0 && notesSecond > 0 && held() == 0,
                  "the category riff played %.2f s (two passes of 2.55 s; blocks with notes %d and %d, %d held at the end)", seconds, notesFirst, notesSecond, held());
        }
        library(tmp / "Library", "syx");
    }

    // A library the instance cannot read says so on the status line, rather than every bank just vanishing:
    // macOS refuses ~/Documents to an app it has no grant for, and the import then wrote a file nobody saw.
    {
        const fs::path notFolder = tmp / "Not a folder";
        writeBytes(notFolder, {0});
        auto library = [](const fs::path& p) {
#ifdef _WIN32
            _putenv_s("FSVR_LIBRARY", p.u8string().c_str());
#else
            setenv("FSVR_LIBRARY", p.u8string().c_str(), 1);
#endif
        };
        library(notFolder);
        {
            Rig s;
            CHECK(s.data("live.message").rfind("Cannot read", 0) == 0, "an unreadable library said \"%s\"", s.data("live.message").c_str());
        }
        library(tmp / "Library");
    }

    // ---- covers: a picture made at most 480 px on its longer side, a PNG, once; none for what stb_image cannot read
    {
        const fs::path dir = tmp / "covers-made", src = tmp / "cover-source.png";
        writeBytes(src, testPng(600, 400));
        fsvr::Covers covers(dir.u8string());
        std::string png;
        for (int i = 0; i < 500 && png.empty(); ++i) {
            png = covers.of(src.u8string());
            if (png.empty()) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        int w = 0, h = 0;
        CHECK(!png.empty() && pngSize(png, w, h) && w == 480 && h == 320, "the 600x400 picture became \"%s\", %dx%d", png.c_str(), w, h);
        CHECK(covers.of(src.u8string()) == png && fs::u8path(png).parent_path() == dir, "a picture made once was not kept in its folder");
        writeBytes(tmp / "cover-source.webp", {'R', 'I', 'F', 'F', 4, 0, 0, 0, 'W', 'E', 'B', 'P'});
        const std::string webp = (tmp / "cover-source.webp").u8string();
        covers.of(webp);
        bool failed = false;
        for (int i = 0; i < 500 && !failed; ++i) {
            failed = covers.failed(webp);
            if (!failed) std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        CHECK(failed && covers.of(webp).empty(), "a WebP cover did not fail, so the card would wait for it");
        CHECK(covers.failed((tmp / "no-such-cover.png").u8string()), "a picture that is not there did not fail");
    }

    fs::remove_all(tmp, ec);
    if (!fails) std::printf("check_plugin: factory banks, sessions, Import (files, several, a folder), the bank browser, morph (off), Import Audio, program change, panic, the monitor, Save to Bank, .synp presets, the right-click menus, a preset's Fseq after a reopen, a host's performance bulk, the part lamp, the Init and last patches, a kept rating, covers, the catalog, the browser on the library, and an unreadable library all pass\n");
    return fails ? 1 : 0;
}
