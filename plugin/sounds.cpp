#include "sounds.h"
#include "fsvr.h"
#include "library.h"
#include "synp/json.h"
#include <algorithm>
#include <cmath>
#include <filesystem>

namespace fsvr {

using synp::json::Value;

std::vector<std::string> characterOf(const Loads& loads) {
    constexpr int kMs = 48, kHeld = 2000 * kMs;
    Device dev;
    dev.setSampleRate(1000 * kMs);
    for (auto& [syx, part] : loads) dev.loadSyx(syx.data(), syx.size(), 0, part);
    dev.forceChannel(0);
    const uint8_t on[] = {0x90, 60, 100};
    dev.sendMidi(on, 3);
    std::vector<float> l(kHeld), r(kHeld);
    dev.process(l.data(), r.data(), kHeld);

    std::vector<double> level(kHeld / kMs);   // each millisecond's energy
    double energy = 0, slope = 0, was = 0;
    for (int n = 0; n < kHeld; ++n) {
        const double x = l[n] + r[n];
        level[n / kMs] += x * x;
        energy += x * x;
        slope += (x - was) * (x - was);
        was = x;
    }
    if (energy < 1e-6) return {};   // silent
    std::vector<std::string> out;
    // The steeper a wave is for its level, the higher it sounds: the root mean square of its frequencies.
    const double hz = std::sqrt(slope / energy) * 1000 * kMs / (2 * 3.14159265358979);
    // Each word is for about a fifth of the factory's 384 performances and 1408 voices.
    if (hz >= 1400) out.push_back("character:Bright");
    if (hz <= 400) out.push_back("character:Dark");
    // From the first sound, within 40 dB of the loudest, to within 3 dB of the loudest of the half second after it.
    const auto over = [&](auto from, double least) { return std::find_if(from, level.end(), [&](double e) { return e >= least; }); };
    const auto start = over(level.begin(), *std::max_element(level.begin(), level.end()) * 1e-4);
    const auto attack = over(start, *std::max_element(start, start + std::min<ptrdiff_t>(500, level.end() - start)) * 0.5) - start;
    if (attack <= 1) out.push_back("character:Fast");
    if (attack >= 50) out.push_back("character:Slow");
    return out;
}

void Sounds::read() {
    std::error_code ec;
    const auto time = std::filesystem::last_write_time(std::filesystem::u8path(path_), ec);
    const std::string stamp = ec ? "" : std::to_string((long long)time.time_since_epoch().count());
    std::vector<uint8_t> bytes;
    Value v;
    if (stamp == stamp_ || !readFile(path_, bytes) || !synp::json::parse(bytes, v)) return;
    stamp_ = stamp;
    tags_.clear();
    for (auto& [key, tags] : v.members) tags_[key] = tags.stringList();
}

std::string Sounds::stamp() {
    std::lock_guard<std::mutex> g(m_);
    read();
    return stamp_;
}

bool Sounds::has(const std::string& key) {
    std::lock_guard<std::mutex> g(m_);
    return tags_.count(key) != 0;
}

std::vector<std::string> Sounds::tags(const std::string& key) {
    std::lock_guard<std::mutex> g(m_);
    const auto it = tags_.find(key);
    return it == tags_.end() ? std::vector<std::string>() : it->second;
}

void Sounds::add(const std::map<std::string, std::vector<std::string>>& measured) {
    std::lock_guard<std::mutex> g(m_);
    read();
    Value v = Value::object();
    for (auto& [key, tags] : measured) tags_[key] = tags;
    for (auto& [key, tags] : tags_) v.members.emplace_back(key, Value::strings(tags));
    const std::string text = synp::json::stringify(v, 0);
    writeFile(path_, std::vector<uint8_t>(text.begin(), text.end()));
}

} // namespace fsvr
