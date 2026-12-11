#pragma once
// The browser's covers: a pack's or a patch's picture as the right column shows it.
//
// Any picture stb_image reads (PNG, JPEG, BMP, GIF; not WebP) is made at most kCoverSide pixels on its longer
// side, and an SVG drawn kCoverSide pixels on its longer side by nanosvg (its shapes, strokes and gradients; no
// text), and written as a PNG into <temp>/FSVR-covers, named by a hash of where it came from and that file's
// size and time, so it is made once until its file changes. The work is done on a thread of its own, one picture
// at a time, the one asked for last first: a picture asked for and then left behind is not made. The folder keeps
// its kCoverFiles newest files.
#include <condition_variable>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <thread>

namespace fsvr {

constexpr int kCoverSide = 480;
constexpr int kCoverFiles = 300;

class Covers {
public:
    explicit Covers(std::string folder = "");   // "" for <temp>/FSVR-covers
    ~Covers();
    Covers(const Covers&) = delete;
    Covers& operator=(const Covers&) = delete;

    // The PNG to show for a picture: a file's path, or a zip's path, '|' and the entry's name (a .synpack's cover,
    // a patch file's image). Its path once made; "" while it is on its way, and for one that cannot be made, which
    // failed() tells apart. Asks for it when it is not made yet.
    std::string of(const std::string& source);
    bool failed(const std::string& source);
    const std::string& folder() const { return folder_; }

private:
    std::string folder_;
    std::mutex m_;
    std::condition_variable cv_;
    std::string want_;            // the picture asked for last and not yet made
    std::string making_;          // the one being made now
    std::set<std::string> bad_;   // the PNGs that could not be made, by their path
    bool quit_ = false;
    std::thread worker_;

    std::string target(const std::string& source) const;   // its PNG's path, "" when the source is not there
    void run();
    bool make(const std::string& source, const std::string& png);
    void prune();
};

} // namespace fsvr
