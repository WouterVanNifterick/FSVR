// console/analyse.cpp - fsvr_console analyse: how patches sound, measured (src/analysis/analysis.h), and kept.
//
//   fsvr_console analyse <file|folder|-factory>... [--again] [--store analysis.json] [--dry]
//
// Every performance and voice of the files named (a folder's, down through its folders) is played as the probe and
// measured, a line each, then the spread: the centroids' and attacks' 20th, 50th and 80th percentiles and the share
// each tag takes. A .synp's analysis goes into its meta.analysis; the rest's into the store, analysis.json beside
// library-state.json (FSVR_LIBRARY's parent folder, else Documents\FSVR), by the h: key of its sysex. An item
// analysed by this version already is passed over unless --again. --dry writes nothing. A render with a sample that is
// not a number fails the run (it exits 1), which makes this the check that a bank plays: --again --dry over its folder.
#define _CRT_SECURE_NO_WARNINGS   // as main.cpp: io/factory.h reads FSVR_ROOT and its files with the C library
#include "analysis/store.h"
#include "io/factory.h"
#include "patchfiles/patchfiles.h"
#include "synp/synp.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

namespace fs = std::filesystem;
using namespace fsvr;

namespace {

std::vector<uint8_t> readAll(const fs::path& p) {
    std::ifstream f(p, std::ios::binary);
    return std::vector<uint8_t>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

bool writeAll(const fs::path& p, const std::vector<uint8_t>& bytes) {
    const fs::path tmp = p.u8string() + ".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f.write((const char*)bytes.data(), (std::streamsize)bytes.size())) return false;
    }
    std::error_code ec;
    fs::rename(tmp, p, ec);
    return !ec;
}

// An environment variable, "" when it is not set (MSVC's _dupenv_s, which getenv's C4996 asks for).
std::string envOf(const char* name) {
#if defined(_MSC_VER)
    char* v = nullptr;
    size_t n = 0;
    const std::string s = _dupenv_s(&v, &n, name) == 0 && v ? v : "";
    std::free(v);
    return s;
#else
    const char* v = std::getenv(name);
    return v ? v : "";
#endif
}

std::string storePath() {
    if (const std::string lib = envOf("FSVR_LIBRARY"); !lib.empty()) return (fs::u8path(lib).parent_path() / "analysis.json").u8string();
    const std::string home = envOf("USERPROFILE");
    return (fs::u8path(home.empty() ? "." : home) / "Documents" / "FSVR" / "analysis.json").u8string();
}

struct Measured {
    std::string where, kind, name;
    analysis::Character c;
};

double percentile(std::vector<int> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[(size_t)std::min<double>((double)v.size() - 1, std::floor(p * (double)v.size()))];
}

const char* kindOf(const Item& it) { return it.address == 0x10 || it.address == 0x11 ? "performance" : "voice"; }

} // namespace

