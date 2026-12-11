#include "library_covers.h"

#include "synp/zip.h"
#include <algorithm>
#include <cmath>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <utility>
#include <vector>

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb_image.h"
#include "stb_image_write.h"
#define NANOSVG_IMPLEMENTATION
#define NANOSVGRAST_IMPLEMENTATION
#include "nanosvg.h"
#include "nanosvgrast.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

namespace fsvr {

namespace fs = std::filesystem;

namespace {

bool readAll(const fs::path& p, std::vector<uint8_t>& out) {
    std::ifstream in(p, std::ios::binary);
    if (!in) return false;
    out.assign(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
    return true;
}

// A picture's bytes: the file's, or the zip entry's after the '|'.
bool sourceBytes(const std::string& source, std::vector<uint8_t>& out) {
    const size_t bar = source.find('|');
    if (bar == std::string::npos) return readAll(fs::u8path(source), out);
    std::vector<uint8_t> zip;
    std::vector<synp::zip::Entry> entries;
    if (!readAll(fs::u8path(source.substr(0, bar)), zip) || !synp::zip::read(zip, entries)) return false;
    const std::string name = source.substr(bar + 1);
    for (auto& e : entries)
        if (e.name == name) {
            out = std::move(e.data);
            return true;
        }
    return false;
}

// An RGBA picture made at most side pixels on its longer side, each pixel the mean of those it covers (alpha
// weighted, so a transparent edge does not darken it); one that is small enough already is kept as it is.
std::vector<uint8_t> shrunk(const uint8_t* px, int w, int h, int side, int& nw, int& nh) {
    const double s = std::min(1.0, (double)side / std::max(w, h));
    nw = std::max(1, (int)std::lround(w * s));
    nh = std::max(1, (int)std::lround(h * s));
    std::vector<uint8_t> out((size_t)nw * nh * 4);
    if (nw == w && nh == h) {
        std::copy(px, px + out.size(), out.begin());
        return out;
    }
    for (int oy = 0; oy < nh; ++oy) {
        const int y0 = (int)((long long)oy * h / nh), y1 = std::max(y0 + 1, (int)((long long)(oy + 1) * h / nh));
        for (int ox = 0; ox < nw; ++ox) {
            const int x0 = (int)((long long)ox * w / nw), x1 = std::max(x0 + 1, (int)((long long)(ox + 1) * w / nw));
            double r = 0, g = 0, b = 0, a = 0;
            for (int y = y0; y < y1; ++y)
                for (int x = x0; x < x1; ++x) {
                    const uint8_t* p = px + ((size_t)y * w + x) * 4;
                    const double al = p[3];
                    r += p[0] * al, g += p[1] * al, b += p[2] * al, a += al;
                }
            const double n = (double)(y1 - y0) * (x1 - x0);
            uint8_t* q = &out[((size_t)oy * nw + ox) * 4];
            q[0] = (uint8_t)(a > 0 ? std::lround(r / a) : 0);
            q[1] = (uint8_t)(a > 0 ? std::lround(g / a) : 0);
            q[2] = (uint8_t)(a > 0 ? std::lround(b / a) : 0);
            q[3] = (uint8_t)std::lround(a / n);
        }
    }
    return out;
}

// Whether the bytes are an SVG: its <svg element within the first 4 KiB, after any XML declaration, comment or doctype.
bool isSvg(const std::vector<uint8_t>& bytes) {
    const std::string head(bytes.begin(), bytes.begin() + (long)std::min<size_t>(bytes.size(), 4096));
    return head.find("<svg") != std::string::npos;
}

// An SVG drawn side pixels on its longer side, nanosvg's way: its shapes, strokes and gradients, its text left out.
// Empty when it cannot be read or has no size.
std::vector<uint8_t> drawnSvg(std::vector<uint8_t> bytes, int side, int& w, int& h) {
    bytes.push_back(0);   // nanosvg parses in place, up to a NUL
    NSVGimage* image = nsvgParse(reinterpret_cast<char*>(bytes.data()), "px", 96.0f);
    if (!image) return {};
    std::vector<uint8_t> out;
    if (image->width > 0 && image->height > 0) {
        const float scale = (float)side / std::max(image->width, image->height);
        w = std::max(1, (int)std::lround(image->width * scale));
        h = std::max(1, (int)std::lround(image->height * scale));
        if (NSVGrasterizer* r = nsvgCreateRasterizer()) {
            out.assign((size_t)w * h * 4, 0);
            nsvgRasterize(r, image, 0, 0, scale, out.data(), w, h, w * 4);
            nsvgDeleteRasterizer(r);
        }
    }
    nsvgDelete(image);
    return out;
}

void appendBytes(void* ctx, void* data, int size) {
    auto* out = static_cast<std::vector<uint8_t>*>(ctx);
    out->insert(out->end(), (const uint8_t*)data, (const uint8_t*)data + size);
}

} // namespace

Covers::Covers(std::string folder) : folder_(std::move(folder)) {
    std::error_code ec;
    if (folder_.empty()) {
        const auto s = (fs::temp_directory_path(ec) / "FSVR-covers").u8string();
        folder_.assign(s.begin(), s.end());
    }
    fs::create_directories(fs::u8path(folder_), ec);
    worker_ = std::thread([this] { run(); });
}

Covers::~Covers() {
    {
        std::lock_guard<std::mutex> g(m_);
        quit_ = true;
    }
    cv_.notify_one();
    worker_.join();
}

std::string Covers::target(const std::string& source) const {
    const std::string file = source.substr(0, source.find('|'));
    std::error_code ec;
    const fs::path p = fs::u8path(file);
    const auto size = fs::file_size(p, ec);
    if (ec) return "";
    const auto time = fs::last_write_time(p, ec).time_since_epoch().count();
    if (ec) return "";
    uint64_t h = 1469598103934665603ull;   // FNV-1a of where it is and the file's size and time
    for (const char c : source + "\n" + std::to_string(size) + "\n" + std::to_string(time)) h = (h ^ (uint8_t)c) * 1099511628211ull;
    char name[24];
    std::snprintf(name, sizeof name, "%016llx.png", (unsigned long long)h);
    return folder_ + "/" + name;
}

std::string Covers::of(const std::string& source) {
    const std::string png = source.empty() ? std::string() : target(source);
    if (png.empty()) return "";
    std::error_code ec;
    if (fs::exists(fs::u8path(png), ec)) return png;
    std::lock_guard<std::mutex> g(m_);
    if (!bad_.count(png) && want_ != source && making_ != source) {
        want_ = source;
        cv_.notify_one();
    }
    return "";
}

bool Covers::failed(const std::string& source) {
    const std::string png = source.empty() ? std::string() : target(source);
    if (png.empty()) return true;
    std::lock_guard<std::mutex> g(m_);
    return bad_.count(png) > 0;
}

void Covers::run() {
    std::unique_lock<std::mutex> lk(m_);
    for (;;) {
        cv_.wait(lk, [&] { return quit_ || !want_.empty(); });
        if (quit_) return;
        const std::string source = std::exchange(want_, std::string());
        making_ = source;
        lk.unlock();
        const std::string png = target(source);
        std::error_code ec;
        const bool made = !png.empty() && fs::exists(fs::u8path(png), ec);   // asked again while it was being made
        const bool ok = made || (!png.empty() && make(source, png));
        if (ok && !made) prune();
        lk.lock();
        making_.clear();
        if (!ok && !png.empty()) bad_.insert(png);
    }
}

bool Covers::make(const std::string& source, const std::string& png) {
    std::vector<uint8_t> bytes;
    if (!sourceBytes(source, bytes) || bytes.empty()) return false;
    int w = 0, h = 0, n = 0, nw = 0, nh = 0;
    std::vector<uint8_t> small;
    if (uint8_t* px = stbi_load_from_memory(bytes.data(), (int)bytes.size(), &w, &h, &n, 4)) {
        small = shrunk(px, w, h, kCoverSide, nw, nh);
        stbi_image_free(px);
    } else if (isSvg(bytes)) {
        small = drawnSvg(std::move(bytes), kCoverSide, nw, nh);
    }
    if (small.empty()) return false;
    std::vector<uint8_t> out;
    if (!stbi_write_png_to_func(appendBytes, &out, nw, nh, 4, small.data(), nw * 4) || out.empty()) return false;
    // written beside it and moved into place, so a reader never meets half a file
    const fs::path to = fs::u8path(png), part = fs::u8path(png + ".part");
    {
        std::ofstream f(part, std::ios::binary | std::ios::trunc);
        if (!f.write((const char*)out.data(), (std::streamsize)out.size())) return false;
    }
    std::error_code ec;
    fs::rename(part, to, ec);
    if (ec) fs::remove(part, ec);
    return !ec;
}

void Covers::prune() {
    std::error_code ec;
    std::vector<std::pair<fs::file_time_type, fs::path>> files;
    for (auto it = fs::directory_iterator(fs::u8path(folder_), ec); !ec && it != fs::directory_iterator(); it.increment(ec))
        if (it->path().extension() == ".png") files.emplace_back(it->last_write_time(ec), it->path());
    if ((int)files.size() <= kCoverFiles) return;
    std::sort(files.begin(), files.end(), [](auto& a, auto& b) { return a.first > b.first; });
    for (size_t i = (size_t)kCoverFiles; i < files.size(); ++i) fs::remove(files[i].second, ec);
}

} // namespace fsvr
