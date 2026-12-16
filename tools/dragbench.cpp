// dragbench: how fast the effects' plots follow the pointer. The real skin and processor over a windowless editor, and a
// pointer that drags each plot's handle for half a second, on the clocks a window runs the editor by. For each kind of
// plot it prints
//   held   how long one move holds the editor up, painting included: the middle one, the slowest but for one in a hundred, the slowest
//   exact  from the last move until the plot shows the effect as it is then set: the middle one and the slowest
//   build/<dir>/Release/dragbench [types]      every type, or only each block's first so many (docs/performance.md)
#include <hollow/hollow.h>
#include "core/core.h"
#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <thread>
#include <vector>

using namespace hollow;
using Clock = std::chrono::steady_clock;

static double since(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }

struct Bench {
    std::shared_ptr<Skin> skin = loadSkin();
    std::unique_ptr<State> st = std::make_unique<State>(skinParams(*skin));
    std::unique_ptr<Processor> proc = createProcessor(*st);
    Gui gui{skin.get(), *st, nullptr};
    std::vector<float> l = std::vector<float>(512), r = std::vector<float>(512);
    Clock::time_point ticked = Clock::now(), framed = ticked;

    Bench() { proc->prepare(48000, 512); }
    void clocks() {                              // what a window's timers would have called by now
        if (since(ticked) >= 33) ticked = Clock::now(), gui.tick();
        if (since(framed) >= 1000.0 / 60) framed = Clock::now(), gui.frame();
    }
    void run(double ms) {
        for (const auto from = Clock::now(); since(from) < ms; std::this_thread::sleep_for(std::chrono::milliseconds(1))) {
            float* out[2] = {l.data(), r.data()};
            proc->process(nullptr, out, 512);
            clocks();
            gui.pixels();
        }
    }
    void set(const std::string& id, double v) { if (const int i = st->indexOf(id); i >= 0) st->set((size_t)i, v); }
    void click(const std::string& path) {
        Rect at;
        if (!gui.widgetRect(path, at)) return;
        gui.mouseMove(at.x + at.w / 2, at.y + at.h / 2, false);
        gui.mouseDown(at.x + at.w / 2, at.y + at.h / 2, false, false, false);
        gui.mouseUp(at.x + at.w / 2, at.y + at.h / 2, false);
    }
    std::vector<uint32_t> picture(const Rect& at) {
        const auto& px = gui.pixels();
        std::vector<uint32_t> p;
        for (int y = at.y; y < at.y + at.h; ++y) p.insert(p.end(), &px[(size_t)y * gui.width() + at.x], &px[(size_t)y * gui.width() + at.x] + at.w);
        return p;
    }
};

int main(int argc, char** argv) {
    const int most = argc > 1 ? std::atoi(argv[1]) : 100;
    Bench b;
    b.run(1500);
    b.click("tab_effects");
    b.run(200);
    b.click("pages/fx_show_graphs");
    b.run(200);
    struct Times { std::vector<double> held, exact; std::string slowest; double worst = 0; };
    std::map<std::string, Times> all;
    for (auto [block, types] : {std::pair<std::string, int>{"rev", 17}, {"var", 29}, {"ins", 41}})
        for (int t = 1; t < std::min(types, most + 1); ++t) {
            b.set("fx." + block + ".type", t);
            b.run(300);
            std::vector<Gui::Probe> plots;
            for (auto& p : b.gui.probes())
                if (p.path.find("/" + block + "_") != std::string::npos &&
                    (p.w->customKind == "taps" || p.w->customKind == "sweep" || p.w->customKind == "drive" || p.w->customKind == "decay" || p.w->customKind == "eq"))
                    plots.push_back(p);
            for (auto& p : plots) {
                const std::string kind = p.w->customKind == "sweep" ? "sweep " + p.w->json["show"].str() : p.w->customKind;
                Times& to = all[kind];
                int x = p.r.x + p.r.w / 2, y = p.r.y + p.r.h / 2;
                b.gui.mouseMove(x, y, false);
                b.gui.mouseDown(x, y, false, false, false);
                for (int i = 0; i < 60; ++i) {   // a pointer at 125 Hz
                    const auto from = Clock::now();
                    b.gui.mouseMove(x += i < 30 ? 1 : -1, y += i % 4 < 2 ? 1 : -1, false);
                    b.gui.pixels();
                    b.clocks();
                    b.gui.pixels();
                    to.held.push_back(since(from));
                    if (std::getenv("DRAG") && since(from) > 20) std::printf("%s move %d: %.1f ms\n", p.path.c_str(), i, since(from));
                    while (since(from) < 8) std::this_thread::yield();
                }
                const auto last = Clock::now();
                double exact = 0;
                for (auto was = b.picture(p.r); since(last) < 1200; std::this_thread::sleep_for(std::chrono::milliseconds(1))) {
                    b.clocks();
                    if (auto now = b.picture(p.r); now != was) was = std::move(now), exact = since(last);
                }
                b.gui.mouseUp(x, y, false);
                to.exact.push_back(exact);
                if (exact > to.worst) to.worst = exact, to.slowest = p.path;
            }
        }
    std::printf("%-13s %6s  %24s  %16s\n", "plot", "plots", "held ms", "exact after ms");
    for (auto& [kind, t] : all) {
        std::sort(t.held.begin(), t.held.end()), std::sort(t.exact.begin(), t.exact.end());
        std::printf("%-13s %6zu  %6.1f %6.1f  max %5.1f  %6.0f  max %5.0f  %s\n", kind.c_str(), t.exact.size(), t.held[t.held.size() / 2], t.held[t.held.size() * 99 / 100], t.held.back(),
                    t.exact[t.exact.size() / 2], t.exact.back(), t.slowest.c_str());
    }
}
