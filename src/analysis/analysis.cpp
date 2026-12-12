#include "analysis/analysis.h"
#include "fsvr.h"
#include <algorithm>
#include <cmath>
#include <complex>

namespace fsvr::analysis {

// Round numbers set from the spread of the FS1R's 384 factory performances and 1,408 voices, as fsvr_console analyse
// -factory measured it on 2026-12-11 (docs/patch_store.md), so that each end of each pair is about a fifth of them:
// centroids 292 Hz at the 20th percentile, 490 at the median and 956 at the 80th; attacks 1 ms, 6 and 43. FS1x's
// thresholds for its clips (1500 Hz, 400 Hz, 5 ms, 150 ms) would call 10% Bright, 37% Dark, 49% Fast and 10% Slow.
const Thresholds kThresholds = {1000, 300, 1, 50};

namespace {

constexpr int kParts = 192, kPartSize = 52, kFseqPart = 0x15, kFseqBank = 0x16, kFseqNumber = 0x17;

// A native bulk sent to another address (a voice to part p's edit buffer, 0x40 + p), its checksum made again.
std::vector<uint8_t> toPart(const std::vector<uint8_t>& syx, int p) {
    if (syx.size() < 12 || syx[3] != 0x5E) return syx;
    std::vector<uint8_t> m(syx.begin(), syx.end() - 2);
    m[2] = 0x00, m[6] = (uint8_t)(0x40 + p), m[7] = 0, m[8] = 0;
    int sum = 0;
    for (size_t i = 4; i < m.size(); ++i) sum += m[i];
    m.push_back((uint8_t)(-sum & 0x7F));
    m.push_back(0xF7);
    return m;
}

// A bank's internal memory item by its number: the bulk dumped from that number, else the n-th.
const Item* internal(const Bank* b, const std::vector<Item> Bank::*list, int n) {
    if (!b || b->folder) return nullptr;
    const std::vector<Item>& items = b->*list;
    for (auto& it : items)
        if (it.number == n) return &it;
    return n >= 0 && n < (int)items.size() ? &items[(size_t)n] : nullptr;
}

} // namespace

bool analysable(const Item& it) {
    if (it.address == 0 || (it.address >= 0x40 && it.address <= 0x51)) return true;
    return (it.address == 0x10 || it.address == 0x11) && !it.ofVoice && it.syx.size() >= 9 + 400 + 2;
}

std::vector<Dump> dumpsOf(const Item& it, const Bank* bank, const Bank& factory) {
    std::vector<Dump> out;
    if (it.address == 0 || (it.address >= 0x40 && it.address <= 0x51)) {   // a voice: a DX one as it is, an FS1R one to part 1
        out.push_back({it.address ? toPart(it.syx, 0) : it.syx, 0});
        return out;
    }
    if (!analysable(it)) return out;
    const uint8_t* d = it.data();
    out.push_back({it.syx, 0});
    for (int p = 0; p < 4; ++p) {
        const int vb = d[kParts + kPartSize * p + 1], prog = d[kParts + kPartSize * p + 2] & 0x7F;
        const Item* v = nullptr;
        if (bank && it.partVoice[p] >= 0 && it.partVoice[p] < (int)bank->voices.size()) v = &bank->voices[(size_t)it.partVoice[p]];
        else if (vb == 2 || vb == 3) v = (vb - 2) * 128 + prog < (int)factory.voices.size() ? &factory.voices[(size_t)((vb - 2) * 128 + prog)] : nullptr;
        else if (vb >= 4 && vb <= 12) v = 256 + (vb - 4) * 128 + prog < (int)factory.voices.size() ? &factory.voices[(size_t)(256 + (vb - 4) * 128 + prog)] : nullptr;
        else if (vb == 1) v = internal(bank, &Bank::voices, prog);
        if (v) out.push_back({v->address ? toPart(v->syx, p) : v->syx, p});
    }
    if (d[kFseqPart] & 7) {
        const Item* f = nullptr;
        if (bank && it.fseq >= 0 && it.fseq < (int)bank->fseqs.size()) f = &bank->fseqs[(size_t)it.fseq];
        else if (d[kFseqBank] & 1) f = d[kFseqNumber] < (int)factory.fseqs.size() ? &factory.fseqs[d[kFseqNumber]] : nullptr;
        else f = internal(bank, &Bank::fseqs, d[kFseqNumber]);
        if (f) out.push_back({f->syx, 0});
    }
    return out;
}

std::vector<float> probe(const std::vector<Dump>& dumps) {
    Device dev;
    dev.setSampleRate(kRate);
    for (const Dump& d : dumps) dev.loadSyx(d.syx.data(), d.syx.size(), 0, d.part);
    dev.forceChannel(0);   // offline, as tools/fsvr_render.cpp plays: every part with a receive channel plays
    const int frames = (int)(4 * kRate), held = frames / 2;
    std::vector<float> l((size_t)frames), r((size_t)frames), out((size_t)frames);
    const uint8_t on[3] = {0x90, 60, 100}, off[3] = {0x80, 60, 0};
    dev.sendMidi(on, 3);
    dev.process(l.data(), r.data(), held);
    dev.sendMidi(off, 3);
    dev.process(l.data() + held, r.data() + held, frames - held);
    for (size_t i = 0; i < out.size(); ++i) out[i] = 0.5f * (l[i] + r[i]);
    return out;
}

namespace {

// JavaScript's Math.round: half up.
long jsRound(double v) { return (long)std::floor(v + 0.5); }

// levelOf: the level every millisecond in dB, rms over two.
std::vector<double> levelOf(const std::vector<float>& x, double rate) {
    const double step = rate / 1000;
    const size_t frames = (size_t)std::floor(x.size() / step);
    std::vector<double> out(frames);
    for (size_t i = 0; i < frames; ++i) {
        const long from = std::max(0L, jsRound((i - 0.5) * step)), to = std::min((long)x.size(), jsRound((i + 1.5) * step));
        double sum = 0;
        for (long n = from; n < to; ++n) sum += (double)x[(size_t)n] * x[(size_t)n];
        out[i] = 10 * std::log10(std::max(sum / std::max(1L, to - from), 1e-20));
    }
    return out;
}

// onsetOf: the first millisecond within 40 dB of the loudest, or, where it took longer than 6 ms from 60 dB under to
// there (and half that from 50 dB under), the millisecond it came within 60 dB after the last 20 it was not.
long onsetOf(const std::vector<double>& level, double loudest) {
    constexpr double kOnsetDb = 40, kSwellDb = 60;
    constexpr long kSwellMs = 6, kQuietMs = 20;
    long onset = 0;
    while (onset < (long)level.size() - 1 && level[(size_t)onset] < loudest - kOnsetDb) ++onset;
    auto cameWithin = [&](double under) {
        long at = onset;
        for (long run = 0; at > 0 && run < kQuietMs; --at) run = level[(size_t)at - 1] < loudest - under ? run + 1 : 0;
        while (at < onset && level[(size_t)at] < loudest - under) ++at;
        return at;
    };
    const long quiet = cameWithin(kSwellDb);
    const bool swells = onset - quiet > kSwellMs && onset - cameWithin((kOnsetDb + kSwellDb) / 2) >= kSwellMs / 2;
    return swells ? quiet : onset;
}

void fft(std::vector<std::complex<double>>& a) {   // radix 2, in place; the sign of the exponent does not matter for power
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; ++i) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2 * 3.14159265358979323846 / (double)len;
        const std::complex<double> w(std::cos(ang), std::sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> wn(1);
            for (size_t k = 0; k < len / 2; ++k) {
                const std::complex<double> u = a[i + k], v = a[i + k + len / 2] * wn;
                a[i + k] = u + v;
                a[i + k + len / 2] = u - v;
                wn *= w;
            }
        }
    }
}

} // namespace