int analyseMain(int argc, char** argv, const char* argv0) {
    std::vector<std::string> paths;
    bool again = false, dry = false;
    std::string store = storePath();
    for (int i = 0; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--again") again = true;
        else if (a == "--dry") dry = true;
        else if (a == "--store" && i + 1 < argc) store = argv[++i];
        else paths.push_back(a);
    }
    if (paths.empty()) {
        printf("usage: fsvr_console analyse <file|folder|-factory>... [--again] [--store analysis.json] [--dry]\n");
        return 1;
    }
    fsvr_factory::Blobs blobs;
    if (!blobs.load(argv0)) {
        printf("cannot find plugin/generated: run from the repository, or set FSVR_ROOT\n");
        return 1;
    }
    Bank factory = readPatches(blobs.perfs, "Yamaha FS1R");
    factory.voices = readPatches(blobs.voices, "").voices;
    factory.fseqs = readPatches(blobs.fseqs, "").fseqs;
    analysis::Store kept(store);
    if (!kept.load()) {
        printf("%s is not an analysis file; it is left as it is\n", store.c_str());
        return 1;
    }

    std::vector<Measured> all;
    int skipped = 0, written = 0, failed = 0, broken = 0;
    // The probe, measured. A render with a sample that is not a number is the engine's fault (a formant's grains at 0 Hz
    // once read their window at INT_MIN and took the process down): it is named, measured as silence, and fails the run.
    auto heard = [&](const std::vector<analysis::Dump>& dumps, const std::string& what) {
        std::vector<float> x = analysis::probe(dumps);
        for (float v : x)
            if (!std::isfinite(v)) {
                ++broken;
                printf("not finite: %s\n", what.c_str());
                std::fill(x.begin(), x.end(), 0.f);
                break;
            }
        return analysis::measure(x);
    };
    // One bank's performances and voices; the dumps are what the plug-in would load for each.
    auto bankItems = [&](const Bank& b, const std::string& where, const Bank* own, std::vector<Measured>& out) {
        auto one = [&](const Item& it) {
            const std::vector<analysis::Dump> dumps = analysis::dumpsOf(it, own, factory);
            if (dumps.empty()) return;
            const std::string key = synp::hashKey(it.syx);
            if (!again && kept.has(key)) {
                // measured before: the store says what it was, for the spread
                const synp::json::Value a = kept.get(key);
                const synp::json::Value* d = a.get("descriptors");
                Measured m{where, kindOf(it), it.name, {}};
                if (d) {
                    if (const synp::json::Value* c = d->get("centroidHz")) m.c.centroidHz = (int)c->n;
                    if (const synp::json::Value* t = d->get("attackMs")) m.c.attackMs = (int)t->n;
                    if (const synp::json::Value* s = d->get("silent")) m.c.silent = s->b;
                }
                m.c.tags = analysis::tagsIn(&a);
                out.push_back(m);
                ++skipped;
                return;
            }
            Measured m{where, kindOf(it), it.name, heard(dumps, where + " " + it.name)};
            kept.set(key, analysis::toJson(m.c));
            out.push_back(m);
        };
        for (auto& it : b.perfs) one(it);
        for (auto& it : b.voices) one(it);
    };

    for (const std::string& path : paths) {
        if (path == "-factory") {
            std::vector<Measured> got;
            bankItems(factory, "factory", &factory, got);   // its performances, then its voices alone
            for (auto& m : got) all.push_back(m);
            continue;
        }
        std::vector<fs::path> files;
        std::error_code ec;
        if (fs::is_directory(fs::u8path(path), ec)) {
            for (auto it = fs::recursive_directory_iterator(fs::u8path(path), ec); it != fs::recursive_directory_iterator(); it.increment(ec))
                if (it->is_regular_file(ec)) files.push_back(it->path());
            std::sort(files.begin(), files.end());
        } else files.push_back(fs::u8path(path));
        for (const fs::path& file : files) {
            std::string ext = file.extension().u8string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char ch) { return (char)std::tolower(ch); });
            const std::vector<uint8_t> bytes = readAll(file);
            const Bank b = readPatches(bytes, file.stem().u8string());
            if (b.empty()) continue;
            std::vector<Measured> got;
            if (ext == ".synp") {
                synp::Patch p;
                std::string err;
                if (!synp::read(bytes, p, err)) continue;
                const Item* item = b.perfs.size() == 1 ? &b.perfs[0] : b.voices.size() == 1 ? &b.voices[0] : nullptr;
                if (!item) continue;
                if (!again && analysis::current(p.meta.get("analysis"))) {
                    ++skipped;
                    continue;
                }
                const std::vector<analysis::Dump> dumps = analysis::dumpsOf(*item, &b, factory);
                if (dumps.empty()) continue;
                Measured m{file.u8string(), kindOf(*item), item->name, heard(dumps, file.u8string())};
                got.push_back(m);
                p.meta.set("analysis", analysis::toJson(m.c));
                if (!dry) {
                    if (writeAll(file, synp::write(p))) ++written;
                    else ++failed, printf("cannot write %s\n", file.u8string().c_str());
                }
            } else {
                bankItems(b, file.u8string(), &b, got);
            }
            for (auto& m : got) all.push_back(m);
        }
    }
    if (!dry && kept.size() && !kept.save()) ++failed, printf("cannot write %s\n", store.c_str());

    std::map<std::string, int> share;
    std::vector<int> centroids, attacks;
    int silent = 0;
    for (auto& m : all) {
        std::string tags;
        for (auto& t : m.c.tags) tags += (tags.empty() ? "" : " ") + t, ++share[t];
        printf("%s\t%s\t%s\t%s\n", m.kind.c_str(), m.name.c_str(),
               m.c.silent ? "silent\t" : (std::to_string(m.c.centroidHz) + " Hz\t" + std::to_string(m.c.attackMs) + " ms").c_str(), tags.c_str());
        if (m.c.silent) {
            ++silent;
            continue;
        }
        centroids.push_back(m.c.centroidHz);
        attacks.push_back(m.c.attackMs);
    }
    const size_t n = centroids.size();
    printf("\n%zu measured, %d silent, %d not finite, %d passed over as analysed, %d .synp written, %d not\n", all.size(), silent, broken, skipped, written, failed);
    if (n) {
        printf("centroid  P20 %.0f Hz  P50 %.0f Hz  P80 %.0f Hz\n", percentile(centroids, 0.2), percentile(centroids, 0.5), percentile(centroids, 0.8));
        printf("attack    P20 %.0f ms  P50 %.0f ms  P80 %.0f ms\n", percentile(attacks, 0.2), percentile(attacks, 0.5), percentile(attacks, 0.8));
        for (const char* t : {"character:Bright", "character:Dark", "character:Fast", "character:Slow"})
            printf("%-17s %4d  %4.1f%%\n", t, share[t], 100.0 * share[t] / (double)n);
    }
    return failed || broken ? 1 : 0;
}