// analyseNoise's third-octave band densities on 10 ms frames, then the power-weighted mean of the bands' centres over
// the frames within 30 dB of the loudest.
double centroidOf(const std::vector<float>& x, double rate) {
    const long hop = jsRound(rate * 0.01);
    const size_t frames = std::max<size_t>(1, x.size() / (size_t)hop);
    const size_t size = (size_t)1 << jsRound(std::log2(rate * 0.023));
    std::vector<double> edges = {50};
    while (edges.back() * std::pow(2.0, 1.0 / 3) < 0.5 * rate * 0.999) edges.push_back(edges.back() * std::pow(2.0, 1.0 / 3));
    edges.push_back(0.5 * rate);
    const size_t bands = edges.size() - 1;
    std::vector<int> band(size / 2 + 1, -1);
    for (size_t k = 0; k <= size / 2; ++k) {
        const double hz = (double)k * rate / (double)size;
        for (size_t b = 0; b + 1 < edges.size(); ++b)
            if (hz >= edges[b] && (hz < edges[b + 1] || b + 2 == edges.size())) {
                band[k] = (int)b;
                break;
            }
    }
    std::vector<double> window(size);
    double energy = 0;
    for (size_t n = 0; n < size; ++n) {
        window[n] = 0.5 - 0.5 * std::cos(2 * 3.14159265358979323846 * (n + 0.5) / (double)size);
        energy += window[n] * window[n];
    }
    std::vector<double> width(bands), centre(bands), density(frames * bands), power(frames);
    for (size_t b = 0; b < bands; ++b) width[b] = edges[b + 1] - edges[b], centre[b] = std::sqrt(edges[b] * edges[b + 1]);
    std::vector<std::complex<double>> a(size);
    std::vector<int> bins(bands);
    double loudest = 0;
    for (size_t i = 0; i < frames; ++i) {
        const long start = jsRound((i + 0.5) * (double)hop) - (long)size / 2;
        for (size_t n = 0; n < size; ++n) {
            const long at = start + (long)n;
            a[n] = at >= 0 && at < (long)x.size() ? x[(size_t)at] * window[n] : 0.0;
        }
        fft(a);
        double* d = &density[i * bands];
        std::fill(bins.begin(), bins.end(), 0);
        for (size_t k = 1; k <= size / 2; ++k) {
            const int b = band[k];
            if (b < 0) continue;
            d[b] += 2 * std::norm(a[k]) / (rate * energy);
            ++bins[(size_t)b];
        }
        for (size_t b = 0; b < bands; ++b)
            if (bins[b] > 0) d[b] /= bins[b];
        for (size_t b = bands - 1; b-- > 0;)   // a band narrower than a bin takes the one above's density
            if (bins[b] == 0) d[b] = d[b + 1];
        double sum = 0;
        for (size_t b = 0; b < bands; ++b) sum += d[b] * width[b];
        power[i] = sum;
        loudest = std::max(loudest, sum);
    }
    const double floor = loudest * std::pow(10.0, -30.0 / 10);
    double weighted = 0, total = 0;
    for (size_t i = 0; i < frames; ++i) {
        if (!(power[i] >= floor) || power[i] == 0) continue;
        for (size_t b = 0; b < bands; ++b) {
            const double p = density[i * bands + b] * width[b];
            weighted += p * centre[b];
            total += p;
        }
    }
    return total > 0 ? weighted / total : 0;
}

// Milliseconds from the onset to the first within 3 dB of the loudest of the half second after it.
int attackOf(const std::vector<float>& x, double rate) {
    const std::vector<double> level = levelOf(x, rate);
    if (level.empty()) return 0;
    const double loudest = *std::max_element(level.begin(), level.end());
    const long onset = onsetOf(level, loudest), end = std::min((long)level.size(), onset + 500);
    double peak = -1e300;
    for (long ms = onset; ms < end; ++ms) peak = std::max(peak, level[(size_t)ms]);
    long at = onset;
    while (at < end - 1 && level[(size_t)at] < peak - 3) ++at;
    return (int)(at - onset);
}

std::vector<std::string> tagsOf(double centroidHz, int attackMs) {
    std::vector<std::string> tags;
    if (centroidHz >= kThresholds.brightHz) tags.push_back("character:Bright");
    else if (centroidHz > 0 && centroidHz <= kThresholds.darkHz) tags.push_back("character:Dark");
    if (attackMs <= kThresholds.fastMs) tags.push_back("character:Fast");
    else if (attackMs >= kThresholds.slowMs) tags.push_back("character:Slow");
    return tags;
}

Character measure(const std::vector<float>& x, double rate) {
    Character c;
    float peak = 0;
    for (float v : x) peak = std::max(peak, std::fabs(v));
    if (peak < 1e-5f) {   // -100 dBFS
        c.silent = true;
        return c;
    }
    const double centroid = centroidOf(x, rate);
    c.centroidHz = (int)jsRound(centroid);
    c.attackMs = attackOf(x, rate);
    c.tags = tagsOf(centroid, c.attackMs);
    return c;
}

} // namespace fsvr::analysis
