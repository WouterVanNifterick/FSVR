// check_gui: the FSVR editor end to end without a window. The real skin and the real processor, one Hollow
// Gui over them, driven as a mouse and a keyboard would drive it: widgets found by name, clicks, drags,
// right-clicks and typing, then the params, text data, menus and modals checked. The top bar's menus and
// toggles, the keyboard's lit keys, every page by its tab, the Operators tab's sub-tabs or the operator column's buttons, the operator panel,
// the waveform the engine draws for it, its Form header and its frequency box, the skin's keyboard shortcuts and the tooltips that name them,
// the focus (a press, Tab, the arrows, the Page keys, Home, End, Enter and Escape on a number, a knob, a dropdown, a list and a dialog's fields),
// the Parts page's steppers, keyboard, velocity curve and Poly/Mono radios, copy and paste of an operator, an envelope and a part, the
// Fseq speed's steppers across the values it skips, the browser and its right-click menus, every dialog, the modal's veil,
// Escape and close X, the close prompt, the Options page (the scales, the keyboard's two layouts, Modern EG Labels, the Init
// Patch, Turn off all Effects, Init Current Patch, Init All and Quality / Speed) and the About box; then a sweep of every page's
// dials, faders, dropdowns and toggles. Exits non-zero on any failure.
//   build/<dir>/Release/check_gui      (ctest runs it as "gui")
// With FSVR_GUI_SHOTS set to a folder it also saves the window as a PNG at each u.shot("name"), to look at.
#include <hollow/hollow.h>
#include "core/core.h"
#include "synp/synp.h"
#include <map>
#include <cctype>
#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <string>
#include <thread>
#include <vector>

#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STB_IMAGE_WRITE_STATIC
#if defined(_MSC_VER)
#pragma warning(push, 0)
#endif
#include "stb/stb_image_write.h"
#if defined(_MSC_VER)
#pragma warning(pop)
#endif

using namespace hollow;
namespace fs = std::filesystem;

static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { std::printf("check_gui: FAIL line %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++fails; } } while (0)

struct Ui {   // one instance and its editor, run a block and a GUI tick at a time
    std::shared_ptr<Skin> skin = loadSkin();
    std::unique_ptr<State> st = std::make_unique<State>(skinParams(*skin));
    std::unique_ptr<Processor> proc = createProcessor(*st);
    Gui gui{skin.get(), *st, nullptr};
    std::vector<float> l = std::vector<float>(512), r = std::vector<float>(512);
    Ui() { proc->prepare(48000, 512); }

    void run(int n = 1) {
        float* out[2] = {l.data(), r.data()};
        for (int k = 0; k < n; ++k) {
            proc->process(nullptr, out, 512);
            gui.tick();
        }
        gui.pixels();   // paints what changed, so a paint that breaks shows up here
    }
    template <class F> bool until(F done, int ms = 10000) {
        for (auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(ms); std::chrono::steady_clock::now() < end;) {
            run();
            if (done()) return true;
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        return false;
    }
    void settle() { until([] { return false; }, 200); }   // the worker's ~30 Hz tick reaches what was just done
    // Opens the Save modal from a menu or button and waits for the processor to fill it in: the name and bank
    // name cleared first, so a value left from an earlier save never passes for the new one.
    bool openSave(const std::function<void()>& open) {
        st->setData("save.name", "");
        st->setData("save.bank_name", "");
        open();
        const bool ok = until([&] { return gui.modal() == "dialog_save" && !data("save.name").empty() && !data("save.bank_name").empty(); });
        settle();
        return ok;
    }

    int at(const std::string& id) const { return st->indexOf(id); }
    double get(const std::string& id) const { return at(id) >= 0 ? st->get((size_t)at(id)) : -1e9; }
    void set(const std::string& id, double v) { if (at(id) >= 0) st->set((size_t)at(id), v); }
    std::string data(const std::string& k) const { return st->data(k); }
    int lines(const std::string& k) const { std::string d = st->data(k); return (int)std::count(d.begin(), d.end(), '\n'); }
    bool shows(const std::string& path) { Rect r; return gui.widgetRect(path, r); }
    void shot(const char* name) {   // the window as a PNG in FSVR_GUI_SHOTS, when it is set
        const char* dir = std::getenv("FSVR_GUI_SHOTS");
        if (!dir) return;
        const auto& px = gui.pixels();
        std::vector<uint8_t> rgba;
        for (uint32_t p : px) rgba.insert(rgba.end(), {uint8_t(p >> 16), uint8_t(p >> 8), uint8_t(p), 255});
        stbi_write_png((fs::path(dir) / (std::string(name) + ".png")).string().c_str(), gui.width(), gui.height(), 4, rgba.data(), gui.width() * 4);
    }
    std::string ui() const { return gui.uiJson(); }

    bool rect(const std::string& path, Rect& r) {
        if (gui.widgetRect(path, r)) return true;
        std::printf("check_gui: FAIL: no visible widget %s\n", path.c_str());
        ++fails;
        return false;
    }
    void clickAt(int x, int y, bool dbl = false) {
        gui.mouseMove(x, y, false);
        gui.mouseDown(x, y, false, dbl, false);
        gui.mouseUp(x, y, false);
        run(2);
    }
    bool click(const std::string& path) {
        Rect r;
        if (!rect(path, r)) return false;
        clickAt(r.x + r.w / 2, r.y + r.h / 2);
        return true;
    }
    // A press with Shift or Ctrl (Cmd on a Mac) held: a list's picks.
    void clickWith(int x, int y, bool shift, bool ctrl) {
        gui.mouseMove(x, y, false);
        gui.mouseDown(x, y, false, false, shift, ctrl);
        gui.mouseUp(x, y, false);
        run(2);
    }
    void rclickAt(int x, int y) {
        gui.mouseMove(x, y, false);
        gui.mouseDown(x, y, true, false, false);
        gui.rightUp(x, y, false);
        run(2);
    }
    // A list's row pitch and row height, as its skin gives them.
    std::pair<int, int> rowsOf(const std::string& list) {
        for (const auto& p : gui.probes())
            if (p.path == list && p.w) return {p.w->rowHeight + p.w->rowGap, p.w->rowHeight};
        std::printf("check_gui: FAIL: no list %s\n", list.c_str());
        ++fails;
        return {25, 23};
    }
    // How many whole rows a list shows.
    int fits(const std::string& list) {
        Rect r;
        if (!gui.widgetRect(list, r)) return -1;
        const auto [pitch, high] = rowsOf(list);
        return (r.h - high) / pitch + 1;
    }
    // A list's row n, counted from the list's top as it is scrolled.
    bool row(const std::string& list, int n, bool right = false) {
        Rect r;
        if (!rect(list, r)) return false;
        const auto [pitch, high] = rowsOf(list);
        const int x = r.x + 60, y = r.y + n * pitch + high / 2;
        if (right) rclickAt(x, y);
        else clickAt(x, y);
        return true;
    }
    // The Filters column's row by its id ("s:1" Starred, "c:3" Piano, "f:5" Bright, "h:0" the Marks header), pressed;
    // the column unscrolled, so a row past the first 22 needs a section above it folded.
    bool filter(const std::string& id) {
        const int n = lineOf("live.browse.filters", id);
        CHECK(n > 0 && n <= fits("pages/library/filters"), "the Filters column has %s at row %d", id.c_str(), n);
        return n > 0 && row("pages/library/filters", n - 1);
    }
    bool tabLit(const std::string& tab) {   // a page tab sunk into the well (its grey floor), not raised (the bright aqua)
        Rect r;
        if (!gui.widgetRect(tab, r)) return false;
        const uint32_t p = gui.pixels()[(size_t)(r.y + r.h / 3) * gui.width() + r.x + 12];
        return (77 * (p >> 16 & 255) + 150 * (p >> 8 & 255) + 29 * (p & 255)) >> 8 < 180;
    }
    bool lit(const std::string& list, int n) {   // row n drawn in the browser's lit green (its selectFill)
        Rect r;
        if (!gui.widgetRect(list, r)) return false;
        const auto& px = gui.pixels();
        const auto [pitch, high] = rowsOf(list);
        const int x = r.x + r.w - 20, y = r.y + n * pitch + high / 2;
        return (px[(size_t)y * gui.width() + x] & 0xffffff) == 0x82ca9c;
    }
    void drag(int x, int y, int dx, int dy) {
        gui.mouseMove(x, y, false);
        gui.mouseDown(x, y, false, false, false);
        for (int k = 1; k <= 8; ++k) gui.mouseMove(x + dx * k / 8, y + dy * k / 8, false);
        gui.mouseUp(x + dx, y + dy, false);
        run(2);
    }
    // Into the field being edited: all of it replaced, then Enter. A character is delivered the way a
    // platform delivers it, the key first and then the character it typed, which only arrives because the
    // key left it to come (charPending): a key the editor spends takes its character with it. With a stored
    // key, after each character the text data under it must already hold what was typed so far, as a field
    // that commits "typing" does.
    void typeKeys(const std::string& text, const char* stored = nullptr) {
        gui.keyDown(KeySelectAll, false, true);
        for (size_t k = 0; k < text.size(); ++k) {
            const char c = text[k];
            const unsigned ch = c >= 'a' && c <= 'z' ? (unsigned)(c - 'a' + 'A')   // the key, as a platform reports it
                              : (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '-' || c == '.' || c == ',' ? (unsigned)c : 0;
            gui.keyDown(KeyNone, false, false, false, ch);
            CHECK(gui.charPending(), "typing \"%s\": the key for '%c' took its own character", text.c_str(), c);
            if (gui.charPending()) gui.keyChar((unsigned char)c);
            if (stored) CHECK(data(stored) == text.substr(0, k + 1), "typing \"%s\": %s holds \"%s\" after '%c'", text.c_str(), stored, data(stored).c_str(), c);
        }
    }
    void type(const std::string& text) {
        typeKeys(text);
        gui.keyDown(KeyEnter, false, false);
        run(2);
    }
    // The same, left with Tab: in a dialog Enter would press its default button as well.
    void fill(const std::string& text) {
        typeKeys(text);
        gui.keyDown(KeyTab, false, false);
        run(2);
    }
    // How many of a browser list's rows hold text, counted from the list's top as it is scrolled, the last
    // one cut by the list's bottom left out: the rows past the data are drawn too, in the same fill, but empty.
    // The list's outer 3 px are left out, where the focus ring runs when the list has the keyboard.
    int shownRows(const std::string& list) {
        Rect r;
        if (!gui.widgetRect(list, r)) return -1;
        const auto& px = gui.pixels();
        int n = 0;
        const auto [pitch, high] = rowsOf(list);
        for (int k = 0; k * pitch + high <= r.h; ++k) {
            bool ink = false;
            for (int y = std::max(r.y + k * pitch, r.y + 3); y < r.y + k * pitch + high && !ink; ++y)
                for (int x = r.x + 3; x < r.x + 252 && !ink; ++x) {
                    const uint32_t p = px[(size_t)y * gui.width() + x] & 0xffffff;
                    ink = p != 0x434f50 && p != 0x82ca9c && p != 0x3a4546;
                }
            n += ink;
        }
        return n;
    }
    // One chord on a letter or a digit, as a platform would deliver it. True when the editor used the key;
    // false means it stays the host's.
    bool chord(char ch, bool shift, bool alt) {
        const bool used = gui.keyDown(KeyNone, shift, false, alt, (unsigned char)ch);
        run(2);
        return used;
    }
    bool altKey(char ch) { return chord(ch, false, true); }
    bool shiftKey(char ch) { return chord(ch, true, false); }
    // One press of an Alt chord delivered twice, as a host that both forwards through its plug-in API and
    // lets the key reach the window sends it. Back to back with nothing in between, so the window the second
    // copy has to fall inside is not a race against however long a paint takes. True when both were ours.
    bool altKeyTwice(char ch) {
        const bool a = gui.keyDown(KeyNone, false, false, true, (unsigned char)ch, false);
        const bool b = gui.keyDown(KeyNone, false, false, true, (unsigned char)ch, true);
        run(2);
        return a && b;
    }
    bool menuIs(const std::vector<std::string>& want, const char* what) {
        const auto got = gui.menuLabels();
        std::string g;
        for (auto& s : got) g += "[" + s + "]";
        CHECK(got == want, "%s: the menu reads %s", what, g.c_str());
        return got == want;
    }
    bool choose(const std::string& label) {
        const bool ok = gui.chooseMenu(label);
        CHECK(ok, "no menu item \"%s\" to choose", label.c_str());
        run(2);
        return ok;
    }
    // Field n (from 1) of line `line` (from 1) of a text data key; "" when it has none.
    std::string field(const std::string& key, int line, int n) const {
        const std::string d = st->data(key);
        size_t p = 0;
        for (int k = 1; k < line && p < d.size(); ++k) p = std::min(d.find('\n', p), d.size()) + 1;
        const std::string l = p < d.size() ? d.substr(p, std::min(d.find('\n', p), d.size()) - p) : std::string();
        size_t a = 0;
        for (int k = 1; k < n && a <= l.size(); ++k) a = std::min(l.find('\t', a), l.size()) + 1;
        return a <= l.size() ? l.substr(a, std::min(l.find('\t', a), l.size()) - a) : std::string();
    }
    // The tooltip over row n of a list, the pointer moved there.
    std::string rowTip(const std::string& list, int n) {
        Rect r;
        if (!rect(list, r)) return {};
        const auto [pitch, high] = rowsOf(list);
        gui.mouseMove(r.x + 60, r.y + n * pitch + high / 2, false);
        run(1);
        return gui.tipOf(list);
    }
    // The open menu's "Analyse N New Sounds", N read off it; -1 when it has none.
    int newSounds() const {
        for (auto& l : gui.menuLabels())
            if (l.rfind("Analyse ", 0) == 0 && l.find(" New Sound") != std::string::npos) return std::atoi(l.c_str() + 8);
        return -1;
    }
    static std::string analyseNew(int n) { return "Analyse " + std::to_string(n) + (n == 1 ? " New Sound" : " New Sounds"); }
    int lineOf(const std::string& key, const std::string& first) const {   // 1 + the line whose first field is first
        std::string d = st->data(key);
        int n = 1;
        for (size_t p = 0; p < d.size(); ++n) {
            size_t e = d.find('\n', p), t = d.find('\t', p);
            if (d.substr(p, (t < e ? t : e) - p) == first) return n;
            p = e + 1;
        }
        return 0;
    }
};

static const char* const kModal = "hollow_modal/";

int main() {
    const fs::path tmp = fs::temp_directory_path() / ("fsvr_check_gui_" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));   // runs side by side
    std::error_code ec;
    fs::remove_all(tmp, ec);
    fs::create_directories(tmp / "Library");
#ifdef _WIN32
    _putenv_s("FSVR_LIBRARY", (tmp / "Library").u8string().c_str());
#else
    setenv("FSVR_LIBRARY", (tmp / "Library").u8string().c_str(), 1);
#endif
    {
        Ui u;
        const std::string M = kModal;
        CHECK(u.until([&] { return u.data("perf.name") == "Zap !"; }), "A001 did not load (\"%s\")", u.data("perf.name").c_str());
        CHECK(u.until([&] { return u.data("live.lcd.perf") == "A001 Zap !"; }), "the LCD reads \"%s\" for A001", u.data("live.lcd.perf").c_str());
        {   // a performance name from the host's sysex reaches the LCD, not just the parts' voices
            const uint8_t x[10] = {0xF0, 0x43, 0x10, 0x5E, 0x10, 0x00, 0x00, 0x00, 'X', 0xF7}, z[10] = {0xF0, 0x43, 0x10, 0x5E, 0x10, 0x00, 0x00, 0x00, 'Z', 0xF7};
            u.proc->midi(0, x, 10);
            CHECK(u.until([&] { return u.data("live.lcd.perf") == "Xap !"; }), "a sysex name left the LCD at \"%s\"", u.data("live.lcd.perf").c_str());
            u.proc->midi(0, z, 10);
            CHECK(u.until([&] { return u.data("live.lcd.perf") == "A001 Zap !"; }), "the LCD did not come back to A001 (\"%s\")", u.data("live.lcd.perf").c_str());
        }
        {   // a restored session publishes the LCD again: State::load clears the live data it was cached against
            u.st->load(u.st->save());
            CHECK(u.until([&] { return u.data("live.lcd.perf") == "A001 Zap !"; }), "a restored session left the LCD at \"%s\"", u.data("live.lcd.perf").c_str());
        }
        {   // a note played on the editor's own keyboard lights the MIDI lamp, as a host's note does
            const unsigned was = u.st->midiInCount();
            const uint8_t on[3] = {0x90, 60, 1}, off[3] = {0x80, 60, 0};
            u.st->pushMidi(on, 3);
            u.st->pushMidi(off, 3);
            CHECK(u.st->midiInCount() == was + 2, "a note from the editor did not count as MIDI in");
        }

        // ---- the top bar ------------------------------------------------------------------------------
        if (u.click("topbar/save_menu"))
            u.menuIs({"Save", "Save As...", "-", "Export Current Preset...", "Export to FS1R SysEx..."}, "Save");
        u.gui.keyDown(KeyEscape, false, false);
        CHECK(u.gui.menuLabels().empty(), "Escape left the Save menu open");
        if (u.click("topbar/import_menu")) u.menuIs({"Import..."}, "Import");
        u.gui.keyDown(KeyEscape, false, false);
        {   // its one entry opens a dialog of several files to the import key, every kind of patch file and any file
            const Action* a = nullptr;
            for (auto& w : u.gui.skin().views.at("topbar").widgets)
                if (w.name == "import_menu" && w.items.size() == 1) a = &w.items[0].action;
            std::string types;
            if (a)
                for (auto& t : a->vars) types += ";" + t.second;
            types += ";";
            CHECK(a && a->type == Action::File && a->target == "open" && a->key == "patch.import" && a->multiple, "Import... is not an open of several files to patch.import");
            for (const char* t : {"syx", "fs1", "synp", "fsvr", "mid", "ini", "bin", "dat", "dx7voice", "*"})
                CHECK(types.find(";" + std::string(t) + ";") != std::string::npos, "Import...'s dialog does not list %s (%s)", t, types.c_str());
        }
        // With nothing of ours open, Escape is nobody's: the platform forwards exactly what keyDown refuses,
        // and a host closing the plug-in's window on Escape is what that forwarding is for.
        CHECK(!u.gui.keyDown(KeyEscape, false, false), "Escape with nothing open was taken from the host");

        const int tall = u.gui.height();
        u.click("topbar/show_editor");
        CHECK(u.get("gui.hide_editor") == 1 && u.gui.height() < tall, "Editor did not hide the editor (%d px)", u.gui.height());
        u.click("topbar/show_editor");
        CHECK(u.get("gui.hide_editor") == 0 && u.gui.height() == tall, "Editor did not bring it back (%d px)", u.gui.height());
        u.click("topbar/show_keys");
        CHECK(u.get("gui.hide_keys") == 1 && u.gui.height() < tall, "Keys did not hide the keyboard");
        u.click("topbar/show_keys");
        CHECK(u.gui.height() == tall, "Keys did not bring it back");

        // The keyboard lights a key from its note on to its note off and follows no sustain pedal.
        {
            const uint8_t pedalDown[3] = {0xb0, 64, 127}, on[3] = {0x90, 60, 100}, off[3] = {0x80, 60, 0}, pedalUp[3] = {0xb0, 64, 0};
            u.st->midiIn(pedalDown, 3);
            u.st->midiIn(on, 3);
            CHECK(u.st->noteHeld(60), "a note on did not light its key");
            u.st->midiIn(off, 3);
            CHECK(!u.st->noteHeld(60), "a key stayed lit past its note off while the sustain pedal was down");
            u.st->midiIn(pedalUp, 3);
        }

        u.click("topbar/part_3");
        CHECK(u.ui().find("\"part\":\"p3\"") != std::string::npos, "Part 3 did not select part 3");
        u.click("topbar/part_1");
        u.click("topbar/knobs_kn");
        CHECK(u.shows("topbar/kn1") && !u.shows("topbar/attack"), "KN did not show KN1 to KN4");
        u.click("topbar/knobs_tone");
        CHECK(u.shows("topbar/attack") && !u.shows("topbar/kn1"), "Tone did not show the part's knobs");

        // The scales are the skin's, each drawn at its own size rather than the 1x canvas magnified, picked on the
        // Options page, where the window's own is lit.
        const int wide = u.gui.width();
        u.click("tab_options");
        u.click("pages/list/display/scale_200");
        CHECK(u.gui.zoom() == 2 && u.gui.scale() == 1 && u.gui.width() == 2 * wide, "200%% drew %d px wide at %gx (%d repeats), not %d",
              u.gui.width(), u.gui.zoom(), u.gui.scale(), 2 * wide);
        CHECK(u.ui().find("\"scale\":2,") != std::string::npos, "the session does not keep 200%%");
        u.click("pages/list/display/scale_75");
        CHECK(u.gui.zoom() == 0.75 && u.shows("tab_parts"), "75%% did not draw the window");
        u.click("pages/list/display/scale_100");
        CHECK(u.gui.zoom() == 1 && u.gui.width() == wide, "100%% came back %d px wide, not %d", u.gui.width(), wide);
        // The standalone on a 150% display: 100% is drawn at 1.5x and is still 100%, saved and shown.
        u.gui.setDisplayScale(1.5);
        CHECK(u.gui.zoom() == 1.5 && u.gui.picked() == 1 && u.ui().find("\"scale\":1,") != std::string::npos,
              "100%% on a 150%% display drew at %gx and kept %g", u.gui.zoom(), u.gui.picked());
        u.gui.setDisplayScale(1);
        CHECK(u.gui.zoom() == 1 && u.gui.width() == wide, "back on a 100%% display, 100%% drew at %gx", u.gui.zoom());
        {
            // Ctrl with minus or plus steps through the skin's scales, wrapping at either end, and Ctrl with
            // period steps up too. Ctrl+Shift+= is the plus key as it comes when Shift types its +.
            auto ctrlKey = [&](char ch, bool shift) {
                const bool used = u.gui.keyDown(KeyNone, shift, true, false, (unsigned char)ch);
                u.run(2);
                return used;
            };
            for (double s : {1.5, 2.0, 0.5, 0.75, 1.0})
                CHECK(ctrlKey('=', false) && u.gui.picked() == s, "Ctrl+= went to %gx, not %gx", u.gui.picked(), s);
            CHECK(ctrlKey('-', false) && u.gui.picked() == 0.75, "Ctrl+- went from 1x to %gx, not 0.75x", u.gui.picked());
            CHECK(ctrlKey('=', true) && u.gui.picked() == 1, "Ctrl+Shift+= went from 0.75x to %gx, not 1x", u.gui.picked());
            CHECK(ctrlKey('.', false) && u.gui.picked() == 1.5 && u.gui.zoom() == 1.5, "Ctrl+. went from 1x to %gx, not 1.5x",
                  u.gui.picked());
            CHECK(u.ui().find("\"scale\":1.5,") != std::string::npos, "the session does not keep the scale Ctrl+. chose");
            CHECK(!u.chord('-', false, false) && !u.chord('.', false, false), "a bare - or . was taken from the host");
            u.click("pages/list/display/scale_100");
            CHECK(u.gui.picked() == 1 && u.gui.width() == wide, "100%% came back %d px wide after the shortcuts", u.gui.width());
        }
        {
            Rect a, b;   // the radio pair's lit tile is darker than its raised one, at the same point of each
            auto lum = [&](const Rect& r) { const uint32_t p = u.gui.pixels()[(size_t)(r.y + r.h / 2) * u.gui.width() + r.x + 4];
                                             return (77 * (p >> 16 & 255) + 150 * (p >> 8 & 255) + 29 * (p & 255)) >> 8; };
            CHECK(u.rect("pages/list/display/scale_100", a) && u.rect("pages/list/display/scale_50", b) && lum(a) != lum(b), "the window's scale is not lit apart from the others");
        }

        // Right-clicking empty space opens nothing: the scales are the Options page's.
        u.rclickAt(3, 3);
        CHECK(u.gui.menuLabels().empty(), "a right-click on empty space opened a menu");

        u.click("topbar/logo");   // About is a modal: in the window here, or in a window of its own where this one is a bar
        CHECK(u.gui.modal() == "dialog_about" && u.shows(M + "close_x"), "the logo did not open About (modal \"%s\")", u.gui.modal().c_str());
        u.click(M + "close_x");
        CHECK(u.gui.modal().empty(), "About's X did not close it");

        // ---- every page: the tabs, and the operator column's buttons ----------------------------------
        const std::pair<const char*, const char*> pages[] = {
            {"tab_parts", "page_parts"}, {"tab_performance", "page_master"}, {"tab_effects", "page_fx"}, {"tab_fseq", "page_fseq"},
            {"tab_quick", "page_quick"}, {"tab_operators", "page_operator"}, {"pages/subtabs/tab_all_ops", "page_all_ops"},
            {"pages/subtabs/tab_all_envs", "page_all_envs"}, {"pages/subtabs/tab_mod_matrix", "page_mod_matrix"},
            {"pages/subtabs/tab_key_scaling", "page_key_scaling"}, {"pages/subtabs/tab_filter", "page_filter"}, {"pages/subtabs/tab_pitch", "page_pitch"},
            {"pages/subtabs/tab_operator", "page_operator"}, {"opcol/page_all_ops", "page_all_ops"}, {"opcol/page_all_envs", "page_all_envs"},
            {"opcol/page_mod", "page_mod_matrix"}, {"opcol/page_keysc", "page_key_scaling"}, {"opcol/page_filter", "page_filter"},
            {"opcol/page_pitch", "page_pitch"}, {"opcol/edit", "page_operator"}, {"tab_options", "page_options"}, {"tab_browser", "page_library"}};
        for (auto& p : pages) {
            u.click(p.first);
            CHECK(u.ui().find(std::string("\"view\":\"") + p.second + "\"") != std::string::npos || (std::string(p.second) == "page_library" && u.shows("pages/library")),
                  "%s did not open %s", p.first, p.second);
            // The Operators tab stands for all seven of its pages, and sinks into the well for any of them.
            const bool expert = std::string(p.second) == "page_operator" || u.shows("pages/subtabs");
            CHECK(u.tabLit("tab_operators") == expert, "%s: the Operators tab is %s", p.second, expert ? "not lit" : "lit");
        }

        // ---- the Options page --------------------------------------------------------------------------
        {
            const fs::path dir = tmp;   // the library's parent, where the options live
            auto has = [&](const char* text) {
                std::ifstream f(dir / "Settings.json");
                return std::string(std::istreambuf_iterator<char>(f), {}).find(text) != std::string::npos;
            };
            u.click("tab_options");
            CHECK(u.shows("pages/list/display") && u.shows("pages/list/special") && !u.shows("pages/list/audio"), "Audio and MIDI shows outside the standalone");
            const int compact = u.gui.height();
            CHECK(u.shows("keys") && !u.shows("keys_top") && compact == 923, "the compact keyboard is not the default (%d px)", compact);
            u.click("pages/list/display/keys_top");
            CHECK(u.get("gui.keys_top") == 1 && u.gui.height() == 952 && u.shows("keys_top") && !u.shows("keys"),
                  "More Keys did not put the wheels over 88 keys (%d px)", u.gui.height());
            CHECK(u.until([&] { return has("\"keysTop\": 1"); }), "Settings.json did not follow More Keys");
            u.click("pages/list/display/keys_top");
            CHECK(u.gui.height() == compact && u.shows("keys") && !u.shows("keys_top"), "the compact keyboard did not come back (%d px)", u.gui.height());
            // Modern EG Labels: the column names and the Time and Level rows, in place of the T1 and L1 tags
            u.click("opcol/edit");
            CHECK(u.shows("pages/env_eg_t1_label") && !u.shows("pages/env_col_2"), "the EG boxes are not tagged T1 and L1 by default");
            u.click("tab_options");
            u.click("pages/list/display/eg_modern");
            u.click("opcol/edit");
            CHECK(u.shows("pages/env_col_2") && u.shows("pages/env_time_label") && !u.shows("pages/env_eg_t1_label"), "Modern EG Labels did not name the columns");
            u.click("opcol/page_pitch");
            CHECK(u.shows("pages/env_col_1") && !u.shows("pages/peg_l0_label"), "Modern EG Labels did not reach the Pitch page");
            u.click("tab_options");
            u.click("pages/list/display/eg_modern");
            CHECK(u.until([&] { return has("\"egModern\": 0"); }), "Settings.json did not follow Modern EG Labels");
            // Turn off all Effects
            u.set("fx.rev.type", 1), u.set("fx.var.type", 2), u.set("fx.ins.type", 3), u.set("fx.eq.low_gain", 6);
            u.click("pages/list/special/fx_off");
            CHECK(u.until([&] { return u.get("fx.rev.type") == 0 && u.get("fx.var.type") == 0 && u.get("fx.ins.type") == 0 && u.get("fx.eq.low_gain") == 0; }),
                  "Turn off all Effects left reverb %g, variation %g, insertion %g, low EQ %g", u.get("fx.rev.type"), u.get("fx.var.type"),
                  u.get("fx.ins.type"), u.get("fx.eq.low_gain"));
            // The Init Patch: the performance playing, then the factory's again
            CHECK(u.data("opt.init_name") == "A001 Zap ! (factory)", "the Init Patch reads \"%s\"", u.data("opt.init_name").c_str());
            u.set("perf.program", 4);
            CHECK(u.until([&] { return u.data("perf.name") == "Snow Decay"; }), "A005 did not load");
            u.click("pages/list/startup/init_set");
            CHECK(u.until([&] { return fs::exists(dir / "Init.synp") && u.data("opt.init_name") == "Snow Decay"; }),
                  "Use Current did not make Snow Decay the Init Patch (\"%s\")", u.data("opt.init_name").c_str());
            u.click("pages/list/startup/init_clear");
            CHECK(u.until([&] { return !fs::exists(dir / "Init.synp") && u.data("opt.init_name") == "A001 Zap ! (factory)"; }), "Use Factory left the Init Patch");
            // Init Current Patch asks first, then loads the Init Patch and leaves the system settings alone
            u.set("sys.pgm_mode", 1);
            u.set("perf.program", 2);
            CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "A003 did not load");
            u.click("pages/list/special/init_patch");
            CHECK(u.gui.modal() == "dialog_init_patch", "Init Current Patch did not ask (modal \"%s\")", u.gui.modal().c_str());
            u.click(M + "init");
            CHECK(u.until([&] { return u.gui.modal().empty() && u.data("perf.name") == "Zap !"; }) && u.get("sys.pgm_mode") == 1,
                  "Init Current Patch left %s, Multi %g", u.data("perf.name").c_str(), u.get("sys.pgm_mode"));
            // Init All asks first, then resets the system settings and loads the Init Patch
            u.set("perf.program", 2);
            CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "A003 did not load");
            u.click("pages/list/special/init_all");
            CHECK(u.gui.modal() == "dialog_init", "Init All did not ask (modal \"%s\")", u.gui.modal().c_str());
            u.click(M + "init");
            CHECK(u.until([&] { return u.gui.modal().empty() && u.get("sys.pgm_mode") == 0 && u.get("perf.program") == 0 && u.data("perf.name") == "Zap !"; }),
                  "Init All left Multi %g and %s", u.get("sys.pgm_mode"), u.data("perf.name").c_str());
            // Quality / Speed reaches the engine, which still plays at its cheapest
            u.set("opt.speed", 3);
            const uint8_t on[3] = {0x90, 60, 100}, off[3] = {0x80, 60, 0};
            u.proc->midi(0, on, 3);
            float peak = 0;
            for (int k = 0; k < 40; ++k) {
                u.run();
                for (float v : u.l) peak = std::max(peak, std::fabs(v));
            }
            u.proc->midi(0, off, 3);
            CHECK(peak > 1e-4f, "at Fastest the engine made no sound (peak %g)", peak);
            CHECK(u.until([&] { return has("\"speed\": 3"); }), "Settings.json did not follow Quality / Speed");
            u.set("opt.speed", 0);
            // 32 Filtered Voices is on by default and its toggle reaches Settings.json
            CHECK(u.get("opt.filter32") == 1, "32 Filtered Voices was not on by default");
            u.click("pages/list/special/filter32");
            CHECK(u.until([&] { return u.get("opt.filter32") == 0 && has("\"filter32\": 0"); }), "Settings.json did not follow 32 Filtered Voices");
            u.click("pages/list/special/filter32");
            // Polyphony's slider reaches Settings.json; check_plugin plays the notes past 32
            u.set("opt.poly", 3);
            CHECK(u.until([&] { return has("\"poly\": 3"); }), "Settings.json did not follow Polyphony");
            u.set("opt.poly", 0);
            u.shot("options");
        }

        // ---- the operator panel: it picks the operator the operator page shows, and draws the engine's wave
        u.click("opcol/op_6");
        CHECK(u.ui().find("\"op\":\"6\"") != std::string::npos, "the panel's 6 did not pick operator 6");
        u.click("opcol/edit");
        CHECK(u.ui().find("\"view\":\"page_operator\"") != std::string::npos && u.shows("pages/fm_matrix/op_6"),
              "Edit Operator did not open the operator page");
        {   // the selected box's ring is whole: its right side is inside the box, which clips it
            Rect r;
            if (u.rect("pages/fm_matrix/op_6", r)) {
                const uint32_t p = u.gui.pixels()[(size_t)(r.y + r.h / 2) * u.gui.width() + r.x + r.w - 1] & 0xffffff;
                CHECK(p == 0xe8f3ef, "the selected matrix box's ring has no right side (%06x)", p);
            }
        }
        {   // levels: a matrix box lights from the bottom of its art up, under its ring; a part's button shows the part's
            // output; an All Ops row its operator's level on the layer shown. Silenced first, so the processor's own
            // levels stay at 0 and publish nothing over the ones set here.
            u.set("gui.panic", 1);
            u.settle();
            u.set("gui.panic", 0);
            u.settle();
            auto px = [&](int x, int y) { return u.gui.pixels()[(size_t)y * u.gui.width() + x] & 0xffffff; };
            auto put = [&](const char* key, const char* v) { u.st->setData(key, v); u.run(); };
            Rect r;
            if (u.rect("pages/fm_matrix/op_6", r)) {
                const int x = r.x + 6, low = r.y + r.h * 3 / 4, high = r.y + r.h / 4;   // clear of the letter
                put("live.oplevel.v.p1.6", "0");
                const uint32_t low0 = px(x, low), high0 = px(x, high);
                put("live.oplevel.v.p1.6", "0.3");
                CHECK(px(x, low) != low0 && px(x, high) == high0, "a level of 0.3 did not light the bottom of op 6's box alone");
                put("live.oplevel.v.p1.6", "1");
                CHECK(px(x, high) != high0, "a full level did not light op 6's box to the top");
                CHECK(px(r.x + r.w - 1, r.y + r.h / 2) == 0xe8f3ef, "the lit box lost its ring");
                put("live.oplevel.v.p1.6", "0");
                CHECK(px(x, low) == low0, "op 6's box stayed lit at level 0");
            }
            put("live.partlevel.p1", "1");
            if (u.rect("topbar/part_1_level", r)) CHECK(px(r.x + 1, r.y) == 0x85d1a3 && px(r.x + 1, r.y + r.h - 1) == 0x85d1a3, "part 1's button shows no level");
            put("live.partlevel.p1", "0");
            if (u.rect("topbar/part_1_level", r)) CHECK(px(r.x + 1, r.y + r.h - 1) != 0x85d1a3, "part 1's button stayed lit at level 0");
            u.click("pages/subtabs/tab_all_ops");
            u.click("pages/unvoiced");
            put("live.oplevel.v.p1.1", "1");
            if (u.rect("pages/level_meter_1", r)) CHECK(px(r.x + 1, r.y) != 0x6e9eee, "All Ops row 1 shows the voiced level on the N layer");
            put("live.oplevel.v.p1.1", "0");
            put("live.oplevel.u.p1.1", "0.5");
            if (u.rect("pages/level_meter_1", r))
                CHECK(px(r.x + 1, r.y + r.h - 1) == 0x6e9eee && px(r.x + 1, r.y) != 0x6e9eee, "All Ops row 1 does not show half the unvoiced level on the N layer");
            put("live.oplevel.u.p1.1", "0");
            u.click("pages/voiced");
            u.click("pages/subtabs/tab_operator");
        }
        {   // FSVR#72: a double-click on an amount in the matrix sets it to 0, Op1's (default 99) too
            const double alg = u.get("voice.alg.p1"), lvl = u.get("op.1.v.level.p1");
            u.set("voice.alg.p1", 1);
            u.run(2);
            Rect r;
            if (u.rect("pages/fm_matrix/1_to_out", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2, true);
            CHECK(u.get("op.1.v.level.p1") == 0, "a double-click left Op1's output amount at %g", u.get("op.1.v.level.p1"));
            u.set("op.1.v.level.p1", lvl);
            u.set("voice.alg.p1", alg);
            u.run(2);
        }
        {   // OP Atten reads the FS1R's dB under Voiced, its value on Level's row; Level's fader stands under Noise
            const std::string db = u.st->text((size_t)u.at("op.6.v.carrier_corr.p1"), 15);
            CHECK(db == "-22.5", "OP Atten's last step reads \"%s\", not -22.5 dB", db.c_str());
            Rect att, lvl, fader, vb, nb;
            if (u.rect("pages/amp_v_value", att) && u.rect("pages/level_value", lvl) && u.rect("pages/level", fader) &&
                u.rect("pages/voiced", vb) && u.rect("pages/unvoiced", nb)) {
                auto mid2 = [](const Rect& r) { return 2 * r.x + r.w; };   // twice the centre, so a half pixel counts
                CHECK(att.y == lvl.y && att.h == lvl.h, "OP Atten's value and Level's are not on one row");
                CHECK(std::abs(mid2(att) - mid2(vb)) <= 2, "OP Atten is not under Voiced");
                CHECK(std::abs(mid2(fader) - mid2(nb)) <= 2, "Level's fader is not under Noise");
            }
        }
        {   // An operator the Fseq drives takes its level from the frame, not from Level, Amp Vel or the level key scaling, voiced or unvoiced, so those controls take no input then; with the operator's switch off, or the Fseq on another part, they still do
            const double fseqPart = u.get("fseq.part"), vsw = u.get("op.6.v.fseq_sw.p1"), usw = u.get("op.6.u.fseq_sw.p1");
            auto moves = [&](const std::string& path, const std::string& id) {   // a drag, up or down, changes the param
                Rect r;
                if (!u.rect(path, r)) return false;
                const double was = u.get(id);
                bool changed = false;
                for (int dy : {30, -30}) {
                    u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, dy);
                    changed = changed || u.get(id) != was;
                    u.set(id, was);
                }
                u.run(2);
                return changed;
            };
            struct Case { const char* what; int sw, part; bool live; };
            const Case cases[] = {{"on, the Fseq on part 1", 1, 1, false}, {"on, the Fseq on part 2", 1, 2, true}, {"off, the Fseq on part 1", 0, 1, true}};
            struct Control { const char* path; const char* param; };
            const Control voiced[] = {{"pages/level", "level"}, {"pages/level_value", "level"}, {"pages/amp_vel", "amp_vel"},
                                      {"pages/amp_vel_value", "amp_vel"}, {"opcol/level", "level"}, {"opcol/level_value", "level"}};
            const Control unvoiced[] = {{"pages/level", "level"}, {"pages/level_value", "level"}, {"pages/amp_vel", "amp_vel"},
                                        {"pages/amp_vel_value", "amp_vel"}, {"pages/amp_u_value", "level_key_scale"}};
            for (const char* layer : {"v", "u"}) {
                if (layer[0] == 'u') u.click("pages/unvoiced");
                for (const Case& c : cases) {
                    u.set(std::string("op.6.") + layer + ".fseq_sw.p1", c.sw);
                    u.set("fseq.part", c.part);
                    u.run(2);
                    const Control* first = layer[0] == 'v' ? voiced : unvoiced;
                    for (size_t k = 0; k < (layer[0] == 'v' ? std::size(voiced) : std::size(unvoiced)); ++k)
                        CHECK(moves(first[k].path, std::string("op.6.") + layer + "." + first[k].param + ".p1") == c.live,
                              "%s of operator 6 %s with its Fseq switch %s", first[k].path, c.live ? "does not move" : "moves", c.what);
                }
                u.set(std::string("op.6.") + layer + ".fseq_sw.p1", layer[0] == 'v' ? vsw : usw);
            }
            u.click("pages/voiced");
            if (u.click("pages/subtabs/tab_all_ops")) {   // the all-operators page's Level dial follows the same rule
                for (const Case& c : cases) {
                    u.set("op.6.v.fseq_sw.p1", c.sw);
                    u.set("fseq.part", c.part);
                    u.run(2);
                    CHECK(moves("pages/level_6", "op.6.v.level.p1") == c.live, "pages/level_6 %s with operator 6's Fseq switch %s", c.live ? "does not move" : "moves", c.what);
                }
                u.click("opcol/edit");
            }
            u.set("op.6.v.fseq_sw.p1", vsw);
            u.set("fseq.part", fseqPart);
            u.run(2);
        }
        CHECK(u.until([&] { return u.data("live.wave.p1.6").size() > 128; }), "the engine drew no wave for operator 6 (\"%s\")",
              u.data("live.wave.p1.6").substr(0, 40).c_str());
        CHECK(u.st->save().find("live.wave") == std::string::npos, "the panel's wave went into the saved session");
        u.click("opcol/op_1");
        {   // Form is the screen's header, a menu; the frequency a box under Ratio and Fixed whose steppers move Coarse
            const double form = u.get("op.1.v.form.p1"), mode = u.get("op.1.v.mode.p1"), coarse = u.get("op.1.v.coarse.p1");
            if (u.click("opcol/form")) u.menuIs({"Sine", "All 1", "All 2", "Odd 1", "Odd 2", "Res 1", "Res 2", "Formant"}, "the Form header's");
            u.choose("Formant");
            CHECK(u.get("op.1.v.form.p1") == 7, "Formant from the header left the form at %g", u.get("op.1.v.form.p1"));
            u.run();
            CHECK(u.shows("opcol/transpose") && u.shows("opcol/detune"), "Formant hid Detune or Transpose");
            CHECK(!u.shows("opcol/mode_ratio") && !u.shows("opcol/mode_fixed") && u.shows("opcol/fixed_mark"),
                  "Formant did not replace Ratio and Fixed with the Fixed mark");
            u.set("op.1.v.transpose.p1", -12);
            CHECK(u.get("op.1.v.transpose.p1") == -12, "Transpose did not take -12");
            CHECK(u.shows("opcol/wave_fixed") && !u.shows("opcol/wave_ratio") && u.shows("opcol/freq_hz_frmt"),
                  "Formant did not show the frequency in Hz");
            u.set("op.1.v.coarse.p1", 1);
            Rect r;
            if (u.rect("opcol/wave_fixed", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 2, "the frequency's up stepper left Coarse at %g, from 1", u.get("op.1.v.coarse.p1"));
            if (u.rect("opcol/wave_fixed", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 1, "the frequency's down stepper left Coarse at %g, from 2", u.get("op.1.v.coarse.p1"));
            u.set("op.1.v.form.p1", 0);
            u.set("op.1.v.mode.p1", 0);
            u.run();
            CHECK(u.shows("opcol/wave_ratio") && !u.shows("opcol/wave_fixed"), "Ratio did not show the frequency ratio");
            u.set("op.1.v.coarse.p1", 1);
            if (u.rect("opcol/wave_ratio", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 2, "the frequency's up stepper left Coarse at %g, from 1", u.get("op.1.v.coarse.p1"));
            if (u.rect("opcol/wave_ratio", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            CHECK(u.get("op.1.v.coarse.p1") == 1, "the frequency's down stepper left Coarse at %g, from 2", u.get("op.1.v.coarse.p1"));
            if (u.rect("opcol/wave_ratio", r)) {   // the ratio is read off Coarse and Fine, so Fine alone repaints it
                auto box = [&] {
                    std::vector<uint32_t> px;
                    for (int y = r.y; y < r.y + r.h; ++y)
                        px.insert(px.end(), u.gui.pixels().begin() + (size_t)y * u.gui.width() + r.x, u.gui.pixels().begin() + (size_t)y * u.gui.width() + r.x + r.w);
                    return px;
                };
                const double fine = u.get("op.1.v.fine.p1");
                u.set("op.1.v.fine.p1", 0);
                u.run();
                const auto before = box();
                u.set("op.1.v.fine.p1", 50);
                u.run();
                CHECK(box() != before, "Fine moved from 0 to 50 and the frequency ratio did not repaint");
                u.set("op.1.v.fine.p1", fine);
            }
            u.click("opcol/mode_fixed");
            CHECK(u.shows("opcol/wave_fixed") && !u.shows("opcol/wave_ratio") && u.shows("opcol/freq_hz_label"), "Fixed did not show the frequency in Hz");
            u.set("op.1.v.form.p1", form), u.set("op.1.v.mode.p1", mode), u.set("op.1.v.coarse.p1", coarse);
            u.run();
        }

        // ---- the keyboard shortcuts (skin.json "keys", issue #11) -------------------------------------
        {
            auto opened = [&](const char* view) {
                return u.ui().find(std::string("\"view\":\"") + view + "\"") != std::string::npos ||
                       (std::string(view) == "page_library" && u.shows("pages/library"));
            };
            const std::pair<char, const char*> chords[] = {
                {'E', "page_all_envs"},   {'O', "page_all_ops"}, {'M', "page_mod_matrix"}, {'K', "page_key_scaling"},
                {'F', "page_filter"},     {'P', "page_pitch"},   {'X', "page_fx"},         {'S', "page_fseq"},
                {'Z', "page_quick"},      {'T', "page_parts"},   {'R', "page_master"},     {'B', "page_library"}};
            for (auto& c : chords) {
                CHECK(u.altKey(c.first), "Alt+%c was not used", c.first);
                CHECK(opened(c.second), "Alt+%c did not open %s", c.first, c.second);
            }
            for (char n = '1'; n <= '8'; ++n) {   // the operator pages
                CHECK(u.altKey(n), "Alt+%c was not used", n);
                CHECK(opened("page_operator") && u.ui().find(std::string("\"op\":\"") + n + "\"") != std::string::npos,
                      "Alt+%c did not open operator %c's page", n, n);
            }
            // Alt+N steps the voiced/unvoiced var and wraps back on the second press, N being the FS1R's own mark for an unvoiced operator.
            CHECK(u.altKey('N') && u.ui().find("\"layer\":\"u\"") != std::string::npos, "Alt+N did not show the unvoiced operators");
            CHECK(u.altKey('N') && u.ui().find("\"layer\":\"v\"") != std::string::npos, "Alt+N twice did not go back to the voiced ones");
            for (char n = '1'; n <= '4'; ++n) {   // Shift+1..4 pick the part, whatever page is up
                CHECK(u.shiftKey(n), "Shift+%c was not used", n);
                CHECK(u.ui().find(std::string("\"part\":\"p") + n + "\"") != std::string::npos, "Shift+%c did not select part %c", n, n);
            }
            u.shiftKey('1');
            // A host that forwards a chord through its plug-in API and also lets it reach the window delivers
            // one press twice (seen with Shift+digit). Alt+N cycles, so acting twice would land back
            // where it started and look like nothing happened: the second copy is ours but must not act.
            CHECK(u.altKeyTwice('N'), "a copy of Alt+N was handed back to the host");
            CHECK(u.ui().find("\"layer\":\"u\"") != std::string::npos, "one press of Alt+N delivered twice cycled twice");
            CHECK(u.altKey('N') && u.ui().find("\"layer\":\"v\"") != std::string::npos,
                  "the press after a doubled one did not act, so the guard swallowed a real press");

            // What the skin does not bind stays the host's, so a DAW keeps its own keys.
            CHECK(!u.altKey('U'), "Alt+U was taken though the voiced/unvoiced chord is Alt+N");
            CHECK(!u.altKey('Q'), "Alt+Q was taken though nothing binds it");
            CHECK(!u.chord('F', false, false), "a bare F was taken for Alt+F");
            CHECK(!u.chord('F', true, false), "Shift+F was taken for Alt+F");
            CHECK(!u.chord('5', true, false), "Shift+5 was taken though only Shift+1 to 4 are bound");

            // Every shortcut names itself in the tooltip of the control that does the same thing, so the chord
            // is never written out twice and never hides. The wording of a tip is the skin's to change, so
            // only the chord it ends with is checked here, and that it kept the words it had.
            u.click("tab_quick");
            auto tipEnds = [&](const char* path, const char* chord) {
                const std::string got = u.gui.tipOf(path), want = std::string(" (") + chord + ")";
                CHECK(got.size() > want.size() && got.compare(got.size() - want.size(), want.size(), want) == 0,
                      "%s reads \"%s\", not something ending \"%s\"", path, got.c_str(), want.c_str());
            };
            tipEnds("opcol/page_filter", "Alt+F");
            tipEnds("tab_effects", "Alt+X");
            tipEnds("tab_browser", "Alt+B");
            tipEnds("opcol/page_all_ops", "Alt+O");
            tipEnds("opcol/page_all_envs", "Alt+E");
            tipEnds("opcol/page_mod", "Alt+M");
            tipEnds("opcol/page_keysc", "Alt+K");
            tipEnds("opcol/page_pitch", "Alt+P");
            tipEnds("tab_fseq", "Alt+S");
            tipEnds("tab_parts", "Alt+T");
            tipEnds("tab_performance", "Alt+R");
            tipEnds("tab_quick", "Alt+Z");
            tipEnds("topbar/part_2", "Shift+2");
            u.click("opcol/page_all_ops");
            tipEnds("pages/subtabs/tab_filter", "Alt+F");   // the Operators tab's sub-tabs name the chords too
            tipEnds("pages/fm_matrix/op_3", "Alt+3");   // the matrix's box opens the operator's page, as Alt+3 does
            // Alt+N cycles the var, so both buttons that set one of its values own the chord.
            tipEnds("pages/voiced", "Alt+N");
            tipEnds("pages/unvoiced", "Alt+N");

            // F1 to F4 pick the part, Shift+F1 opens About (whose Enter closes it), Ctrl+S saves (a factory preset: Save As,
            // which Ctrl+Shift+S opens always),
            // Ctrl+Comma the Options page and Ctrl+O Import; the menus and tooltips name them
            auto fkey = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            const Key parts[4] = {KeyF1, KeyF2, KeyF3, KeyF4};
            for (int n = 3; n >= 0; --n)
                CHECK(fkey(parts[n]) && u.ui().find("\"part\":\"p" + std::to_string(n + 1) + "\"") != std::string::npos, "F%d did not select part %d", n + 1, n + 1);
            CHECK(fkey(KeyF1, true) && u.gui.modal() == "dialog_about", "Shift+F1 opened \"%s\", not About", u.gui.modal().c_str());
            CHECK(fkey(KeyEnter) && u.gui.modal().empty(), "Enter left About open");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'S') && u.until([&] { return u.gui.modal() == "dialog_save"; }) &&
                      u.data("live.message").find("is a factory preset, read only") != std::string::npos,
                  "Ctrl+S on a factory preset opened \"%s\", saying \"%s\"", u.gui.modal().c_str(), u.data("live.message").c_str());
            fkey(KeyEscape);
            CHECK(u.gui.modal().empty() && u.gui.keyDown(KeyNone, true, true, false, 'S') && u.until([&] { return u.gui.modal() == "dialog_save"; }),
                  "Ctrl+Shift+S opened \"%s\"", u.gui.modal().c_str());
            fkey(KeyEscape);
            CHECK(u.gui.modal().empty() && u.chord(',', false, false) == false, "Escape left the Save dialog open, or a bare comma was taken");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, ',') && (u.run(2), opened("page_options")), "Ctrl+Comma did not open the Options page");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'O'), "Ctrl+O was left to the host");   // a file dialog, which a test has no window for
            tipEnds("topbar/logo", "Shift+F1");
            tipEnds("tab_options", "Ctrl+,");
            if (u.click("topbar/save_menu")) {
                CHECK(u.gui.menuShortcuts() == std::vector<std::string>({"Ctrl+S", "Ctrl+Shift+S", "", "", ""}), "the Save menu names no Ctrl+S and Ctrl+Shift+S");
                fkey(KeyEscape);
            }
            if (u.click("topbar/import_menu")) {
                CHECK(u.gui.menuShortcuts() == std::vector<std::string>({"Ctrl+O"}), "the Import menu names no Ctrl+O");
                fkey(KeyEscape);
            }
            u.shiftKey('1');
        }

        // ---- the focus: a press gives a control the keyboard, Tab moves it on, and the control takes the keys
        // it has a use for and no others, so the rest stay the chords' and the host's ------------------------
        {
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            auto focus = [&] { return u.gui.focusPath(); };
            const std::string rate = "part.lfo1_rate.p1", field = "pages/lfo1_rate_value";
            const double rateWas = u.get(rate), sw = u.get("part.filter_sw.p1");
            u.altKey('Z');
            CHECK(focus().empty() && !u.gui.wantsKeys() && !key(KeyUp) && !key(KeyTab), "with nothing focused the editor wanted the keyboard, or took Up or Tab");
            // a knob and its value field are one stop: the press on the knob puts the ring on the field
            u.click("pages/lfo1_rate");
            CHECK(focus() == field && u.gui.wantsKeys(), "a press on the LFO1 Speed knob focused \"%s\"", focus().c_str());
            u.shot("focus_number");
            u.set(rate, 0);
            CHECK(key(KeyUp) && u.get(rate) == 1, "Up left the focused number at %g, not 1", u.get(rate));
            CHECK(key(KeyUp, true) && u.get(rate) == 11, "Shift+Up left it at %g, not 11", u.get(rate));
            CHECK(key(KeyPageDown) && u.get(rate) == 1, "Page Down left it at %g, not 1", u.get(rate));
            CHECK(key(KeyPageUp) && key(KeyDown, true) && u.get(rate) == 1, "Page Up and Shift+Down left it at %g, not 1", u.get(rate));
            CHECK(key(KeyLeft) && u.get(rate) == 0 && key(KeyRight) && key(KeyDown) && u.get(rate) == 0, "Left, Right and Down left it at %g, not 0", u.get(rate));
            u.set(rate, 60);
            CHECK(key(KeyUp, true) && u.get(rate) == 63 && key(KeyUp) && u.get(rate) == 63, "a step past the top left it at %g, not 63", u.get(rate));
            // Home and End are the range's ends, Delete and Backspace the default
            CHECK(key(KeyEnd) && u.get(rate) == 63 && key(KeyHome) && u.get(rate) == -64, "End and Home left it at %g, not -64", u.get(rate));
            CHECK(key(KeyDelete) && u.get(rate) == 0, "Delete left it at %g, not its default 0", u.get(rate));
            u.set(rate, 5);
            CHECK(key(KeyBackspace) && u.get(rate) == 0, "Backspace left it at %g, not its default 0", u.get(rate));
            // what it has no use for is still the host's, and a chord is never the control's
            CHECK(!u.gui.keyDown(KeyNone, false, false, false, ' ') && !u.chord('A', false, false), "a focused number took Space or A from the host");
            CHECK(!u.gui.keyDown(KeyUp, false, true) && !u.gui.keyDown(KeyUp, false, false, true) && u.get(rate) == 0, "Ctrl+Up or Alt+Up stepped the focused number");
            {   // one press a host delivers twice, to the window and through its API, steps once, and the next press acts
                const bool a = u.gui.keyDown(KeyUp, false, false, false, 0, false), b = u.gui.keyDown(KeyUp, false, false, false, 0, true);
                CHECK(a && b && u.get(rate) == 1, "one Up delivered twice left the number at %g, not 1", u.get(rate));
                CHECK(key(KeyDown) && u.get(rate) == 0, "the press after a doubled one did not act");
            }
            // Tab goes on in the skin's order, each knob with its field as one stop, and round the window's ends
            CHECK(key(KeyTab) && focus() == "pages/lfo1_pmod_value", "Tab went to \"%s\"", focus().c_str());
            CHECK(key(KeyTab, true) && focus() == field, "Shift+Tab went back to \"%s\"", focus().c_str());
            {
                int stops = 0;
                bool knob = false;
                do {
                    key(KeyTab);
                    knob = knob || focus() == "pages/lfo1_rate" || focus() == "pages/volume";
                } while (++stops < 400 && focus() != field);
                CHECK(stops > 20 && stops < 400 && !knob, "Tab came round in %d stops%s", stops, knob ? ", a knob among them though its field is its stop" : "");
            }
            // Enter opens the number for typing; Enter again stores it and the number keeps the focus
            CHECK(key(KeyEnter) && u.gui.typing(), "Enter did not open the focused number for typing");
            u.type("42");
            CHECK(u.get(rate) == 42 && !u.gui.typing() && focus() == field, "typing 42 left %g, the focus on \"%s\"", u.get(rate), focus().c_str());
            // a digit, minus or point on the focused number starts typing, the old value replaced; Shift+digit stays a chord
            u.type("17");
            CHECK(u.get(rate) == 17 && !u.gui.typing() && focus() == field, "typing 17 straight onto the focused number left %g", u.get(rate));
            u.type("-5");
            CHECK(u.get(rate) == -5 && focus() == field, "typing -5 straight onto it left %g", u.get(rate));
            CHECK(u.shiftKey('1') && !u.gui.typing() && u.ui().find("\"part\":\"p1\"") != std::string::npos, "Shift+1 on a focused number started typing");
            CHECK(!u.chord('A', false, false) && !u.gui.typing(), "a letter on a focused number started typing, or was taken from the host");
            u.type("42");
            key(KeyEnter);
            u.typeKeys("7");
            CHECK(key(KeyTab) && u.get(rate) == 7 && !u.gui.typing() && focus() == "pages/lfo1_pmod_value", "Tab in a number being typed left %g, the focus on \"%s\"",
                  u.get(rate), focus().c_str());
            key(KeyTab, true);
            key(KeyEnter);
            u.typeKeys("9");
            CHECK(key(KeyEscape) && u.get(rate) == 7 && focus() == field, "Escape in a number being typed left %g, the focus on \"%s\"", u.get(rate), focus().c_str());
            // a button and the piano leave the focus alone; the page it is on shown again keeps it; empty space lets go
            u.click("pages/filter_sw");
            CHECK(u.get("part.filter_sw.p1") != sw && focus() == field, "a press on a button moved the focus to \"%s\"", focus().c_str());
            u.click("pages/filter_sw");
            u.click("keys/piano");
            CHECK(focus() == field, "a press on the piano moved the focus to \"%s\"", focus().c_str());
            CHECK(u.altKey('Z') && focus() == field && key(KeyUp) && u.get(rate) == 8, "the page shown again left the focus on \"%s\", the number at %g", focus().c_str(), u.get(rate));
            Rect pg;
            if (u.rect("pages", pg)) u.clickAt(pg.x + 3, pg.y + pg.h - 3);
            CHECK(focus().empty() && !u.gui.wantsKeys(), "a press on empty space left the focus on \"%s\"", focus().c_str());
            // Escape lets go, and the one after it is the host's again
            u.click(field);
            CHECK(focus() == field && key(KeyEscape) && focus().empty() && !u.gui.wantsKeys(), "Escape did not let go of the focused number");
            CHECK(!key(KeyEscape), "Escape with nothing focused was taken from the host");
            u.set(rate, rateWas);

            // the same control of another operator keeps the focus, and another page drops it
            const double f1 = u.get("op.1.v.fine.p1"), f2 = u.get("op.2.v.fine.p1");
            u.altKey('1');
            u.click("pages/fine");
            u.set("op.1.v.fine.p1", 10);
            u.set("op.2.v.fine.p1", 20);
            CHECK(focus() == "pages/fine" && key(KeyUp) && u.get("op.1.v.fine.p1") == 11, "Up on Fine left operator 1 at %g", u.get("op.1.v.fine.p1"));
            CHECK(u.altKey('2') && focus() == "pages/fine", "Alt+2 left the focus on \"%s\"", focus().c_str());
            CHECK(key(KeyUp) && u.get("op.2.v.fine.p1") == 21 && u.get("op.1.v.fine.p1") == 11, "Up after Alt+2 left operator 2 at %g and operator 1 at %g",
                  u.get("op.2.v.fine.p1"), u.get("op.1.v.fine.p1"));
            u.set("op.1.v.fine.p1", f1);
            u.set("op.2.v.fine.p1", f2);
            u.altKey('1');

            // a dropdown: a press opens its menu and focuses it, Up and Down set the choice above and below, Enter opens the menu
            const std::string form = "op.1.v.form.p1";
            const double formWas = u.get(form);
            u.click("pages/form");
            CHECK(!u.gui.menuLabels().empty() && key(KeyEscape) && focus() == "pages/form", "the Form dropdown's press left the focus on \"%s\"", focus().c_str());
            u.shot("focus_dropdown");
            u.set(form, 0);
            CHECK(key(KeyDown) && u.get(form) == 1, "Down left Form at %g, not All 1", u.get(form));
            CHECK(key(KeyUp) && key(KeyUp) && u.get(form) == 0, "Up twice left Form at %g, not Sine", u.get(form));
            u.set(form, 7);
            CHECK(key(KeyDown) && u.get(form) == 7, "Down from the last choice left Form at %g", u.get(form));
            CHECK(key(KeyEnter) && !u.gui.menuLabels().empty(), "Enter did not open the focused dropdown's menu");
            CHECK(key(KeyUp) && key(KeyEnter) && u.gui.menuLabels().empty() && u.get(form) == 6, "Up and Enter in its menu left Form at %g, not Res 2", u.get(form));
            CHECK(key(KeyHome) && u.get(form) == 0 && key(KeyEnd) && u.get(form) == 7 && key(KeyDelete) && u.get(form) == 0, "Home, End and Delete left Form at %g, not Sine", u.get(form));
            CHECK(focus() == "pages/form" && !key(KeyLeft) && !key(KeyPageUp), "a focused dropdown took Left or Page Up from the host");
            // a control that goes out of sight lets go: Form is the voiced layer's
            CHECK(u.altKey('N') && focus().empty() && !u.gui.wantsKeys(), "the Form dropdown, hidden, kept the focus");
            u.altKey('N');
            u.set(form, formWas);
            u.click("pages/fine");
            CHECK(u.altKey('F') && focus().empty() && !u.gui.wantsKeys(), "the focus outlived its page, on \"%s\"", focus().c_str());
            // a menu button holds no value and takes no focus
            u.click("topbar/save_menu");
            key(KeyEscape);
            CHECK(focus().empty(), "the Save menu's button took the focus");
            // a wheel with no value field has the focus itself; the pitch wheel, which springs back, takes none
            u.click("keys/mod_wheel");
            const double mod = u.get("keys.mod_wheel");
            CHECK(focus() == "keys/mod_wheel" && mod < 127 && key(KeyUp) && u.get("keys.mod_wheel") == mod + 1, "Up on the mod wheel left it at %g, from %g", u.get("keys.mod_wheel"), mod);
            u.click("keys/pitch_wheel");
            CHECK(focus() == "keys/mod_wheel" && key(KeyHome) && u.get("keys.mod_wheel") == 0, "the pitch wheel took the focus, or Home left the mod wheel at %g", u.get("keys.mod_wheel"));
            key(KeyEscape);
        }

        // ---- Alt+period and Alt+comma jump to the first control of the next or previous group, the box a page
        // draws around its controls; F6 and Shift+F6 to the next or previous pane: top bar, page, operator
        // column, keyboard. Both go round the ends, and with nothing focused start from the first or the last.
        {
            auto focus = [&] { return u.gui.focusPath(); };
            auto in = [&](const char* pane) { return focus().rfind(pane, 0) == 0; };
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            auto coarse = [&] { return focus() == "pages/coarse_ratio" || focus() == "pages/coarse_fixed"; };
            u.altKey('1');
            u.click("pages/fine");
            CHECK(u.altKey('.') && focus() == "pages/form", "Alt+period from Fine went to \"%s\", not the Oscillator box's Form", focus().c_str());
            CHECK(u.altKey(',') && coarse(), "Alt+comma from Form went to \"%s\", not Coarse, the Frequency box's first", focus().c_str());
            // the algorithm matrix, an embed of its own, comes before the boxes in the page's order
            CHECK(u.altKey(',') && in("pages/fm_matrix/"), "Alt+comma from the Frequency box went to \"%s\", not the matrix", focus().c_str());
            CHECK(u.altKey(',') && in("topbar/"), "Alt+comma from the page's first group went to \"%s\", not the top bar", focus().c_str());
            CHECK(u.altKey(',') && in("keys/"), "Alt+comma from the top bar went to \"%s\", not round to the keyboard", focus().c_str());
            CHECK(u.altKey('.') && in("topbar/") && u.altKey('.') && in("pages/fm_matrix/") && u.altKey('.') && coarse(),
                  "Alt+period from the keyboard on went to \"%s\"", focus().c_str());
            CHECK(key(KeyF6) && in("opcol/"), "F6 from the page went to \"%s\", not the operator column", focus().c_str());
            CHECK(key(KeyF6) && in("keys/"), "F6 from the operator column went to \"%s\", not the keyboard", focus().c_str());
            CHECK(key(KeyF6) && in("topbar/"), "F6 from the keyboard went to \"%s\", not round to the top bar", focus().c_str());
            CHECK(key(KeyF6) && in("pages/fm_matrix/"), "F6 from the top bar went to \"%s\", not the page's first control", focus().c_str());
            CHECK(key(KeyF6, true) && in("topbar/"), "Shift+F6 from the page went to \"%s\", not the top bar", focus().c_str());
            key(KeyEscape);
            CHECK(u.altKey('.') && in("topbar/"), "Alt+period with nothing focused went to \"%s\", not the first group", focus().c_str());
            key(KeyEscape);
            CHECK(key(KeyF6, true) && in("keys/"), "Shift+F6 with nothing focused went to \"%s\", not the last pane", focus().c_str());
            key(KeyEscape);
            CHECK(focus().empty(), "Escape left the focus on \"%s\"", focus().c_str());
            CHECK(u.gui.tipOf("pages/fine").empty(), "a focus chord named itself in a tooltip it does not belong to");
        }

        // ---- the operator page's EG plot -------------------------------------
        {
            u.click("opcol/op_1");
            u.click("opcol/edit");
            const char* ids[] = {"eg_hold", "eg_t1", "eg_l1", "eg_t2", "eg_l2", "eg_t3", "eg_l3", "eg_t4", "eg_l4", "eg_time_scale"};
            const double vals[] = {40, 30, 99, 40, 50, 40, 0, 40, 0, 0};
            auto id = [](const char* p) { return std::string("op.1.v.") + p + ".p1"; };
            for (size_t i = 0; i < std::size(ids); ++i) u.set(id(ids[i]), vals[i]);
            for (auto p : {"part.attack.p1", "part.decay.p1", "part.release.p1"}) u.set(p, 0);
            u.set("gui.eg_db", 1);
            u.set("gui.eg_overlay", 0);   // so only this operator sets the time axis
            u.run(3);
            u.shot("eg_operator");
            Rect env;
            const uint32_t dot = 0xeffff8;   // the handles' inside, the page's "handle" colour
            auto handles = [&]() {   // centres of the handle dots, left to right
                std::vector<Rect> boxes;
                const auto& px = u.gui.pixels();
                for (int y = env.y; y < env.y + env.h; ++y)
                    for (int x = env.x; x < env.x + env.w; ++x) {
                        if ((px[(size_t)y * u.gui.width() + x] & 0xffffff) != dot) continue;
                        Rect* in = nullptr;
                        for (auto& b : boxes)
                            if (x >= b.x - 2 && x <= b.x + b.w + 1 && y >= b.y - 2 && y <= b.y + b.h + 1) in = &b;
                        if (!in) boxes.push_back({x, y, 1, 1});
                        else *in = *in | Rect{x, y, 1, 1};
                    }
                std::vector<std::pair<int, int>> c;
                for (auto& b : boxes) c.push_back({b.x + b.w / 2, b.y + b.h / 2});
                std::sort(c.begin(), c.end());
                return c;
            };
            auto picture = [&]() {
                const auto& px = u.gui.pixels();
                uint64_t h = 1469598103934665603ull;
                for (int y = env.y; y < env.y + env.h; ++y)
                    for (int x = env.x; x < env.x + env.w; ++x) h = (h ^ px[(size_t)y * u.gui.width() + x]) * 1099511628211ull;
                return h;
            };
            if (u.rect("pages/envelope", env)) {
                auto hs = handles();
                CHECK(hs.size() == 5, "the amplitude EG plot shows %zu handles, not 5", hs.size());
                if (hs.size() == 5) {
                    const auto p = hs[2];   // level 2
                    // Mid-drag, the handle is under the pointer.
                    const int tx = p.first + 17, ty = p.second + 11;
                    u.gui.mouseMove(p.first, p.second, false);
                    u.gui.mouseDown(p.first, p.second, false, false, false);
                    for (int k = 1; k <= 8; ++k) u.gui.mouseMove(p.first + 17 * k / 8, p.second + 11 * k / 8, false);
                    u.run(1);
                    CHECK((u.gui.pixels()[(size_t)ty * u.gui.width() + tx] & 0xffffff) == dot, "the held handle is not under the pointer");
                    u.gui.mouseMove(p.first, p.second + 12, false);
                    u.gui.mouseUp(p.first, p.second + 12, false);
                    u.run(2);
                    // Released 12 px lower: the level went down.
                    auto after = handles();
                    CHECK(u.get(id("eg_l2")) < 50 && after.size() == 5, "a point dragged down left L2 at %g", u.get(id("eg_l2")));
                    if (after.size() == 5) {
                        const double l2 = u.get(id("eg_l2")), t2 = u.get(id("eg_t2"));
                        u.drag(after[2].first, after[2].second, 40, 0);
                        CHECK(u.get(id("eg_t2")) > t2 && std::abs(u.get(id("eg_l2")) - l2) <= 1, "a point dragged right moved T2 to %g and L2 to %g", u.get(id("eg_t2")), u.get(id("eg_l2")));
                    }
                    if ((after = handles()).size() == 5) {
                        const auto q = after[2];
                        u.gui.mouseMove(q.first, q.second, false);
                        u.gui.mouseDown(q.first, q.second, false, false, false);
                        int off = 0;
                        for (int k = 1; k <= 10; ++k) {
                            u.gui.mouseMove(q.first, q.second + 3 * k, false);
                            u.run(1);
                            auto now = handles();
                            int best = 1 << 20;
                            for (auto& n : now) best = std::min(best, std::max(std::abs(n.first - q.first), std::abs(n.second - q.second - 3 * k)));
                            off = std::max(off, best);
                        }
                        u.gui.mouseUp(q.first, q.second + 30, false);
                        u.run(2);
                        CHECK(off <= 1, "a point dragged straight down strayed %d px from the pointer", off);
                    }
                    // The wheel zooms, a drag on empty plot pans, a double-click fits again. The wheel can't zoom out past the fit.
                    const int ex = env.x + env.w - 30, ey = env.y + 12;   // empty plot, away from the handles
                    u.clickAt(ex, ey, true);   // start from the fit
                    auto fit = handles();
                    if (fit.size() == 5) {
                        u.gui.wheel(fit[1].first, fit[1].second, 2, false);
                        u.run(2);
                        auto zoom = handles();
                        CHECK(zoom.size() >= 3 && zoom[2].first - zoom[1].first > fit[2].first - fit[1].first + 4, "the wheel did not zoom the plot in");
                        u.drag(ex, ey, -20, 0);
                        auto panned = handles();
                        bool shifted = panned.size() == zoom.size() && !panned.empty() && panned[0].first < zoom[0].first;
                        for (size_t k = 0; shifted && k < panned.size(); ++k) shifted = std::abs((panned[k].first - zoom[k].first) - (panned[0].first - zoom[0].first)) <= 1;
                        CHECK(shifted, "a drag on empty plot did not pan every handle alike");
                        u.clickAt(ex, ey, true);
                        CHECK(handles() == fit, "a double-click did not fit the plot again");
                        u.gui.wheel(ex, ey, -20, false);
                        u.run(2);
                        CHECK(handles() == fit, "the wheel zoomed out past the fit");
                    }
                    // A very long envelope still fits, and switching operators refits.
                    u.set(id("eg_l3"), 90);
                    u.set(id("eg_t4"), 99);   // minutes of release
                    u.run(2);
                    auto slow = handles();
                    CHECK(!slow.empty() && slow.back().first > env.x + env.w * 3 / 4, "a long release ends off the plot");
                    u.gui.wheel(env.x + 40, ey, 4, false);
                    u.run(2);
                    CHECK(handles() != slow, "the wheel did not zoom the long envelope in");
                    u.click("opcol/op_2");
                    u.click("opcol/op_1");
                    u.run(2);
                    CHECK(handles() == slow, "coming back to an operator did not show its envelope fitted");
                }
                u.set("gui.eg_overlay", 1);
                u.run(2);
                u.shot("eg_overlay");   // All: the other operators' envelopes, each in its own colour
                const uint64_t db = picture();
                u.click("pages/env_db");
                CHECK(u.get("gui.eg_db") == 0 && picture() != db, "the dB toggle did not redraw the plot as linear amplitude");
                u.click("pages/env_db");
                std::vector<double> before;
                for (auto i : ids) before.push_back(u.get(id(i)));
                const uint64_t all = picture();
                u.click("pages/env_all");
                std::vector<double> now;
                for (auto i : ids) now.push_back(u.get(id(i)));
                CHECK(u.get("gui.eg_overlay") == 0 && picture() != all && now == before, "the overlay toggle did not redraw the plot alone");
                u.click("pages/env_all");
            }
            // Overview page: with Sync on, the eight plots share one time axis.
            u.click("opcol/page_all_envs");
            u.run(2);
            u.shot("eg_all");
            Rect one;
            if (u.rect("pages/env_1", one) && u.rect("pages/env_2", env)) {   // picture() is operator 2's plot now
                const int ox = one.x + one.w / 2, oy = one.y + one.h / 2;
                u.set("gui.eg_sync", 1);
                u.set(id("eg_t4"), 40);
                u.run(2);
                uint64_t was = picture();
                u.set(id("eg_t4"), 99);
                u.run(2);
                CHECK(picture() != was, "synced, operator 1's long release did not rescale operator 2's plot");
                was = picture();
                u.gui.wheel(ox, oy, 3, false);
                u.run(2);
                CHECK(picture() != was, "synced, the wheel over operator 1's plot did not zoom operator 2's");
                u.click("pages/envs_sync");
                was = picture();
                u.set(id("eg_t4"), 40);
                u.gui.wheel(ox, oy, 3, false);
                u.run(2);
                CHECK(u.get("gui.eg_sync") == 0 && picture() == was, "not synced, operator 2's plot still followed operator 1's");
                u.click("pages/envs_sync");
            }
            // The side pane's plot is the same model plot: the wheel zooms, a double-click fits again.
            if (u.rect("opcol/envelope", env)) {
                u.set(id("eg_t4"), 40);
                u.run(2);
                const int ex = env.x + env.w / 3, ey = env.y + env.h / 2;
                u.clickAt(env.x + env.w - 10, env.y + 6, true);
                const uint64_t fit = picture();
                u.gui.wheel(ex, ey, 3, false);
                u.run(2);
                CHECK(picture() != fit, "the wheel did not zoom the side pane's EG plot");
                u.clickAt(env.x + env.w - 10, env.y + 6, true);
                CHECK(picture() == fit, "a double-click did not fit the side pane's EG plot again");
            }
        }

        // ---- sliders: the volume knob, Performance's Volume and Easy's attack fader drag, and a double-click resets -------
        {
            Rect r;
            // The top bar's knob is Master Volume, a level on the output and no part of the performance (#67).
            const double m0 = u.get("master.volume");
            u.set("gui.edited", 0);   // the sweep above edited the performance
            u.run(10);
            if (u.rect("topbar/volume", r)) u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, 40);
            CHECK(u.get("master.volume") < m0, "dragging the top bar's Volume down left Master Volume at %g", u.get("master.volume"));
            u.run(10);
            CHECK(u.get("gui.edited") == 0, "Master Volume marked the performance edited");
            if (u.rect("topbar/volume", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2, true);
            CHECK(u.get("master.volume") == 64, "a double-click did not reset Master Volume to 64 (%g)", u.get("master.volume"));
            u.click("tab_performance");
            const double v0 = u.get("perf.volume");
            if (u.rect("pages/volume", r)) u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, 40);
            CHECK(u.get("perf.volume") < v0, "dragging Performance's Volume down left it at %g", u.get("perf.volume"));
            CHECK(u.until([&] { return u.get("gui.edited") == 1; }), "an edit did not mark the performance edited");
            if (u.rect("pages/volume", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2, true);
            CHECK(u.get("perf.volume") == u.st->def((size_t)u.at("perf.volume")).def, "a double-click did not reset Volume (%g)", u.get("perf.volume"));
            u.click("tab_quick");
            if (u.rect("pages/attack", r)) u.drag(r.x + r.w / 2, r.y + r.h / 2, 0, -300);
            CHECK(u.get("part.attack.p1") == 63, "Easy's Attack fader reached %g, not 63", u.get("part.attack.p1"));
        }

        // ---- the Parts page: the voice by name, the steppers, the keyboard, velocity and Poly/Mono ------
        {
            u.click("tab_parts");
            CHECK(u.until([&] { return !u.data("part.voice.p1").empty() && u.data("part.voice.p1") != "off"; }) && u.data("part.voice.p2") == "off",
                  "the parts' voices read \"%s\" and \"%s\"", u.data("part.voice.p1").c_str(), u.data("part.voice.p2").c_str());
            Rect r;
            const double rsv = u.get("part.note_reserve.p1");
            if (u.rect("pages/reserve_1", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("part.note_reserve.p1") == rsv + 1, "the reserve's up stepper left it at %g, from %g", u.get("part.note_reserve.p1"), rsv);
            if (u.rect("pages/reserve_1", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            CHECK(u.get("part.note_reserve.p1") == rsv, "the reserve's down stepper left it at %g", u.get("part.note_reserve.p1"));
            const double ch = u.get("part.rcv_ch.p1");   // the MIDI channel is a menu: 1 to 16, the performance channel and off
            u.click("pages/rcv_1");
            u.choose("5");
            CHECK(u.get("part.rcv_ch.p1") == 4, "the MIDI channel menu's 5 gave %g", u.get("part.rcv_ch.p1"));
            u.click("pages/rcv_1");
            u.choose("Pfm");
            CHECK(u.get("part.rcv_ch.p1") == 16, "the MIDI channel menu's Pfm gave %g", u.get("part.rcv_ch.p1"));
            u.set("part.rcv_ch.p1", ch);
            u.settle();
            // the keyboard: a key three quarters up moves the range's top down to it; the slider over the keys shifts
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + r.w * 3 / 4, r.y + r.h - 3);
            CHECK(u.get("part.note_high.p1") < 127 && u.get("part.note_high.p1") > 64, "a key three quarters up made the top %g", u.get("part.note_high.p1"));
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + (int)std::lround(48.5 * r.w / 128), r.y + 4);   // over C2: middle C an octave down
            CHECK(u.get("part.note_shift.p1") == -12, "a press on the shift's rail over C2 made the shift %g", u.get("part.note_shift.p1"));
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + 20, r.y + 4);   // on its caption, left of the rail
            CHECK(u.get("part.note_shift.p1") == -12, "a press on the Note Shift caption moved the shift to %g", u.get("part.note_shift.p1"));
            if (u.rect("pages/keys_1", r)) u.drag(r.x + r.w / 2, r.y + 4, 30, 0);
            CHECK(u.get("part.note_shift.p1") > 0, "dragging the shift's triangle right left the shift at %g", u.get("part.note_shift.p1"));
            if (u.rect("pages/keys_1", r)) u.clickAt(r.x + r.w / 2, r.y + 4, true);
            CHECK(u.get("part.note_shift.p1") == 0, "a double-click on the strip left the shift at %g", u.get("part.note_shift.p1"));
            // velocity: the right handle, dragged down, lowers the depth
            const double depth = u.get("part.vel_depth.p1");
            if (u.rect("pages/velocity_1", r)) u.drag(r.x + r.w - 7, r.y + 7, 0, 20);
            CHECK(u.get("part.vel_depth.p1") < depth, "dragging the velocity curve's right end down left the depth at %g", u.get("part.vel_depth.p1"));
            // either end dragged past the other inverts the range: all but the gap between them plays, and is lit
            u.set("part.note_low.p1", 40);
            u.set("part.note_high.p1", 80);
            if (u.rect("pages/keys_1", r)) {
                auto keyX = [&](int n) {   // white key n's middle, along the 75 white keys
                    int i = 0;
                    for (int m = 0; m < n; ++m) i += !(0x54a >> (m % 12) & 1);   // 0x54a: the black keys in an octave
                    return r.x + (int)((i + 0.4) * r.w / 75);
                };
                u.drag(keyX(40), r.y + r.h - 3, keyX(100) - keyX(40), 0);
                auto keyLit = [&](int n) { return (u.gui.pixels()[(size_t)(r.y + r.h - 3) * u.gui.width() + keyX(n)] & 0xffffff) == 0x82ca9c; };
                CHECK(u.get("part.note_low.p1") > 90 && u.get("part.note_high.p1") == 80, "dragging the low key past the high one gave %g to %g",
                      u.get("part.note_low.p1"), u.get("part.note_high.p1"));
                CHECK(keyLit(21) && keyLit(77) && !keyLit(84) && keyLit(120), "an inverted range lit keys 21 %d, 77 %d, 84 (in the gap) %d, 120 %d",
                      keyLit(21), keyLit(77), keyLit(84), keyLit(120));
            }
            u.set("part.vel_high.p1", 64);
            if (u.rect("pages/velocity_1", r)) u.drag(r.x + 7, r.y + r.h - 7, r.w - 14, 0);
            CHECK(u.get("part.vel_low.p1") > 100 && u.get("part.vel_high.p1") == 64, "dragging the velocity's low end past its high one gave %g to %g",
                  u.get("part.vel_low.p1"), u.get("part.vel_high.p1"));
            u.shot("parts_inverted");
            u.set("part.note_low.p1", 0);
            u.set("part.note_high.p1", 127);
            u.set("part.vel_low.p1", 1);
            u.set("part.vel_high.p1", 127);
            // Poly and Mono are radio buttons; the priorities show with Mono only
            u.click("pages/poly_1");
            CHECK(u.get("part.poly.p1") == 1 && !u.shows("pages/prio_top_1"), "Poly left the part at %g, its priorities showing", u.get("part.poly.p1"));
            u.click("pages/mono_1");
            CHECK(u.get("part.poly.p1") == 0 && u.shows("pages/prio_top_1"), "Mono did not make the part mono and show its priorities");
            u.click("pages/prio_top_1");
            CHECK(u.get("part.priority.p1") == 1, "Top set the priority to %g", u.get("part.priority.p1"));
            u.click("pages/poly_1");
            CHECK(u.get("part.poly.p1") == 1 && !u.shows("pages/prio_top_1"), "Poly did not bring the part back");
            // the lamp turns the part off, its voice bank off, and on again with the bank it had
            const double bank = u.get("part.bank.p1");
            u.click("pages/part_1_select");
            CHECK(u.until([&] { return u.get("part.bank.p1") == 0 && u.data("part.voice.p1") == "off"; }) && u.get("part.on.p1") == 0,
                  "the lamp left the part's bank at %g, the lamp at %g", u.get("part.bank.p1"), u.get("part.on.p1"));
            u.click("pages/part_1_select");
            CHECK(u.until([&] { return u.get("part.bank.p1") == bank && u.data("part.voice.p1") != "off"; }) && u.get("part.on.p1") == 1,
                  "the lamp brought the bank back as %g, not %g", u.get("part.bank.p1"), bank);
            // the voice opens the Browser's voices on it (B021, Sound FX): the category the browser had stays while the
            // voice is in it, and gives way to All when it is not
            for (const double cat : {18.0, 3.0}) {
                u.set("browse.category", cat);
                u.settle();
                u.click("pages/voice_1");
                CHECK(u.shows("pages/library") && u.ui().find("\"browse\":\"voice\"") != std::string::npos, "the voice did not open the Browser's voices");
                CHECK(u.until([&] { return u.get("browse.focus") == 0 && u.get("browse.bank") == 0 && u.get("browse.category") == (cat == 18 ? 18 : 0); }),
                      "from category %g the voice opened the browser on bank %g, category %g", cat, u.get("browse.bank"), u.get("browse.category"));
                u.click("tab_parts");
            }
            u.click("tab_browser");
            u.click("pages/library/tab_perf");   // back to the performances, where the browser's checks start
        }

        // ---- the browser's lists: a bank's performances, voices and Fseqs, a search, a category's view and a library
        // bank, each the list asked for and not the one before it still showing ----
        {
            Rect L;
            auto listed = [&](int rows) { return u.until([&] { return u.lines("live.browse.rows") == rows; }); };
            // Every row's field (4 category, 5 bank, 6 code) passes ok, and there are rows.
            auto all = [&](int field, const std::function<bool(const std::string&)>& ok) {
                const std::string d = u.data("live.browse.rows");
                for (size_t p = 0; p < d.size();) {
                    const size_t e = std::min(d.find('\n', p), d.size());
                    std::string line = d.substr(p, e - p);
                    for (int k = 0; k < field; ++k) line = line.substr(std::min(line.find('\t'), line.size() - 1) + 1);
                    if (!ok(line.substr(0, line.find('\t')))) return false;
                    p = e + 1;
                }
                return !d.empty();
            };
            auto is = [](const std::string& want) { return [want](const std::string& s) { return s == want; }; };
            if (u.rect("pages/library/programs", L)) {
                u.row("pages/library/banks", 0);
                u.click("pages/library/filters_clear");
                CHECK(listed(384), "the factory bank lists %d performances, not 384", u.lines("live.browse.rows"));
                // the search: its one row is the one it finds
                u.st->setData("live.browse.filter", "Nightmare");
                CHECK(listed(1) && all(6, is("A003")), "\"Nightmare\" listed %d rows, not A003 alone", u.lines("live.browse.rows"));
                u.st->setData("live.browse.filter", "");
                // a category (Piano), its row in sight once the Marks are folded; pressed again, every category
                u.filter("h:0");
                CHECK(u.until([&] { return u.get("browse.fold") == 1 && u.lineOf("live.browse.filters", "s:1") == 0; }), "the Marks did not fold");
                u.filter("c:3");
                CHECK(u.until([&] { return u.get("browse.category") == 3 && all(4, is("Piano")); }), "the Piano filter lists %d rows", u.lines("live.browse.rows"));
                u.filter("c:3");
                CHECK(u.until([&] { return u.get("browse.category") == 0 && listed(384); }), "Piano pressed again left category %g", u.get("browse.category"));
                u.filter("h:0");
                CHECK(u.until([&] { return u.get("browse.fold") == 0 && u.lineOf("live.browse.filters", "s:1") > 0; }), "the Marks did not open");
                // the factory's voices, and its Fseqs by their two digits
                u.click("pages/library/tab_voice");
                CHECK(listed(1408), "the factory bank lists %d voices, not 1408", u.lines("live.browse.rows"));
                u.click("pages/library/tab_fseq");
                CHECK(listed(90) && all(6, [](const std::string& c) { return c.size() == 2 && std::isdigit((unsigned char)c[0]) && std::isdigit((unsigned char)c[1]); }),
                      "the factory bank lists %d Fseqs, not 90 by their two digits", u.lines("live.browse.rows"));
                // a library bank, Yamaha FS1R (Bonus): its rows by their U numbers
                u.click("pages/library/tab_perf");
                u.row("pages/library/banks", 1);
                CHECK(u.until([&] { return u.lines("live.browse.rows") > 3 && all(5, is("Yamaha FS1R (Bonus)")) && all(6, [](const std::string& c) { return !c.empty() && c[0] == 'U'; }); }),
                      "the Bonus bank listed %d performances", u.lines("live.browse.rows"));
                u.row("pages/library/banks", 0);
                CHECK(listed(384), "back on the factory bank: %d rows", u.lines("live.browse.rows"));
            }
        }

        // ---- a list of 10,000 rows scrolls as one of ten does: Hollow reads its rows once, not at every wheel notch
        // and paint, and finds the lit row without trying each row. ----
        {
            Rect L;
            if (u.rect("pages/library/programs", L)) {
                const double was = u.get("browse.row");
                std::string many;
                for (int k = 1; k <= 10000; ++k) many += std::to_string(k) + "\t0\t0\tName " + std::to_string(k) + "\tPad\tBank\tA001\t0\n";
                u.st->setData("live.browse.rows", many);
                u.gui.wheel(L.x + 200, L.y + 100, 1e6, false);   // the top
                u.gui.pixels();
                const int built = u.gui.listBuilds("live.browse.rows");   // the programs' rows; the Filters column's are read as its counts come
                const auto t0 = std::chrono::steady_clock::now();
                for (int k = 0; k < 40; ++k) {
                    u.gui.wheel(L.x + 200, L.y + 100, -1, false);
                    u.gui.pixels();
                }
                const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                std::printf("check_gui: 40 wheel notches over 10,000 rows: %.1f ms, the rows read %d times\n", ms, u.gui.listBuilds("live.browse.rows") - built);
                CHECK(u.gui.listBuilds("live.browse.rows") == built, "40 wheel notches read the list's 10,000 rows %d times", u.gui.listBuilds("live.browse.rows") - built);
#ifdef NDEBUG   // 4,650 ms when every notch read the rows again; 230 to 390 ms read once, as the machine is loaded
                CHECK(ms < 1500, "40 wheel notches over 10,000 rows took %.0f ms", ms);
#endif
                // the lit row far down: shown, lit, and found without reading the rows again
                u.set("browse.row", 9000);
                u.gui.tick();   // the editor sees the param move, then paints
                const auto& px = u.gui.pixels();
                bool litShown = false;
                for (int y = L.y; y < L.y + L.h && !litShown; ++y) litShown = (px[(size_t)y * u.gui.width() + L.x + 300] & 0xffffff) == 0x82ca9c;
                CHECK(litShown, "row 9,000 of 10,000 is not shown lit");
                CHECK(u.gui.listBuilds("live.browse.rows") == built, "lighting row 9,000 read the rows %d times", u.gui.listBuilds("live.browse.rows") - built);
                u.set("browse.row", was);
                u.click("pages/library/tab_voice");   // the processor's own rows back, a tab at a time as the worker looks
                CHECK(u.until([&] { return u.lines("live.browse.rows") != 10000; }), "the browser kept the 10,000 test rows");
                const std::string voices = u.data("live.browse.rows");
                u.click("pages/library/tab_perf");
                CHECK(u.until([&] { return u.data("live.browse.rows") != voices; }), "the browser stayed on its voices");
                u.settle();
            }
        }

        // ---- copy and paste from the right-click menus: an operator, an envelope from V to N, a part --------
        {
            Rect r;
            auto menu = [&](const std::string& path) { if (u.rect(path, r)) u.rclickAt(r.x + r.w / 2, r.y + r.h / 2); };
            u.click("tab_parts");   // the operator column shows on every page but the Browser
            u.click("opcol/layer_v");
            u.set("op.1.v.coarse.p1", 5), u.set("op.1.v.eg_l1.p1", 40), u.set("op.2.v.coarse.p1", 1), u.set("op.2.v.eg_l1.p1", 99);
            u.settle();
            menu("opcol/op_1");
            u.menuIs({"Operator 1", "-", "Copy Operator", "Paste Operator"}, "operator 1's");
            u.choose("Copy Operator");
            u.settle();   // the worker takes one request a tick
            menu("opcol/op_2");
            u.choose("Paste Operator");
            CHECK(u.until([&] { return u.get("op.2.v.coarse.p1") == 5 && u.get("op.2.v.eg_l1.p1") == 40; }),
                  "Paste Operator left operator 2 at Coarse %g, L1 %g", u.get("op.2.v.coarse.p1"), u.get("op.2.v.eg_l1.p1"));
            u.click("opcol/op_1");
            menu("opcol/envelope");
            u.menuIs({"Operator 1 Envelope", "-", "Copy Envelope", "Paste Envelope"}, "the panel's envelope");
            u.choose("Copy Envelope");
            u.settle();
            u.click("opcol/layer_u");
            u.click("opcol/op_3");
            menu("opcol/envelope");
            u.choose("Paste Envelope");
            CHECK(u.until([&] { return u.get("op.3.u.eg_l1.p1") == 40; }), "an envelope pasted from V to N left L1 at %g", u.get("op.3.u.eg_l1.p1"));
            u.click("opcol/layer_v");
            u.click("opcol/op_1");
            const double ch = u.get("part.rcv_ch.p2");   // a part takes the voice and the settings, and keeps its channel
            u.set("part.volume.p1", 77);
            u.settle();
            menu("topbar/part_1");
            u.menuIs({"Part 1", "-", "Copy Part", "Paste Part"}, "part 1's");
            u.choose("Copy Part");
            u.settle();
            menu("topbar/part_2");
            u.choose("Paste Part");
            CHECK(u.until([&] { return u.data("part.voice.p2") == u.data("part.voice.p1") && u.get("part.volume.p2") == 77; }) && u.get("part.rcv_ch.p2") == ch,
                  "Paste Part gave part 2 \"%s\" at volume %g on channel %g, from \"%s\" on %g", u.data("part.voice.p2").c_str(), u.get("part.volume.p2"),
                  u.get("part.rcv_ch.p2"), u.data("part.voice.p1").c_str(), ch);

            // Shift+F10 or the menu key opens the focused control's menu, and a control with none has its box's: the
            // Operator page's boxes the operator's, its envelope box the envelope's, a Parts column its part's. The
            // menu takes the arrows and Enter. With nothing focused the keys are the host's.
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            u.altKey('1');
            u.set("op.1.v.coarse.p1", 7), u.set("op.4.v.coarse.p1", 1);
            u.settle();
            u.click("pages/fine");
            CHECK(key(KeyF10, true), "Shift+F10 on Fine was left to the host");
            u.menuIs({"Operator 1", "-", "Copy Operator", "Paste Operator"}, "Shift+F10 on Fine");
            key(KeyDown);   // the heading takes no highlight: Down lands on Copy
            key(KeyEnter);
            CHECK(u.gui.menuLabels().empty(), "Enter on the highlighted item left the menu open");
            u.settle();
            u.altKey('4');
            CHECK(u.gui.focusPath() == "pages/fine" && key(KeyMenu), "the menu key on operator 4's Fine was left to the host");
            u.menuIs({"Operator 4", "-", "Copy Operator", "Paste Operator"}, "the menu key on operator 4's Fine");
            u.choose("Paste Operator");
            CHECK(u.until([&] { return u.get("op.4.v.coarse.p1") == 7; }), "Paste Operator from the keyboard left operator 4 at Coarse %g", u.get("op.4.v.coarse.p1"));
            u.click("pages/env_eg_t1");
            CHECK(key(KeyF10, true), "Shift+F10 on T1 was left to the host");
            u.menuIs({"Operator 4 Envelope", "-", "Copy Envelope", "Paste Envelope"}, "Shift+F10 in the envelope box");
            key(KeyEscape);
            u.click("tab_parts");
            u.click("pages/note_low_3");
            CHECK(key(KeyF10, true), "Shift+F10 on part 3's Note Low was left to the host");
            u.menuIs({"Part 3", "-", "Copy Part", "Paste Part"}, "Shift+F10 in part 3's column");
            key(KeyEscape);
            key(KeyEscape);
            CHECK(u.gui.focusPath().empty() && !key(KeyF10, true) && !key(KeyMenu), "Shift+F10 or the menu key with nothing focused was taken from the host");
            u.altKey('1');
        }

        // ---- the Fseq speed skips 0.5 to 9.9, where nothing plays: the steppers step across, a value there lands on its nearer end
        {
            u.click("tab_fseq");
            const double speed = u.get("fseq.speed");
            u.set("fseq.speed", 10);
            u.run();
            Rect r;
            if (u.rect("pages/speed", r)) u.clickAt(r.x + 3, r.y + r.h / 2);
            const std::string t = u.st->text((size_t)u.at("fseq.speed"), u.get("fseq.speed"));
            CHECK(u.get("fseq.speed") == 0.4 && t == "MIDI 4/1", "the speed's down stepper from 10.0 gave %g (\"%s\")", u.get("fseq.speed"), t.c_str());
            if (u.rect("pages/speed", r)) u.clickAt(r.x + r.w - 3, r.y + r.h / 2);
            CHECK(u.get("fseq.speed") == 10, "the speed's up stepper from MIDI 4/1 gave %g", u.get("fseq.speed"));
            u.set("fseq.speed", 5);
            CHECK(u.get("fseq.speed") == 0.4, "a speed of 5.0 became %g, not MIDI 4/1", u.get("fseq.speed"));
            u.set("fseq.speed", 6);
            CHECK(u.get("fseq.speed") == 10, "a speed of 6.0 became %g, not 10.0", u.get("fseq.speed"));
            u.set("fseq.speed", speed);
            u.click("tab_browser");
        }

        // ---- the close prompt, with the performance edited -------------------------------------------
        CHECK(!u.gui.closeRequested() && u.gui.modal() == "dialog_quit", "closing an edited performance did not ask (modal \"%s\")", u.gui.modal().c_str());
        if (u.gui.modal() == "dialog_quit") u.menuIs({}, "no menu over the modal");
        // The veil: a click on the top bar behind the modal does nothing.
        {
            Rect r;
            const double hide = u.get("gui.hide_editor");
            if (u.rect("topbar/show_editor", r)) u.clickAt(r.x + r.w / 2, r.y + r.h / 2);
            CHECK(u.get("gui.hide_editor") == hide && u.gui.modal() == "dialog_quit", "a click went through the modal's veil");
        }
        u.click(M + "cancel");
        CHECK(u.gui.modal().empty(), "Cancel did not close the close prompt");
        CHECK(!u.gui.closeRequested(), "closing asked only once");
        u.gui.keyDown(KeyEscape, false, false);
        u.run(2);
        CHECK(u.gui.modal().empty(), "Escape did not close the close prompt");
        u.gui.closeRequested();
        u.click(M + "close_x");
        CHECK(u.gui.modal().empty(), "the close X did not close the close prompt");
        u.gui.closeRequested();
        CHECK(u.openSave([&] { u.click(M + "save"); }) && u.data("save.name") == "Zap !", "Save... did not open the Save modal on the name (\"%s\", \"%s\")",
              u.gui.modal().c_str(), u.data("save.name").c_str());   // Save... goes on to Save As
        u.click(M + "cancel");

        // ---- Save As into a new bank, typed into the modal ------------------------------------------
        u.click("tab_browser");
        CHECK(u.openSave([&] { u.click("topbar/save_menu"); u.choose("Save As..."); }) && u.data("save.name") == "Zap !",
              "Save As did not open the Save modal (\"%s\")", u.data("save.name").c_str());
        CHECK(u.gui.tipOf(M + "banks").rfind("Banks FSVR cannot write are not listed: Yamaha FS1R, ", 0) == 0, "the Save modal's banks say \"%s\"",
              u.gui.tipOf(M + "banks").c_str());   // the tip's {data:} filled in
        u.row(M + "banks", 0);
        CHECK(u.get("save.bank") == 0 && u.shows(M + "bank_name"), "<New Bank> did not ask for the new bank's name");
        // The shortcuts are inert while a modal is up, and while a text field has the keyboard: the dialog
        // takes every key, space included, so Alt+F types nothing and moves no page behind it.
        CHECK(u.altKey('F'), "a modal let Alt+F through to the host");
        CHECK(u.ui().find("\"view\":\"page_filter\"") == std::string::npos, "Alt+F changed the page behind a modal");
        const std::string was = u.data("save.name");
        u.click(M + "name");
        CHECK(u.altKey('F'), "a text field being edited let Alt+F through to the host");
        CHECK(u.ui().find("\"view\":\"page_filter\"") == std::string::npos, "Alt+F changed the page while a text field was being edited");
        u.gui.keyDown(KeyTab, false, false);   // commits, so what the chord did or did not type shows up (Enter would save too)
        u.run(2);
        CHECK(u.data("save.name") == was, "Alt+F typed into the field being edited: \"%s\"", u.data("save.name").c_str());
        // Escape abandons the edit, and is the editor's: a host that closes the plug-in's window on Escape
        // must not also see this one. The next Escape, with no edit to cancel, is the one that reaches it.
        u.click(M + "name");
        u.gui.keyDown(KeyNone, false, false, false, 'X');
        u.gui.keyChar('X');
        CHECK(u.gui.keyDown(KeyEscape, false, false), "Escape in a text field being edited was left to the host");
        u.run(2);
        CHECK(u.data("save.name") == was, "Escape did not abandon the edit: \"%s\"", u.data("save.name").c_str());
        u.click(M + "name");
        u.fill("Zap Edit");
        u.click(M + "bank_name");
        u.fill("GUI Bank");
        CHECK(u.data("save.name") == "Zap Edit" && u.data("save.bank_name") == "GUI Bank", "typing gave \"%s\" and \"%s\"", u.data("save.name").c_str(),
              u.data("save.bank_name").c_str());
        u.click(M + "save");
        CHECK(u.gui.modal().empty(), "Save did not close the modal");
        CHECK(u.until([&] { return u.lineOf("bank.list", "GUI Bank") > 0 && u.data("perf.user.name") == "Zap Edit" && u.get("gui.edited") == 0; }),
              "the save made no \"GUI Bank\" (%s)", u.data("live.message").c_str());
        CHECK(u.gui.closeRequested(), "closing asked though the performance is saved");

        // The browser shows the new bank, the saved row lit; clicking off it and back keeps its rows.
        const int bankRow = u.lineOf("bank.list", "GUI Bank");
        CHECK(u.until([&] { return u.get("browse.bank") == bankRow && u.lines("live.browse.rows") == 1 && u.get("browse.row") == 1; }),
              "the browser is on bank %g, %d rows, row %g lit", u.get("browse.bank"), u.lines("live.browse.rows"), u.get("browse.row"));
        u.set("browse.category", 6);   // Guitar: a category left from elsewhere
        u.row("pages/library/banks", 0);
        u.settle();
        u.row("pages/library/banks", bankRow);
        CHECK(u.until([&] { return u.get("browse.category") == 0 && u.lines("live.browse.rows") == 1; }), "back on the bank: view %g, %d rows",
              u.get("browse.category"), u.lines("live.browse.rows"));
        // A selected row keeps the keys that act on a selection and no others: Space and the letters are still
        // the host's transport and computer keyboard, and the chords still work.
        CHECK(u.gui.wantsKeys(), "a selected browser row did not take the keyboard");
        CHECK(!u.gui.keyDown(KeyNone, false, false), "a selected browser row took Space from the host");
        CHECK(!u.chord('A', false, false), "a selected browser row took A from the host's computer keyboard");
        CHECK(u.gui.keyDown(KeyDown, false, false), "a selected browser row left Down to the host");
        CHECK(u.gui.keyDown(KeyEscape, false, false) && !u.gui.wantsKeys(), "Escape did not let go of the selected browser row");
        u.row("pages/library/banks", bankRow);
        CHECK(u.altKey('B') && u.shows("pages/library"), "Alt+B did nothing while a browser row was selected");

        // ---- a factory preset's right-click menu: read only, its attributes copy ----------------------
        u.row("pages/library/banks", 0);
        u.settle();
        CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the factory bank lists %d performances", u.lines("live.browse.rows"));
        u.row("pages/library/programs", 1, true);   // A002 Shaman
        CHECK(u.lit("pages/library/programs", 1) && !u.lit("pages/library/programs", 0), "the right-clicked row is not the lit one");
        u.menuIs({"Shaman", "-", "Star", "Junk", "Not Junk", "Add Tag...", "Similar", "-", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "No Colour", "Name Colours...", "-",
                  "Rename", "Delete", "-", "Edit Attributes", "Copy Attributes",
                  "Paste Attributes", "-", "Analyse 1 New Sound", "Analyse Again"}, "a factory preset's");
        u.choose("Delete");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_delete" && u.get("item.readonly") == 1; }) && !u.shows(M + "delete"),
              "a factory preset's Delete offered to delete it");
        u.click(M + "cancel");
        u.row("pages/library/programs", 1, true);
        u.choose("Edit Attributes");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_attributes" && u.data("item.name") == "Shaman"; }) && !u.shows(M + "ok"),
              "a factory preset's attributes opened writable (\"%s\")", u.data("item.name").c_str());
        u.click(M + "copy");
        CHECK(u.until([&] { return u.data("live.message").rfind("Copied", 0) == 0; }), "Copy Attributes said \"%s\"", u.data("live.message").c_str());
        u.click(M + "cancel");
        CHECK(u.gui.modal().empty(), "Cancel did not close Attributes");
        u.row("pages/library/programs", 2);   // a left-click after all that still loads, and lights its row alone
        CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "a left-click after the right-click menus loaded \"%s\"", u.data("perf.name").c_str());
        CHECK(u.until([&] { return u.lit("pages/library/programs", 2) && !u.lit("pages/library/programs", 1); }), "after the right-click menus the lit row is not the loaded one");

        // ---- the search box in the browser's header: the library's search as it is typed, the clicks and the lit row kept ----
        {
            const std::string L = "pages/library/", list = L + "programs", box = L + "search", kFilter = "live.browse.filter";
            auto low = [](std::string s) { for (auto& c : s) c = (char)std::tolower((unsigned char)c); return s; };
            // The list's rows as the processor wrote them: n, star, mark, name, category, bank, code.
            auto rows = [&] {
                std::vector<std::vector<std::string>> out;
                const std::string d = u.data("live.browse.rows");
                for (size_t p = 0; p < d.size();) {
                    const size_t e = std::min(d.find('\n', p), d.size());
                    std::vector<std::string> c;
                    for (size_t a = p; a <= e;) {
                        const size_t t = std::min(d.find('\t', a), e);
                        c.push_back(d.substr(a, t - a));
                        a = t + 1;
                    }
                    if (c.size() >= 7) out.push_back(c);
                    p = e + 1;
                }
                return out;
            };
            auto placeOf = [&](const std::string& name) {
                const auto r = rows();
                for (size_t k = 0; k < r.size(); ++k)
                    if (r[k][3] == name) return (int)k;
                return -1;
            };
            auto search = [&](const std::string& text) {   // click into the box and type, no Enter; then the library's answer
                const std::string was = u.data("live.browse.rows");
                u.click(box);
                u.typeKeys(text, kFilter.c_str());
                u.until([&] { return u.data("live.browse.rows") != was; }, 3000);
                u.run(3);
            };
            Rect fr;
            CHECK(u.rect(box, fr), "the browser has no search box");
            if (u.rect(box, fr)) {
                CHECK(u.until([&] { return u.shownRows(list) == u.fits(list); }), "the browser shows %d rows with nothing typed", u.shownRows(list));
                // Nightmare is the one loaded and lit: a search that leaves it out lights nothing, and the row left loads what it names
                search("shaman");
                CHECK(rows().size() == 1 && placeOf("Shaman") == 0 && u.shownRows(list) == 1, "\"shaman\" shows %d rows", u.shownRows(list));
                CHECK(!u.lit(list, 0), "the row the search found is lit though Nightmare is the one loaded");
                u.row(list, 0);
                CHECK(u.until([&] { return u.data("perf.name") == "Shaman"; }), "the only row found loaded \"%s\", not Shaman", u.data("perf.name").c_str());
                CHECK(u.until([&] { return u.lit(list, 0); }) && u.shownRows(list) == 1, "Shaman is not lit in the list found");
                // a word of three characters or more is found inside a word too (synp's catalog schema 5): "aman" in Shaman
                search("aman");
                CHECK(placeOf("Shaman") >= 0, "\"aman\" does not find Shaman (%d rows)", (int)rows().size());
                for (auto& c : rows())
                    CHECK(low(c[3]).find("aman") != std::string::npos || low(c[4]).find("aman") != std::string::npos, "\"aman\" found \"%s\"", c[3].c_str());
                // in any case, and the loaded row stays lit wherever the search puts it
                for (const char* text : {"VOCAL", "zap", "xyzzy"}) {
                    search(text);
                    const auto r = rows();
                    bool every = true;
                    for (auto& c : r) every = every && (low(c[3]).find(low(text)) != std::string::npos || low(c[4]).find(low(text)) != std::string::npos);
                    CHECK(every, "\"%s\" found a row that holds it in neither its name nor its category", text);
                    CHECK(u.shownRows(list) == std::min((int)r.size(), u.fits(list)), "\"%s\" shows %d rows, %d found", text, u.shownRows(list), (int)r.size());
                    const int place = placeOf("Shaman");
                    if (place >= 0 && place < u.fits(list)) CHECK(u.until([&] { return u.lit(list, place); }, 2000), "\"%s\" does not light Shaman, row %d", text, place);
                    else CHECK(!u.lit(list, 0) && !u.lit(list, 1), "\"%s\" lights a row though Shaman is not among them", text);
                    if (std::string(text) == "VOCAL") u.shot("library_search");
                }
                CHECK(rows().empty(), "\"xyzzy\" found %d rows", (int)rows().size());
                u.row(list, 0);   // no row where the search found none
                u.settle();
                CHECK(u.data("perf.name") == "Shaman", "a click where the search found no row loaded \"%s\"", u.data("perf.name").c_str());
                // Backspace stores as well, and Escape ends the entry with the text kept
                u.click(box);
                u.typeKeys("zapx", kFilter.c_str());
                u.gui.keyDown(KeyBackspace, false, false);
                CHECK(u.data(kFilter) == "zap", "Backspace left \"%s\" in the search", u.data(kFilter).c_str());
                u.gui.keyDown(KeyEscape, false, false);
                u.run(2);
                CHECK(u.data(kFilter) == "zap" && !u.gui.wantsKeys(), "Escape left \"%s\" in the search, keys wanted %d", u.data(kFilter).c_str(), u.gui.wantsKeys());
                // the cross at the box's right end empties it and leaves the box open for typing; the lit row is still Shaman's
                u.clickAt(fr.x + fr.w - fr.h / 2, fr.y + fr.h / 2);
                CHECK(u.data(kFilter).empty() && u.gui.wantsKeys(), "the cross left \"%s\", keys wanted %d", u.data(kFilter).c_str(), u.gui.wantsKeys());
                CHECK(u.until([&] { return u.shownRows(list) == u.fits(list) && u.lit(list, 1) && !u.lit(list, 2); }), "after the cross %d rows show, Shaman's not lit",
                      u.shownRows(list));
                u.typeKeys("nightmare", kFilter.c_str());
                CHECK(u.until([&] { return rows().size() == 1 && u.shownRows(list) == 1; }) && !u.lit(list, 0), "\"nightmare\" shows %d rows", u.shownRows(list));
                // another bank opens with the box empty, and so does the factory's again
                u.row(L + "banks", bankRow);
                CHECK(u.until([&] { return u.get("browse.bank") == bankRow && u.data(kFilter).empty(); }), "the bank opened with \"%s\" in the search", u.data(kFilter).c_str());
                u.settle();
                search("zap");
                u.row(L + "banks", 0);
                CHECK(u.until([&] { return u.data(kFilter).empty() && u.get("browse.bank") == 0; }), "the factory bank opened with \"%s\" in the search", u.data(kFilter).c_str());
                u.row(L + "banks", bankRow);
                CHECK(u.until([&] { return u.get("browse.bank") == bankRow && u.lines("live.browse.rows") == 1; }), "back on the bank: %d rows", u.lines("live.browse.rows"));
            }
        }

        // ---- a user preset's right-click menu: Rename, Edit Attributes, Paste Attributes, Delete --------
        u.row("pages/library/banks", bankRow);
        u.settle();
        u.row("pages/library/programs", 0, true);
        u.menuIs({"Zap Edit", "-", "Star", "Junk", "Not Junk", "Add Tag...", "Similar", "-", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue", "Purple", "No Colour", "Name Colours...", "-",
                  "Rename", "Delete", "-", "Edit Attributes", "Copy Attributes",
                  "Paste Attributes", "-", "Analyse 1 New Sound", "Analyse Again"}, "a user preset's");
        u.choose("Rename");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_rename" && u.data("item.new_name") == "Zap Edit"; }), "Rename opened on \"%s\"", u.data("item.new_name").c_str());
        u.settle();
        u.click(M + "name");
        u.fill("Zap Two");
        u.click(M + "rename");
        CHECK(u.until([&] { return u.data("browse.perf.list").find("\tZap Two\t") != std::string::npos; }), "Rename did not rename (%s)", u.data("live.message").c_str());
        u.row("pages/library/programs", 0, true);
        u.choose("Paste Attributes");
        CHECK(u.until([&] { return u.data("browse.perf.list").find("Zap Two\tVocal") != std::string::npos && u.get("item.category") == 19; }),
              "Paste Attributes did not paste Shaman's Vocal");
        u.settle();
        u.row("pages/library/programs", 0, true);
        u.choose("Edit Attributes");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_attributes" && u.data("item.name") == "Zap Two"; }) && u.shows(M + "ok"), "a user preset's attributes are not writable");
        u.settle();
        u.click(M + "category");
        u.choose("Bass");
        u.click(M + "ok");
        CHECK(u.until([&] { return u.data("browse.perf.list").find("Zap Two\tBass") != std::string::npos; }), "Edit Attributes did not set Bass");
        u.row("pages/library/programs", 0);   // loads it (the rename moved nothing, but it is its own row now)
        u.settle();
        u.row("pages/library/programs", 0, true);
        u.choose("Delete");
        CHECK(u.until([&] { return u.gui.modal() == "dialog_delete" && u.data("item.what") == "performance \"Zap Two\""; }) && u.shows(M + "delete"),
              "Delete asked about \"%s\"", u.data("item.what").c_str());
        u.click(M + "delete");
        CHECK(u.until([&] { return u.lineOf("bank.list", "GUI Bank") == 0; }), "deleting the bank's only preset left the bank");

        // ---- a bank's right-click menu: Rename, Delete; and the same from the keyboard, with Enter in each dialog
        auto press = [&](Key k) {
            const bool used = u.gui.keyDown(k, false, false);
            u.run(2);
            return used;
        };
        u.openSave([&] { u.click("topbar/save_menu"); u.choose("Save As..."); });
        CHECK(u.data("save.bank_name") == "My Presets", "the new bank offered is \"%s\"", u.data("save.bank_name").c_str());
        u.row(M + "banks", 0);
        CHECK(press(KeyEnter), "Enter in the Save dialog was left to the host");   // Save, into the offered new bank, "My Presets"
        CHECK(u.until([&] { return u.lineOf("bank.list", "My Presets") > 0; }), "Enter in the Save dialog did not make \"My Presets\"");
        // The factory's bank: read only, so its menu offers only what reads it; its row's icon is the chip with a lock,
        // and its tooltip says what it is
        CHECK(u.data("live.bank.kind").find("Yamaha FS1R\t4\n") != std::string::npos, "the factory's row's icon is not the locked chip (%s)", u.data("live.bank.kind").c_str());
        CHECK(u.rowTip("pages/library/banks", 0) == "Yamaha FS1R: the FS1R's factory performances, voices and Fseqs, built into FSVR; read only",
              "the factory's row's tooltip is \"%s\"", u.gui.tipOf("pages/library/banks").c_str());
        const std::string presetsTip = u.rowTip("pages/library/banks", u.lineOf("bank.list", "My Presets"));
        CHECK(presetsTip.rfind("My Presets: a folder of patch files, ", 0) == 0 && presetsTip.find("My Presets", 12) != std::string::npos,
              "a user bank's tooltip is \"%s\"", presetsTip.c_str());
        u.row("pages/library/banks", 0, true);
        u.menuIs({"Bank: Yamaha FS1R", "-", "Analyse 1792 New Sounds", "Analyse All Again"}, "the factory bank's");
        // Analyse on the factory's 1,792 new sounds: the status line counts them, the menu offers Stop Analysing alone
        // while it runs, and stops it; the sounds measured are no longer new
        u.choose("Analyse 1792 New Sounds");
        CHECK(u.until([&] { return u.data("live.message").rfind("Analysing Yamaha FS1R: ", 0) == 0 && u.data("live.message") != "Analysing Yamaha FS1R: 0 of 1792"; }, 20000),
              "Analyse on the factory's bank said \"%s\"", u.data("live.message").c_str());
        u.row("pages/library/banks", 0, true);
        u.menuIs({"Bank: Yamaha FS1R", "-", "Stop Analysing"}, "the factory bank's, analysing");
        u.shot("library_analysing");
        u.choose("Stop Analysing");
        CHECK(u.until([&] { return u.data("live.message").rfind("Stopped after analysing ", 0) == 0 && u.data("live.message").find(" of 1792 sounds of Yamaha FS1R: ") != std::string::npos; }, 20000),
              "Stop Analysing said \"%s\"", u.data("live.message").c_str());
        std::printf("check_gui: %s\n", u.data("live.message").c_str());
        {
            const int measured = std::atoi(u.data("live.message").c_str() + std::strlen("Stopped after analysing "));
            u.row("pages/library/banks", 0, true);
            const int left = u.newSounds();
            CHECK(measured > 0 && left == 1792 - measured, "after %d measured the factory's menu offers %d new sounds", measured, left);
            u.menuIs({"Bank: Yamaha FS1R", "-", u.analyseNew(left), "Analyse All Again"}, "the factory bank's, part analysed");
            u.gui.keyDown(KeyEscape, false, false);
        }
        // Delete and F2 on its row open nothing: those items are not its menu's
        u.row("pages/library/banks", 0);
        u.settle();
        press(KeyDelete);
        press(KeyF2);
        u.run(4);
        CHECK(u.gui.modal().empty(), "Delete or F2 on the factory's bank opened \"%s\"", u.gui.modal().c_str());
        u.row("pages/library/banks", u.lineOf("bank.list", "My Presets"), true);
        {   // a folder bank of its own: no Convert to Patch Files, which only a .syx file takes
            const int fresh = u.newSounds();
            CHECK(fresh >= 1, "My Presets' menu offers %d new sounds", fresh);
            u.menuIs({"Bank: My Presets", "-", "Rename", "Delete", "-", "Set Cover Image...", "-", u.analyseNew(fresh), "Analyse All Again"}, "a user bank's");
        }
        u.gui.keyDown(KeyEscape, false, false);
        // The focused list's ring lies under what is on a higher layer: the status box over the Banks column's foot
        // covers the ring's right edge, which shows above the box
        {
            Rect B, S;
            u.row("pages/library/banks", u.lineOf("bank.list", "My Presets"));
            u.settle();
            u.st->setData("live.message", "Analysing Yamaha FS1R: 212 of 1792, a message as wide as the Banks column and more");
            u.run(2);
            const auto at = [&](int x, int y) { return u.gui.pixels()[(size_t)y * u.gui.width() + x]; };
            if (u.rect("pages/library/banks", B) && u.rect("pages/library/message", S)) {
                const int x = B.x + B.w - 1, under = S.y + S.h / 2, above = B.y + B.h / 3;
                CHECK(!u.gui.focusPath().empty() && u.gui.focusPath() == "pages/library/banks", "the Banks column is not focused (%s)", u.gui.focusPath().c_str());
                const uint32_t ringUnder = at(x, under), ringAbove = at(x, above);
                u.shot("focus_under_status");
                press(KeyEscape);   // the focus let go
                CHECK(u.gui.focusPath().empty(), "Escape left the focus on %s", u.gui.focusPath().c_str());
                CHECK(ringAbove != at(x, above), "the Banks column's ring does not show above the status box (%08x)", ringAbove);
                CHECK(ringUnder == at(x, under), "the Banks column's ring shows over the status box (%08x, %08x without it)", ringUnder, at(x, under));
            }
            u.st->setData("live.message", "");
        }
        // F2 on the selected row opens Rename with the name focused; the first key replaces it, Enter renames
        u.row("pages/library/banks", u.lineOf("bank.list", "My Presets"));
        u.settle();
        CHECK(press(KeyF2) && u.until([&] { return u.gui.modal() == "dialog_bank_rename" && u.data("bank.name") == "My Presets" && u.data("bank.new_name") == "My Presets"; }),
              "F2 on the bank's row opened \"%s\" on \"%s\"", u.gui.modal().c_str(), u.data("bank.name").c_str());
        u.settle();
        CHECK(u.gui.focusPath() == M + "name" && !u.gui.typing(), "Rename Bank opened with the focus on \"%s\"", u.gui.focusPath().c_str());
        u.typeKeys("Renamed Bank");
        press(KeyEnter);
        CHECK(u.until([&] { return u.lineOf("bank.list", "Renamed Bank") > 0 && u.lineOf("bank.list", "My Presets") == 0; }), "Enter in Rename Bank did not rename");
        // Delete on the selected row asks, and Enter deletes
        u.row("pages/library/banks", u.lineOf("bank.list", "Renamed Bank"));
        u.settle();
        CHECK(press(KeyDelete) && u.until([&] { return u.gui.modal() == "dialog_bank_delete" && u.data("bank.name") == "Renamed Bank"; }),
              "Delete on the bank's row asked about \"%s\"", u.data("bank.name").c_str());
        press(KeyEnter);
        CHECK(u.until([&] { return u.lineOf("bank.list", "Renamed Bank") == 0; }) && fs::is_directory(tmp / "Library" / "Deleted" / "Renamed Bank"),   // a bank is a folder of patch files
              "Delete Bank did not move the bank to Deleted");

        // ---- the browser's own: the arrows beside the LCD, the quick form under it, stars, junk, the filters and Similar ----------
        {
            const std::string L = "pages/library/", list = L + "programs";
            Rect R;
            u.row(L + "banks", 0);
            u.click(L + "filters_clear");
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the factory bank lists %d performances", u.lines("live.browse.rows"));
            u.row(list, 2);   // Nightmare, picked from the factory bank's view
            CHECK(u.until([&] { return u.data("perf.name") == "Nightmare" && u.data("live.lcd.place") == "3 of 384"; }), "row 2 loaded \"%s\", placed \"%s\"",
                  u.data("perf.name").c_str(), u.data("live.lcd.place").c_str());
            // Previous and Next: side by side right of the LCD, at least 32 px, and each steps through that view
            Rect p, n, lcd;
            CHECK(u.rect("topbar/prev_patch", p) && u.rect("topbar/next_patch", n) && u.rect("topbar/lcd", lcd), "the top bar has no arrows");
            CHECK(p.w >= 32 && p.h >= 32 && n.w >= 32 && n.h >= 32 && p.y == n.y && p.x + p.w <= n.x && p.x >= lcd.x + lcd.w,
                  "the arrows are %dx%d at %d,%d and %dx%d at %d,%d, the LCD ends at %d", p.w, p.h, p.x, p.y, n.w, n.h, n.x, n.y, lcd.x + lcd.w);
            u.click("topbar/next_patch");
            CHECK(u.until([&] { return u.data("perf.name") == "Acid King" && u.data("live.lcd.place") == "4 of 384"; }), "Next loaded \"%s\", placed \"%s\"",
                  u.data("perf.name").c_str(), u.data("live.lcd.place").c_str());
            u.click("topbar/prev_patch");
            CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "Previous loaded \"%s\"", u.data("perf.name").c_str());
            u.gui.keyDown(KeyRight, false, false, true);   // Alt+Right, outside a text field
            u.run(2);
            CHECK(u.until([&] { return u.data("perf.name") == "Acid King"; }), "Alt+Right loaded \"%s\"", u.data("perf.name").c_str());
            u.gui.keyDown(KeyLeft, false, false, true);
            u.run(2);
            CHECK(u.until([&] { return u.data("perf.name") == "Nightmare"; }), "Alt+Left loaded \"%s\"", u.data("perf.name").c_str());
            u.row(list, 0);   // at the view's first row Previous is off
            CHECK(u.until([&] { return u.data("perf.name") == "Zap !" && u.get("browse.can_prev") == 0 && u.get("browse.can_next") == 1; }),
                  "at the first row the arrows are %g and %g", u.get("browse.can_prev"), u.get("browse.can_next"));
            u.shot("topbar_arrows");

            // The quick form: the LCD's name opens it, it searches every bank as it is typed, and a pick loads and closes it
            u.click("topbar/lcd_name");
            CHECK(u.get("browse.quick") == 1 && u.shows("quick_browser"), "the LCD's name did not open the quick form");
            u.click("quick_browser/search");
            u.typeKeys("vox", "live.browse.filter");
            // the answer to "vox", not the rows the form had before it: every row holds it in its name or category
            auto voxOnly = [&] {
                const std::string d = u.data("live.quick.rows");
                int n = 0;
                for (size_t p = 0; p < d.size(); ++n) {
                    const size_t e = std::min(d.find('\n', p), d.size());
                    std::string line = d.substr(p, e - p);
                    for (auto& c : line) c = (char)std::tolower((unsigned char)c);
                    size_t c = 0;   // past n, star and mark: the name and the category
                    for (int k = 0; k < 3 && c != std::string::npos; ++k) c = line.find('\t', c) == std::string::npos ? std::string::npos : line.find('\t', c) + 1;
                    const size_t bank = c == std::string::npos ? std::string::npos : line.find('\t', line.find('\t', c) + 1);
                    if (c == std::string::npos || line.substr(c, bank - c).find("vox") == std::string::npos) return false;
                    p = e + 1;
                }
                return n > 3;
            };
            CHECK(u.until(voxOnly), "the quick form found %d rows for \"vox\", or rows without it", u.lines("live.quick.rows"));
            u.gui.keyDown(KeyEnter, false, false);
            u.run(4);
            u.shot("quick_browser");
            u.row("quick_browser/programs", 0);
            CHECK(u.until([&] { return u.get("browse.quick") == 0 && u.data("perf.name").find("Vox") != std::string::npos && !u.shows("quick_browser"); }),
                  "the quick pick loaded \"%s\", the form %g", u.data("perf.name").c_str(), u.get("browse.quick"));
            u.click("topbar/lcd_name");
            u.click("quick_browser/close");
            CHECK(u.get("browse.quick") == 0 && !u.shows("quick_browser"), "Close left the quick form open");
            u.click("topbar/lcd_name");
            u.click("quick_browser/expand");
            CHECK(u.get("browse.quick") == 0 && u.shows("pages/library"), "More did not open the Browser page");
            u.st->setData("live.browse.filter", "");
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the search left %d rows", u.lines("live.browse.rows"));

            // A star from its cell: the Starred view lists it
            CHECK(u.rect(list, R), "no list");
            u.gui.wheel(R.x + 200, R.y + 100, 40, false);
            u.run(2);
            u.clickAt(R.x + 15, R.y + 11);   // row 0's star cell
            CHECK(u.until([&] { return u.data("live.browse.rows").rfind("1\t1\t", 0) == 0; }), "the star cell did not star row 1");
            u.filter("s:1");
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 1 && u.get("browse.show") == 1; }), "Starred lists %d rows", u.lines("live.browse.rows"));
            u.clickAt(R.x + 15, R.y + 11);
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 0; }), "a second click on the star left it starred");
            u.filter("s:0");
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 384 && u.get("browse.show") == 0; }), "All lists %d rows", u.lines("live.browse.rows"));
            // The row's menu: what the browser does with it, then what the old lists did
            u.row(list, 1, true);
            {   // "Analyse 1 New Sound" while Shaman has no analysis (the factory's run above may have measured it)
                std::vector<std::string> want = {"Shaman", "-", "Star", "Junk", "Not Junk", "Add Tag...", "Similar", "-", "Red", "Orange", "Yellow", "Green", "Cyan", "Blue",
                                                 "Purple", "No Colour", "Name Colours...", "-", "Rename", "Delete", "-", "Edit Attributes", "Copy Attributes",
                                                 "Paste Attributes", "-"};
                if (u.field("live.browse.rows", 2, 10) == "1") want.push_back("Analyse 1 New Sound");
                want.push_back("Analyse Again");
                u.menuIs(want, "a browser row's");
            }
            u.shot("library_row_menu");
            // A colour straight from the menu, and No Colour takes it off; a colour the library names shows its name.
            auto markOf = [&](const std::string& name) {   // the mark cell of the row of that name
                const std::string d = u.data("live.browse.rows");
                for (size_t p = 0; p < d.size();) {
                    const size_t e = std::min(d.find('\n', p), d.size());
                    std::vector<std::string> c;
                    for (size_t a = p; a <= e;) {
                        const size_t t = std::min(d.find('\t', a), e);
                        c.push_back(d.substr(a, t - a));
                        a = t + 1;
                    }
                    if (c.size() > 3 && c[3] == name) return c[2];
                    p = e + 1;
                }
                return std::string();
            };
            u.choose("Green");
            CHECK(u.until([&] { return markOf("Shaman") == "4"; }), "Green marked Shaman \"%s\"", markOf("Shaman").c_str());
            u.st->setData("live.mark.name.3", "Leads");   // as the library's state names colour 3
            u.row(list, 1, true);
            {
                const auto labels = u.gui.menuLabels();
                CHECK(std::find(labels.begin(), labels.end(), "Leads") != labels.end() && std::find(labels.begin(), labels.end(), "Yellow") == labels.end(),
                      "colour 3 named Leads does not show so in the menu");
            }
            u.choose("No Colour");
            CHECK(u.until([&] { return markOf("Shaman") == "0"; }), "No Colour left Shaman's mark \"%s\"", markOf("Shaman").c_str());
            u.st->setData("live.mark.name.3", "");
            u.row(list, 1, true);
            u.choose("Junk");
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 383; }), "junk is listed (%d rows)", u.lines("live.browse.rows"));
            // Junk under the Marks lists the junk alone, with its cross
            u.filter("s:9");
            CHECK(u.until([&] { return u.get("browse.show") == 9 && u.lines("live.browse.rows") == 1 && markOf("Shaman") == "8"; }),
                  "Junk lists %d rows, Shaman's mark \"%s\"", u.lines("live.browse.rows"), markOf("Shaman").c_str());
            u.row(list, 0, true);
            u.choose("Not Junk");
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 0; }), "Not Junk left %d rows in Junk", u.lines("live.browse.rows"));
            u.filter("s:0");
            CHECK(u.until([&] { return u.get("browse.show") == 0 && u.lines("live.browse.rows") == 384; }), "Not Junk did not list it again");
            // The switches: each one's count what the view holds of it, and a patch must have every one on
            u.filter("f:0");   // FSEQ
            CHECK(u.until([&] { return u.get("browse.f.fseq") == 1 && u.lines("live.browse.rows") > 0 && u.lines("live.browse.rows") < 384; }),
                  "Has FSEQ listed %d rows", u.lines("live.browse.rows"));
            const int fseqs = u.lines("live.browse.rows");
            u.filter("f:5");   // Bright
            CHECK(u.until([&] { return u.get("browse.f.bright") == 1 && u.lines("live.browse.rows") < fseqs; }), "FSEQ and Bright listed %d rows of %d",
                  u.lines("live.browse.rows"), fseqs);
            u.shot("library_filters");
            u.filter("f:5");
            CHECK(u.until([&] { return u.get("browse.f.bright") == 0 && u.lines("live.browse.rows") == fseqs; }), "Bright off left %d rows", u.lines("live.browse.rows"));
            // A section folds by its header, what it holds still filtering; Clear turns every filter off
            u.filter("h:3");   // Feature
            CHECK(u.until([&] { return u.get("browse.fold") == 8 && u.lineOf("live.browse.filters", "f:0") == 0; }) && u.lines("live.browse.rows") == fseqs,
                  "Feature did not fold (fold %g, %d rows)", u.get("browse.fold"), u.lines("live.browse.rows"));
            u.filter("s:1");
            u.click(L + "filters_clear");
            CHECK(u.until([&] { return u.get("browse.f.fseq") == 0 && u.get("browse.show") == 0 && u.lines("live.browse.rows") == 384; }),
                  "Clear left FSEQ %g, the marks %g, %d rows", u.get("browse.f.fseq"), u.get("browse.show"), u.lines("live.browse.rows"));
            CHECK(u.get("browse.fold") == 8, "Clear opened the folded sections (fold %g)", u.get("browse.fold"));
            u.filter("h:3");
            // Similar from the menu: its chip names the patch, and a click on it lets go
            CHECK(!u.shows(L + "similar"), "the Similar chip shows with nothing to be like");
            u.row(list, 1, true);
            u.choose("Similar");
            CHECK(u.until([&] { return u.shows(L + "similar") && u.data("live.browse.status").find("like Shaman") != std::string::npos; }),
                  "Similar did not list the patches like Shaman (\"%s\")", u.data("live.browse.status").c_str());
            u.shot("library_similar");
            u.click(L + "similar");
            CHECK(u.until([&] { return !u.shows(L + "similar") && u.lines("live.browse.rows") == 384; }), "the Similar chip did not let go");

            // The right column on the Browser: the bank chosen and the patch playing, in place of the operator; its
            // buttons star, colour, junk and find patches like the one playing
            auto starOf = [&](const std::string& name) {   // the star cell of the row of that name
                const std::string d = u.data("live.browse.rows");
                for (size_t p = 0; p < d.size();) {
                    const size_t e = std::min(d.find('\n', p), d.size());
                    const std::string line = d.substr(p, e - p);
                    const size_t a = line.find('\t'), b = line.find('\t', a + 1), c = line.find('\t', b + 1), n = line.find('\t', c + 1);
                    if (n != std::string::npos && line.substr(c + 1, n - c - 1) == name) return line.substr(a + 1, b - a - 1);
                    p = e + 1;
                }
                return std::string();
            };
            CHECK(u.shows("browse_info") && !u.shows("opcol"), "the Browser shows the operator column, not the bank and patch");
            u.gui.wheel(R.x + 200, R.y + 100, 1e6, false);   // the list's top
            u.run(2);
            u.row(list, 2);   // Nightmare
            CHECK(u.until([&] { return u.data("live.info.name") == "Nightmare" && u.data("live.info.place").find("A003") != std::string::npos; }),
                  "the column shows \"%s\", \"%s\"", u.data("live.info.name").c_str(), u.data("live.info.place").c_str());
            CHECK(u.data("live.info.bank") == "Yamaha FS1R" && u.data("live.info.bank_facts") == "by Yamaha" &&
                      u.data("live.info.bank_notes") == "Holds 384 performances, 1408 voices and 90 Fseqs",
                  "the bank is \"%s\", \"%s\", \"%s\"", u.data("live.info.bank").c_str(), u.data("live.info.bank_facts").c_str(), u.data("live.info.bank_notes").c_str());
            // A performance's four parts, its effects and its Fseq, and who made it: Nightmare plays its voice on two parts
            // and no Fseq, Hollywood four voices and the Fseq 2BarBeat on part 2. A voice shows none of them.
            auto parts = [&] {
                std::string s;
                for (int p = 1; p <= 4; ++p) s += (p > 1 ? "|" : "") + u.data("live.info.part." + std::to_string(p));
                return s;
            };
            CHECK(u.get("info.kind") == 0 && parts() == "Nightmare|Nightmare|off|off" && u.data("live.info.details") == "Hall2 \xC2\xB7 Flanger \xC2\xB7 Symphonic" &&
                      u.data("live.info.by") == "by Yamaha" && u.shows("browse_info/part_3_off") && !u.shows("browse_info/part_3") && u.shows("browse_info/part_1") &&
                      !u.shows("browse_info/part_1_off") && u.get("info.part.3.on") == 0 && u.get("info.part.2.on") == 1 && u.shows("browse_info/perf_notes") &&
                      !u.shows("browse_info/notes"),
                  "Nightmare's parts are \"%s\", its effects \"%s\", its author \"%s\"", parts().c_str(), u.data("live.info.details").c_str(),
                  u.data("live.info.by").c_str());
            {   // "off" in the notes' grey, a voice's name in white: the brightest pixel of each
                auto brightest = [&](const std::string& path) {
                    Rect r;
                    int best = 0;
                    if (u.gui.widgetRect(path, r))
                        for (int y = r.y; y < r.y + r.h; ++y)
                            for (int x = r.x; x < r.x + r.w; ++x) {
                                const uint32_t p = u.gui.pixels()[(size_t)y * u.gui.width() + x];
                                best = std::max(best, (int)((77 * (p >> 16 & 255) + 150 * (p >> 8 & 255) + 29 * (p & 255)) >> 8));
                            }
                    return best;
                };
                const int off = brightest("browse_info/part_3_off"), voice = brightest("browse_info/part_1");
                CHECK(off > 100 && off < 190 && voice > 230, "part 3's \"off\" is drawn at %d, part 1's voice at %d", off, voice);
            }
            u.row(list, 5);   // Hollywood
            CHECK(u.until([&] { return u.data("live.info.name") == "Hollywood"; }) && parts() == "LFO Pad|FseqBase01|HitMatrial|HitMatrial" &&
                      u.data("live.info.details") == "Room1 \xC2\xB7 Symphonic \xC2\xB7 A-Wah +Odrv\nFseq 2BarBeat",
                  "Hollywood's parts are \"%s\", its effects and Fseq \"%s\"", parts().c_str(), u.data("live.info.details").c_str());
            u.shot("library_info_parts");
            u.click(L + "tab_voice");   // the voice the selected part plays: Hollywood's part 1
            CHECK(u.until([&] { return u.get("info.kind") == 1 && u.data("live.info.name") == "LFO Pad"; }) && parts() == "|||" &&
                      u.data("live.info.details").empty() && u.data("live.info.by") == "by Yamaha" && !u.shows("browse_info/part_1") && u.shows("browse_info/notes"),
                  "the Voices tab's column shows \"%s\" (kind %g) with parts \"%s\"", u.data("live.info.name").c_str(), u.get("info.kind"), parts().c_str());
            u.click(L + "tab_perf");
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the Performances tab came back with %d rows", u.lines("live.browse.rows"));
            u.settle();   // the list reveals the patch playing as it comes back: from its top again
            u.gui.wheel(R.x + 200, R.y + 100, 1e6, false);
            u.run(2);
            u.row(list, 2);   // Nightmare again, for the buttons
            CHECK(u.until([&] { return u.get("info.kind") == 0 && u.data("live.info.name") == "Nightmare"; }), "back on Nightmare the column shows \"%s\"",
                  u.data("live.info.name").c_str());
            u.click("browse_info/star");
            CHECK(u.until([&] { return u.get("info.star") == 1 && starOf("Nightmare") == "1"; }), "the column's Star left Nightmare's star \"%s\"",
                  starOf("Nightmare").c_str());
            u.click("browse_info/mark_4");
            CHECK(u.until([&] { return u.get("info.mark") == 4 && markOf("Nightmare") == "4"; }), "the column's green left Nightmare's mark \"%s\"",
                  markOf("Nightmare").c_str());
            u.shot("library_info");
            u.click("browse_info/mark_0");
            CHECK(u.until([&] { return u.get("info.mark") == 0 && markOf("Nightmare") == "0"; }), "No colour left Nightmare's mark \"%s\"",
                  markOf("Nightmare").c_str());
            u.click("browse_info/star");
            CHECK(u.until([&] { return u.get("info.star") == 0 && starOf("Nightmare") == "0"; }), "Star again left Nightmare starred");
            u.click("browse_info/junk");
            CHECK(u.until([&] { return u.get("info.junk") == 1 && u.lines("live.browse.rows") == 383; }), "the column's Junk left %d rows",
                  u.lines("live.browse.rows"));
            u.click("browse_info/junk");
            CHECK(u.until([&] { return u.get("info.junk") == 0 && u.lines("live.browse.rows") == 384; }), "Junk again left %d rows", u.lines("live.browse.rows"));
            u.click("browse_info/similar");
            CHECK(u.until([&] { return u.shows(L + "similar") && u.data("live.browse.status").find("like Nightmare") != std::string::npos; }),
                  "the column's Similar did not list the patches like Nightmare (\"%s\")", u.data("live.browse.status").c_str());
            u.click(L + "similar");
            CHECK(u.until([&] { return !u.shows(L + "similar") && u.lines("live.browse.rows") == 384; }), "the Similar chip did not let go");

            // Play: the riff of the patch playing, Nightmare's category's (Fx: Held), its button lit while it plays and its
            // tooltip naming it and Space; a second press puts it out. Space does the same on the Browser page, and in the
            // filter box is a space typed.
            {
                Rect pr;
                u.rect("browse_info/play", pr);
                auto look = [&] {   // with the pointer on the title beside it, so a hover never counts as lit
                    Rect t;
                    if (u.rect("browse_info/title_patch", t)) u.gui.mouseMove(t.x + 2, t.y + 2, false);
                    u.run(2);
                    std::vector<uint32_t> v;
                    for (int y = pr.y; y < pr.y + pr.h; ++y)
                        for (int x = pr.x; x < pr.x + pr.w; ++x) v.push_back(u.gui.pixels()[(size_t)y * u.gui.width() + x]);
                    return v;
                };
                CHECK(u.until([&] { return u.data("live.info.riff") == "Play category riff: Held"; }) && u.gui.tipOf("browse_info/play") == "Play category riff: Held (Space)",
                      "Play's tooltip reads \"%s\"", u.gui.tipOf("browse_info/play").c_str());
                const auto unlit = look();
                u.click("browse_info/play");
                CHECK(u.until([&] { return u.get("info.riff") == 1 && u.st->noteHeld(48); }, 3000), "Play did not play Nightmare's riff (info.riff %g)", u.get("info.riff"));
                CHECK(look() != unlit, "Play is not lit while the riff plays");
                u.shot("library_play");
                u.click("browse_info/play");
                CHECK(u.until([&] { return u.get("info.riff") == 0 && !u.st->noteHeld(48); }, 3000) && look() == unlit,
                      "a second press did not stop the riff and put Play out (info.riff %g)", u.get("info.riff"));
                CHECK(u.gui.keyDown(KeyNone, false, false, false, ' ') && u.until([&] { return u.get("info.riff") == 1; }, 3000), "Space did not play the riff");
                CHECK(u.gui.keyDown(KeyNone, false, false, false, ' ') && u.until([&] { return u.get("info.riff") == 0; }, 3000), "Space again did not stop it");
                u.click(L + "search");
                u.gui.keyDown(KeyNone, false, false, false, ' ');
                CHECK(u.gui.charPending(), "Space in the filter box took its own character");
                if (u.gui.charPending()) u.gui.keyChar(' ');
                u.settle();
                CHECK(u.data("live.browse.filter") == " " && u.get("info.riff") == 0, "Space in the filter box typed \"%s\", info.riff %g",
                      u.data("live.browse.filter").c_str(), u.get("info.riff"));
                u.gui.keyDown(KeyEscape, false, false);
                u.st->setData("live.browse.filter", "");
                CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the filter did not clear");
                u.settle();
                u.gui.wheel(R.x + 200, R.y + 100, 1e6, false);   // the list's top
                u.run(2);
                u.row(list, 2);   // the list has the keyboard again, Nightmare playing
                CHECK(u.until([&] { return u.data("live.info.name") == "Nightmare"; }), "row 2 shows \"%s\", not Nightmare", u.data("live.info.name").c_str());
            }

            // A pack's card: its SVG cover drawn, who made it, and in its details what pack.json says and what the pack holds,
            // the wheel scrolling them; Set Cover Image... (as its file dialog leaves the path) takes a PNG in its place
            {
                const fs::path pack = tmp / "Library" / "Wave Pack";
                fs::create_directories(pack, ec);
                for (auto& e : fs::directory_iterator(tmp / "Library" / "Deleted" / "Renamed Bank", ec))
                    if (e.path().extension() == ".synp") {
                        fs::copy_file(e.path(), pack / "Wave One.synp", ec);
                        break;
                    }
                auto text = [&](const fs::path& p, const std::string& s) { std::ofstream(p, std::ios::binary) << s; };
                text(pack / "pack.json", R"({"schema": 2, "title": "Wave Pack", "subtitle": "Waves to play", "creators": ["Wave Co"], "image": "cover.svg", )"
                                         R"("version": "1.2", "released": "2025-03-01", "licence": "CC BY 4.0", "homepage": "https://example.com/waves", )"
                                         R"("tags": ["Pads", "Bells"], "description": "Twelve sounds made of waves: a sine that turns to noise as it is held, )"
                                         R"(a bell whose partials drift apart, and a pad that breathes. Each was made on the operators alone, no Fseq."})");
                text(pack / "cover.svg", R"x(<svg xmlns="http://www.w3.org/2000/svg" viewBox="0 0 600 600"><defs><linearGradient id="g" x1="0" y1="0" x2="1" y2="1">)x"
                                         R"x(<stop offset="0" stop-color="#1d3557"/><stop offset="1" stop-color="#e63946"/></linearGradient></defs>)x"
                                         R"x(<rect width="600" height="600" fill="url(#g)"/><path d="M0 330 C 100 250, 200 410, 300 330 S 500 250, 600 330" )x"
                                         R"x(stroke="#f1faee" stroke-width="24" fill="none"/><circle cx="460" cy="150" r="70" fill="#f4d35e"/>)x"
                                         R"x(<text x="40" y="560" font-size="64" fill="#fff">WAVES</text></svg>)x");
                CHECK(u.until([&] { return u.lineOf("bank.list", "Wave Pack") > 0; }), "the pack is no bank");
                const int packRow = u.lineOf("bank.list", "Wave Pack");
                u.row(L + "banks", packRow);
                CHECK(u.until([&] { return u.data("live.info.bank") == "Wave Pack" && !u.data("live.info.cover").empty(); }, 4000),
                      "the pack's card shows \"%s\", its cover \"%s\"", u.data("live.info.bank").c_str(), u.data("live.info.cover").c_str());
                CHECK(u.data("live.info.bank_facts") == "by Wave Co" && u.data("live.info.bank_notes").rfind("Waves to play\nHolds 1 performance", 0) == 0 &&
                          u.data("live.info.bank_notes").find("\nTags: Pads, Bells\n\nTwelve sounds made of waves") != std::string::npos,
                      "the pack's card says \"%s\", \"%s\"", u.data("live.info.bank_facts").c_str(), u.data("live.info.bank_notes").c_str());
                u.settle();
                u.shot("library_pack");
                Rect N;
                CHECK(u.rect("browse_info/bank_notes", N) && u.gui.scrollOf("browse_info/bank_notes") == 0, "the details are not at their top");
                u.gui.wheel(N.x + 60, N.y + 20, -2, false);
                u.run(2);
                const int scrolled = u.gui.scrollOf("browse_info/bank_notes");
                CHECK(scrolled > 0, "two wheel notches over the details scrolled them %d px", scrolled);
                u.shot("library_pack_scrolled");
                u.gui.wheel(N.x + 60, N.y + 20, -100, false);
                u.run(2);
                CHECK(u.gui.scrollOf("browse_info/bank_notes") > scrolled, "the wheel did not reach the details' end");
                // Set Cover Image... is the pack's row's menu's; the file the dialog gives is the cover
                u.row(L + "banks", packRow, true);
                const int fresh = u.newSounds();
                CHECK(fresh >= 1, "Wave Pack's menu offers %d new sounds", fresh);
                u.menuIs({"Bank: Wave Pack", "-", "Rename", "Delete", "-", "Set Cover Image...", "-", u.analyseNew(fresh), "Analyse All Again"}, "a pack's");
                // Analyse: Wave One played as the probe and measured, its analysis in its own file; the status line
                // says what it found, and the menu has no new sounds to offer after it
                u.choose(u.analyseNew(fresh));
                CHECK(u.until([&] { return u.data("live.message").rfind("Analysed ", 0) == 0 && u.data("live.message").find(" of Wave Pack: ") != std::string::npos; }, 30000),
                      "Analyse Sounds on the pack said \"%s\"", u.data("live.message").c_str());
                {
                    std::ifstream in(pack / "Wave One.synp", std::ios::binary);
                    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    synp::Patch p;
                    std::string err;
                    const synp::json::Value* a = synp::read(bytes, p, err) ? p.meta.get("analysis") : nullptr;
                    CHECK(a && a->get("renderer") && a->get("renderer")->str() == "fsvr probe C4", "Wave One.synp's meta.analysis is %s",
                          a ? synp::json::stringify(*a).c_str() : "missing");
                }
                u.settle();
                u.shot("library_analysed");
                std::printf("check_gui: %s\n", u.data("live.message").c_str());
                u.row(L + "banks", packRow, true);
                CHECK(u.until([&] { return u.field("live.bank.rows", packRow, 7) == "0"; }), "Wave Pack's row counts %s new sounds after its run",
                      u.field("live.bank.rows", packRow, 7).c_str());
                u.row(L + "banks", packRow, true);
                u.menuIs({"Bank: Wave Pack", "-", "Rename", "Delete", "-", "Set Cover Image...", "-", "Analyse All Again"}, "a pack's, analysed");
                u.gui.keyDown(KeyEscape, false, false);
                {   // A sound's notes are markdown: the heading that names it left out (the card names it), headings in the
                    // section font, **bold** bright, *italic* plain, a bullet a dot, a link its text; and they scroll
                    const fs::path folder = tmp / "Library" / "Zz Notes";
                    fs::create_directories(folder, ec);
                    std::ifstream in(pack / "Wave One.synp", std::ios::binary);
                    const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    synp::Patch p;
                    std::string err;
                    CHECK(synp::read(bytes, p, err), "Wave One.synp does not read: %s", err.c_str());
                    // the card names a performance by its sysex's name, Zap Two here, so the heading that names it is that
                    const std::string md = "# Zap Two\n\nSteel plates struck by felt hammers: a **soft**, round tone, *an octave up*, quick to fade.\n\n"
                                           "## How it is made\n\n- A carrier at twice the key under a modulator at four times it\n"
                                           "- Built as an FS1R performance; see [the pack](https://example.com/bells)\n\n"
                                           "## How it sounds\n\nBright at first, then round.\n\n## Used on\n\nNone known.\n";
                    p.meta.set("uid", synp::json::Value::string(synp::newUid()));   // a patch of its own, not Wave One's copy
                    p.meta.set("description", synp::json::Value::string(md));
                    const std::vector<uint8_t> out = synp::write(p);
                    std::ofstream(folder / "Celesta.synp", std::ios::binary).write((const char*)out.data(), (std::streamsize)out.size());
                    CHECK(u.until([&] { return u.lineOf("bank.list", "Zz Notes") > 0; }), "the folder Zz Notes is no bank");
                    u.row(L + "banks", u.lineOf("bank.list", "Zz Notes"));
                    CHECK(u.until([&] { return u.lines("live.browse.rows") == 1; }), "Zz Notes lists %d sounds", u.lines("live.browse.rows"));
                    u.row(list, 0);
                    CHECK(u.until([&] { return u.data("live.info.name") == "Zap Two" && u.data("live.info.place").find("Zz Notes") != std::string::npos &&
                                               u.data("live.info.notes").rfind("Steel plates", 0) == 0; }),
                          "Celesta's notes are \"%s\" (the card shows \"%s\", \"%s\")", u.data("live.info.notes").substr(0, 60).c_str(), u.data("live.info.name").c_str(),
                          u.data("live.info.place").c_str());
                    // as the textbox lays them out
                    const auto& names = u.gui.skin().fontNames;
                    auto fontOf = [&](const char* n) { return (int)(std::find(names.begin(), names.end(), n) - names.begin()); };
                    const int body = fontOf("library_info_grey_10"), head = fontOf("library_section_12"), bold = fontOf("library_info_bright_10");
                    std::string shown, fonts;
                    for (const MdLine& l : markdownLines(u.gui.skin().fonts, u.data("live.info.notes"), 200, body, head, bold)) {
                        for (const MdRun& r : l.runs) {
                            shown += (r.x > 0 && !l.runs.empty() && &r != &l.runs[0] ? " " : "") + r.text;
                            if (r.font == head) fonts += "[h:" + r.text + "]";
                            if (r.font == bold) fonts += "[b:" + r.text + "]";
                        }
                        shown += "\n";
                    }
                    CHECK(shown.find("\xE2\x80\xA2 A carrier") != std::string::npos && shown.find("the pack") != std::string::npos &&
                              shown.find("http") == std::string::npos && shown.find('*') == std::string::npos && shown.find('#') == std::string::npos &&
                              fonts.find("[b:soft]") != std::string::npos && fonts.find("[h:How][h:it][h:is][h:made]") != std::string::npos,
                          "Celesta's notes lay out as \"%s\" (%s)", shown.c_str(), fonts.c_str());
                    // drawn: the bold brighter than the body's grey can be; scrolled, a heading in the section font's green
                    Rect P;
                    auto most = [&](auto score) {
                        int best = 0;
                        for (int y = P.y; y < P.y + P.h; ++y)
                            for (int x = P.x; x < P.x + P.w; ++x) best = std::max(best, score(u.gui.pixels()[(size_t)y * u.gui.width() + x]));
                        return best;
                    };
                    auto luma = [](uint32_t q) { return (int)((77 * (q >> 16 & 255) + 150 * (q >> 8 & 255) + 29 * (q & 255)) >> 8); };
                    auto green = [](uint32_t q) { return (int)(q >> 8 & 255) - (int)(q >> 16 & 255); };
                    u.settle();
                    CHECK(u.rect("browse_info/perf_notes", P) && u.gui.scrollOf("browse_info/perf_notes") == 0, "Celesta's notes are not at their top");
                    CHECK(most(luma) > 215, "Celesta's **soft** is drawn no brighter than %d", most(luma));
                    u.shot("library_notes_markdown");
                    u.gui.wheel(P.x + 60, P.y + 20, -2, false);
                    u.run(2);
                    CHECK(u.gui.scrollOf("browse_info/perf_notes") > 0, "two wheel notches over Celesta's notes scrolled them %d px", u.gui.scrollOf("browse_info/perf_notes"));
                    u.gui.wheel(P.x + 60, P.y + 20, -100, false);
                    u.run(2);
                    u.settle();
                    CHECK(most(green) > 40, "no heading in the section font's green shows in Celesta's notes, scrolled to their end (%d)", most(green));
                    u.shot("library_notes_markdown_scrolled");
                    fs::remove_all(folder, ec);
                    CHECK(u.until([&] { return u.lineOf("bank.list", "Zz Notes") == 0 && u.lineOf("bank.list", "Wave Pack") == packRow; }), "Zz Notes stayed a bank");
                    u.row(L + "banks", packRow);
                    CHECK(u.until([&] { return u.data("live.info.bank") == "Wave Pack"; }), "the Wave Pack's card did not come back");
                }
                std::vector<uint8_t> px(300 * 200 * 4);
                for (int y = 0; y < 200; ++y)
                    for (int x = 0; x < 300; ++x) {
                        uint8_t* p = &px[(size_t)(y * 300 + x) * 4];
                        p[0] = (uint8_t)(40 + x * 200 / 300), p[1] = 160, p[2] = (uint8_t)(220 - y), p[3] = 255;
                    }
                const fs::path picture = tmp / "New Cover.png";
                stbi_write_png(picture.u8string().c_str(), 300, 200, 4, px.data(), 300 * 4);
                const std::string was = u.data("live.info.cover");
                u.st->setData("bank.cover", picture.u8string());
                CHECK(u.until([&] { return fs::exists(pack / "cover.png") && !u.data("live.info.cover").empty() && u.data("live.info.cover") != was; }, 4000),
                      "Set Cover Image left the cover \"%s\" (%s)", u.data("live.info.cover").c_str(), u.data("live.message").c_str());
                u.settle();
                u.shot("library_pack_cover");
                fs::remove_all(pack, ec);
                CHECK(u.until([&] { return u.lineOf("bank.list", "Wave Pack") == 0; }), "the pack stayed");
                // FSVR_GUI_PACKS: pack folders (FS1x's, say), separated by ';', each copied in and its card shot as
                // library_pack_<folder>: to look at, nothing checked
                if (const char* more = std::getenv("FSVR_GUI_PACKS"))
                    for (std::string all = more; !all.empty();) {
                        const size_t semi = std::min(all.find(';'), all.size());
                        const fs::path from = fs::u8path(all.substr(0, semi)), to = tmp / "Library" / from.filename();
                        all.erase(0, std::min(semi + 1, all.size()));
                        fs::copy(from, to, fs::copy_options::recursive, ec);
                        const std::string name = from.filename().u8string();
                        if (!u.until([&] { return u.lineOf("bank.list", name) > 0; }, 8000)) continue;
                        u.row(L + "banks", u.lineOf("bank.list", name));
                        u.until([&] { return u.data("live.info.bank") == name && !u.data("live.info.cover").empty(); }, 4000);
                        u.settle();
                        u.shot(("library_pack_" + name).c_str());
                        std::printf("check_gui: %s: \"%s\", \"%s\"\n", name.c_str(), u.data("live.info.bank_facts").c_str(), u.data("live.info.bank_notes").substr(0, 400).c_str());
                        // FSVR_GUI_FEATURES: and each Feature switch's rows, their names, to set beside what the pack says of them (the
                        // rows are folded, a group one row; every patch is mono or poly, so those two lists are all of them)
                        if (std::getenv("FSVR_GUI_FEATURES")) {
                            u.filter("h:0");   // Marks folded, so Feature's rows are in view
                            u.until([&] { return u.lineOf("live.browse.filters", "s:1") == 0; });
                            static const char* const params[5] = {"browse.f.fseq", "browse.f.formant", "browse.f.unvoiced", "browse.f.mono", "browse.f.poly"};
                            for (int k = 0; k < 5; ++k) {
                                const std::string was = u.data("live.browse.rows");
                                u.filter("f:" + std::to_string(k));
                                u.until([&] { return u.get(params[k]) == 1 && u.data("live.browse.rows") != was; }, 3000);
                                u.settle();
                                std::string names;
                                const std::string d = u.data("live.browse.rows");
                                for (size_t p = 0; p < d.size();) {
                                    const size_t e = std::min(d.find('\n', p), d.size());
                                    std::string line = d.substr(p, e - p);
                                    for (int c = 0; c < 3; ++c) line.erase(0, std::min(line.find('\t'), line.size() - 1) + 1);
                                    names += line.substr(0, line.find('\t')) + "|";
                                    p = e + 1;
                                }
                                std::printf("check_gui: %s %s %d: %s\n", name.c_str(), params[k], u.lines("live.browse.rows"), names.c_str());
                                u.filter("f:" + std::to_string(k));
                                u.until([&] { return u.get(params[k]) == 0 && u.data("live.browse.rows") == was; }, 3000);
                            }
                            u.filter("h:0");
                            u.until([&] { return u.lineOf("live.browse.filters", "s:1") > 0; });
                        }
                        fs::remove_all(to, ec);
                        u.until([&] { return u.lineOf("bank.list", name) == 0; }, 8000);
                    }
                u.row(L + "banks", 0);
                CHECK(u.until([&] { return u.get("browse.bank") == 0 && u.lines("live.browse.rows") == 384; }), "back on the factory's bank: %d rows", u.lines("live.browse.rows"));
            }

            // The Banks column is a tree: a folder of folders starts folded under its arrow. A press on the arrow opens it
            // and chooses nothing, Left goes from a bank to the one it is in and folds that, Right opens it, and a bank
            // chosen inside a folded one (by its param, as a load does) opens it to show the bank. A bank chosen with a
            // press plays its first patch.
            {
                const fs::path tree = tmp / "Library" / "Tree Pack", two = tmp / "Library" / "Tree Two";
                std::vector<fs::path> files;
                for (auto& e : fs::directory_iterator(tmp / "Library" / "Deleted" / "Renamed Bank", ec))
                    if (e.path().extension() == ".synp") files.push_back(e.path());
                CHECK(!files.empty(), "Renamed Bank holds no patch file");
                for (const fs::path& d : {tree / "Sub A", tree / "Sub B", two}) {
                    fs::create_directories(d, ec);
                    if (!files.empty()) fs::copy_file(files[0], d / "One.synp", ec);
                }
                CHECK(u.until([&] { return u.lineOf("bank.list", "Tree Two") > 0 && u.lineOf("bank.list", "  Sub B") > 0; }, 8000), "the tree's folders are no banks");
                const int top = u.lineOf("bank.list", "Tree Pack");
                CHECK(u.lineOf("bank.list", "  Sub A") == top + 1 && u.lineOf("bank.list", "  Sub B") == top + 2 && u.lineOf("bank.list", "Tree Two") == top + 3,
                      "the tree's banks are not in order under Tree Pack (row %d)", top);
                const std::string banks = L + "banks";
                Rect R;
                u.rect(banks, R);
                const auto [pitch, high] = u.rowsOf(banks);
                u.row(banks, top + 1);   // folded: the row under Tree Pack is Tree Two
                CHECK(u.until([&] { return u.get("browse.bank") == top + 3; }), "the row under a folded Tree Pack chose bank %g, not Tree Two (%d)", u.get("browse.bank"), top + 3);
                // Tree Two chosen with a press: its first patch plays
                CHECK(u.until([&] { return u.data("live.info.bank") == "Tree Two" && u.lines("live.browse.rows") == 1 && u.get("browse.row") == 1 && u.get("perf.bank") == 1; }),
                      "choosing Tree Two left row %g lit, perf bank %g (\"%s\")", u.get("browse.row"), u.get("perf.bank"), u.data("perf.name").c_str());
                u.clickAt(R.x + 27, R.y + top * pitch + high / 2);   // Tree Pack's arrow
                u.settle();
                CHECK(u.get("browse.bank") == top + 3, "the arrow chose bank %g", u.get("browse.bank"));
                u.shot("library_tree");
                u.row(banks, top + 2);
                CHECK(u.until([&] { return u.get("browse.bank") == top + 2 && u.data("live.info.bank") == "Sub B"; }), "the opened tree's third row chose bank %g (\"%s\")",
                      u.get("browse.bank"), u.data("live.info.bank").c_str());
                u.gui.keyDown(KeyLeft, false, false);   // to Tree Pack
                CHECK(u.until([&] { return u.get("browse.bank") == top; }), "Left on Sub B went to bank %g, not Tree Pack", u.get("browse.bank"));
                u.gui.keyDown(KeyLeft, false, false);   // folded
                u.settle();
                u.row(banks, top + 1);
                CHECK(u.until([&] { return u.get("browse.bank") == top + 3; }), "Left did not fold Tree Pack: its next row chose bank %g", u.get("browse.bank"));
                u.row(banks, top);
                u.gui.keyDown(KeyRight, false, false);   // open again
                u.settle();
                u.row(banks, top + 1);
                CHECK(u.until([&] { return u.get("browse.bank") == top + 1; }), "Right did not open Tree Pack: its next row chose bank %g", u.get("browse.bank"));
                u.gui.keyDown(KeyLeft, false, false);
                u.gui.keyDown(KeyLeft, false, false);   // Tree Pack folded, chosen
                u.settle();
                u.set("browse.bank", top + 2);   // Sub B, as a load opens its bank
                u.settle();
                CHECK(u.lit(banks, top + 2), "choosing Sub B by its param did not open Tree Pack to show it lit");
                fs::remove_all(tree, ec);
                fs::remove_all(two, ec);
                u.row(banks, 0);
                CHECK(u.until([&] { return u.lineOf("bank.list", "Tree Pack") == 0 && u.lineOf("bank.list", "Tree Two") == 0; }, 8000), "the tree's banks stayed");
            }

            // The grid: the same rows as cells, five to a line. A press on a cell picks its row, its star stars it, a
            // right-click opens its row's menu, and a wheel notch moves a line of cells.
            u.click(L + "view_grid");
            CHECK(u.until([&] { return u.get("browse.view") == 1; }) && u.shows(L + "programs_grid") && !u.shows(list) && !u.shows(L + "head_name"),
                  "the Grid switch did not show the grid");
            Rect G;
            if (u.rect(L + "programs_grid", G)) {
                const int pitchX = 153, pitchY = 47;   // the cells, 150 x 44, and their gap, as the skin has them
                auto nameAt = [&](int n) {   // the name of row n, from 1
                    const std::string d = u.data("live.browse.rows");
                    size_t p = 0;
                    for (int k = 1; k < n && p != std::string::npos; ++k) p = d.find('\n', p) + 1;
                    const std::string line = d.substr(p, d.find('\n', p) - p);
                    size_t f = 0;
                    for (int k = 0; k < 3 && f != std::string::npos; ++k) f = line.find('\t', f) + 1;
                    return line.substr(f, line.find('\t', f) - f);
                };
                u.gui.wheel(G.x + 200, G.y + 100, 1e6, false);
                u.run(2);
                u.clickAt(G.x + 2 * pitchX + 60, G.y + pitchY + 10);   // the third cell of the second line: row 8
                CHECK(u.until([&] { return u.get("browse.row") == 8 && u.data("live.info.name") == nameAt(8); }), "a press on the eighth cell chose row %g (\"%s\")",
                      u.get("browse.row"), u.data("live.info.name").c_str());
                const std::string eighth = nameAt(8);
                u.clickAt(G.x + 2 * pitchX + 137, G.y + pitchY + 12);   // its star
                CHECK(u.until([&] { return starOf(eighth) == "1"; }) && u.get("browse.row") == 8, "the cell's star left %s's star \"%s\"", eighth.c_str(),
                      starOf(eighth).c_str());
                u.shot("library_grid");
                u.clickAt(G.x + 2 * pitchX + 137, G.y + pitchY + 12);
                CHECK(u.until([&] { return starOf(eighth) == "0"; }), "the cell's star again left %s starred", eighth.c_str());
                u.rclickAt(G.x + pitchX + 60, G.y + 10);   // the second cell's menu
                CHECK(u.until([&] { return u.data("browse.context").rfind("1\t2\t", 0) == 0; }), "a right-click on the second cell gave the row \"%s\"",   // row 1 from 0, its n 2
                      u.data("browse.context").substr(0, 40).c_str());
                u.choose("Star");
                CHECK(u.until([&] { return starOf(nameAt(2)) == "1"; }), "the second cell's menu did not star %s", nameAt(2).c_str());
                u.rclickAt(G.x + pitchX + 60, G.y + 10);
                u.choose("Star");
                CHECK(u.until([&] { return starOf(nameAt(2)) == "0"; }), "the second cell's menu did not take %s's star off", nameAt(2).c_str());
                u.gui.wheel(G.x + 200, G.y + 100, -1, false);   // a line of cells down
                u.run(2);
                u.clickAt(G.x + 60, G.y + 10);   // the first cell in view: the second line's, row 6
                CHECK(u.until([&] { return u.get("browse.row") == 6; }), "after a wheel notch the first cell chose row %g", u.get("browse.row"));
            }
            u.click(L + "view_list");
            CHECK(u.until([&] { return u.get("browse.view") == 0; }) && u.shows(list) && !u.shows(L + "programs_grid"), "the List switch did not show the list");

            // Picking several: Ctrl picks a row or lets it go, Shift picks the rows from the one last pressed, and neither
            // loads; Shift+Down picks on, Ctrl+A picks every row, Esc lets them go. With two or more the column is theirs,
            // its Star and colours act on them all, as the row menu does on one of them, and Add Tag... tags them all.
            {
                Rect P;
                u.rect(list, P);
                const auto [pitch, high] = u.rowsOf(list);
                auto pickRow = [&](int n, bool shift, bool ctrl) { u.clickWith(P.x + 60, P.y + n * pitch + high / 2, shift, ctrl); };
                auto cellOf = [&](int n, int k) {   // row n's (from 1) k-th cell (from 0)
                    const std::string d = u.data("live.browse.rows");
                    size_t p = 0;
                    for (int r = 1; r < n && p != std::string::npos; ++r) p = d.find('\n', p) + 1;
                    std::string line = d.substr(p, d.find('\n', p) - p);
                    for (int c = 0; c < k; ++c) line.erase(0, std::min(line.find('\t'), line.size() - 1) + 1);
                    return line.substr(0, line.find('\t'));
                };
                auto picks = [&] { return u.lines("browse.picked"); };
                u.gui.wheel(P.x + 200, P.y + 100, 1e6, false);
                u.run(2);
                u.row(list, 0);
                CHECK(u.until([&] { return u.get("browse.row") == 1 && picks() == 0; }), "a press on the first row chose row %g, %d picked", u.get("browse.row"), picks());
                const std::string first = cellOf(1, 3);
                pickRow(2, false, true);   // Ctrl: the third row, with the first
                CHECK(u.until([&] { return picks() == 2 && u.data("live.info.name") == "2 patches" && u.get("info.kind") == 3; }) && u.get("browse.row") == 1,
                      "Ctrl on the third row: %d picked, the column \"%s\", row %g chosen", picks(), u.data("live.info.name").c_str(), u.get("browse.row"));
                CHECK(u.data("browse.picked") == "1\n3\n", "the picks are \"%s\"", u.data("browse.picked").c_str());
                pickRow(5, true, false);   // Shift: the third to the sixth, the first let go
                CHECK(u.until([&] { return u.data("browse.picked") == "3\n4\n5\n6\n" && u.data("live.info.name") == "4 patches"; }) && u.get("browse.row") == 1 &&
                          u.data("live.info.picks").find(cellOf(4, 3)) != std::string::npos && u.shows("browse_info/add_tag") && !u.shows("browse_info/similar"),
                      "Shift on the sixth row picked \"%s\", the column \"%s\", row %g chosen", u.data("browse.picked").c_str(), u.data("live.info.name").c_str(),
                      u.get("browse.row"));
                u.settle();
                u.shot("library_picked");
                u.row(list, 3, true);   // a right-click on one of them: the menu is for the four
                CHECK(!u.gui.menuLabels().empty() && u.gui.menuLabels()[0] == "4 patches", "the menu on a pick is headed \"%s\"",
                      u.gui.menuLabels().empty() ? "" : u.gui.menuLabels()[0].c_str());
                u.choose("Star");
                CHECK(u.until([&] { return cellOf(3, 1) == "1" && cellOf(4, 1) == "1" && cellOf(5, 1) == "1" && cellOf(6, 1) == "1"; }) && cellOf(1, 1) == "0" && picks() == 4,
                      "Star on the four starred %s%s%s%s, the first %s, %d picked", cellOf(3, 1).c_str(), cellOf(4, 1).c_str(), cellOf(5, 1).c_str(), cellOf(6, 1).c_str(),
                      cellOf(1, 1).c_str(), picks());
                u.click("browse_info/mark_4");   // the column's Green, on the four
                CHECK(u.until([&] { return cellOf(3, 2) == "4" && cellOf(6, 2) == "4" && u.get("info.mark") == 4; }) && cellOf(1, 2) == "0",
                      "the column's Green left the picks' colours %s and %s", cellOf(3, 2).c_str(), cellOf(6, 2).c_str());
                u.click("browse_info/add_tag");   // Add Tag..., on the four
                CHECK(u.until([&] { return u.gui.modal() == "dialog_add_tag" && u.data("live.tag.what") == "4 patches"; }), "Add Tag... opened \"%s\" for \"%s\"",
                      u.gui.modal().c_str(), u.data("live.tag.what").c_str());
                u.settle();
                u.shot("library_add_tag");
                u.type("Keepers");
                CHECK(u.until([&] { return u.gui.modal().empty() && u.data("live.message") == "Tagged 4 patches \"Keepers\""; }), "Add Tag said \"%s\"",
                      u.data("live.message").c_str());
                // Esc lets them go, the list keeping the keyboard; the fourth chosen holds the tag
                CHECK(u.gui.keyDown(KeyEscape, false, false) && u.until([&] { return picks() == 0 && u.get("info.kind") != 3; }) && u.gui.wantsKeys(),
                      "Escape left %d picked, the column on kind %g", picks(), u.get("info.kind"));
                u.row(list, 3);
                CHECK(u.until([&] { return u.get("browse.row") == 4 && u.data("live.info.tags").find("Keepers") != std::string::npos; }), "the fourth row's tags are \"%s\"",
                      u.data("live.info.tags").c_str());
                // Shift+Down picks from the chosen row on, choosing none; Ctrl+A picks them all
                u.gui.keyDown(KeyDown, true, false);
                u.gui.keyDown(KeyDown, true, false);
                CHECK(u.until([&] { return u.data("browse.picked") == "4\n5\n6\n"; }) && u.get("browse.row") == 4, "Shift+Down twice picked \"%s\", row %g chosen",
                      u.data("browse.picked").c_str(), u.get("browse.row"));
                CHECK(u.gui.keyDown(KeySelectAll, false, true) && u.until([&] { return picks() == 384 && u.data("live.info.name") == "384 patches"; }),
                      "Ctrl+A picked %d, the column \"%s\"", picks(), u.data("live.info.name").c_str());
                u.gui.keyDown(KeyEscape, false, false);
                CHECK(u.until([&] { return picks() == 0; }), "Escape after Ctrl+A left %d picked", picks());
                // the four again, their star and colour taken off through the row menu and the column
                u.row(list, 2);
                pickRow(5, true, false);
                CHECK(u.until([&] { return picks() == 4; }), "the four again: %d picked", picks());
                u.row(list, 4, true);
                u.choose("Star");   // all four have it: it goes from them all
                CHECK(u.until([&] { return cellOf(3, 1) == "0" && cellOf(4, 1) == "0" && cellOf(5, 1) == "0" && cellOf(6, 1) == "0"; }),
                      "Star again on the four left %s%s%s%s", cellOf(3, 1).c_str(), cellOf(4, 1).c_str(), cellOf(5, 1).c_str(), cellOf(6, 1).c_str());
                u.click("browse_info/mark_0");
                CHECK(u.until([&] { return cellOf(3, 2) == "0" && cellOf(6, 2) == "0"; }), "No Colour on the four left %s and %s", cellOf(3, 2).c_str(),
                      cellOf(6, 2).c_str());
                // a plain press lets them go and chooses the row
                u.row(list, 0);
                CHECK(u.until([&] { return picks() == 0 && u.get("browse.row") == 1 && u.data("live.info.name") == first; }), "a plain press left %d picked, row %g",
                      picks(), u.get("browse.row"));
                // in the grid: Ctrl on a cell picks it with the chosen one
                u.click(L + "view_grid");
                Rect G;
                if (u.until([&] { return u.get("browse.view") == 1; }) && u.rect(L + "programs_grid", G)) {
                    u.gui.wheel(G.x + 200, G.y + 100, 1e6, false);
                    u.run(2);
                    u.clickWith(G.x + 2 * 153 + 60, G.y + 10, false, true);   // the third cell
                    u.clickWith(G.x + 60, G.y + 47 + 10, false, true);         // the sixth
                    CHECK(u.until([&] { return u.data("browse.picked") == "1\n3\n6\n"; }) && u.get("browse.row") == 1, "Ctrl in the grid picked \"%s\"",
                          u.data("browse.picked").c_str());
                    u.settle();
                    u.shot("library_grid_picked");
                    u.gui.keyDown(KeyEscape, false, false);
                    CHECK(u.until([&] { return picks() == 0; }), "Escape in the grid left %d picked", picks());
                }
                u.click(L + "view_list");
                CHECK(u.until([&] { return u.get("browse.view") == 0; }), "back to the list");

                // Dragging patches: a press on a row and 4 px of movement drag it, or the picks when it is one of them; dropped
                // on a colour of the Filters column it marks them, on a tag of the user's it tags them, on New Tag... it asks
                // for a name first, on the right column's Star it stars them. A press on a pick let go where it was chooses that
                // row; Escape in a drag drops nothing.
                Rect F;
                u.rect(L + "filters", F);
                const auto [fpitch, fhigh] = u.rowsOf(L + "filters");
                auto rowY = [&](int n) { return P.y + n * pitch + high / 2; };   // the list's row n, from 0
                auto filterY = [&](const std::string& id) { return F.y + (u.lineOf("live.browse.filters", id) - 1) * fpitch + fhigh / 2; };
                std::string ghost;   // the last drag's ghost, as it was at the drop
                auto dragTo = [&](int x0, int y0, int x1, int y1, bool shift, const char* shot) {
                    u.gui.mouseMove(x0, y0, false);
                    u.gui.mouseDown(x0, y0, false, false, false);   // Shift comes after the press, which would pick with it
                    for (int k = 1; k <= 8; ++k) u.gui.mouseMove(x0 + (x1 - x0) * k / 8, y0 + (y1 - y0) * k / 8, shift);
                    ghost = u.gui.rowDragText();
                    if (shot) {
                        u.settle();
                        u.shot(shot);
                    }
                    u.gui.mouseUp(x1, y1, shift);
                    u.run(2);
                };
                u.gui.wheel(P.x + 200, P.y + 100, 1e6, false);
                u.run(2);
                u.row(list, 0);
                u.row(list, 2);
                pickRow(3, true, false);   // the third and the fourth
                CHECK(u.until([&] { return u.data("browse.picked") == "3\n4\n" && u.lineOf("live.browse.filters", "t:") > 0; }), "picked \"%s\", the Tags' New Tag... at %d",
                      u.data("browse.picked").c_str(), u.lineOf("live.browse.filters", "t:"));
                dragTo(P.x + 60, rowY(2), F.x + 60, filterY("s:5"), false, "library_drag");   // onto Green
                CHECK(u.until([&] { return cellOf(3, 2) == "4" && cellOf(4, 2) == "4" && u.data("live.message") == "Marked 2 patches Green"; }) &&
                          u.data("browse.picked") == "3\n4\n" && u.get("browse.row") == 3,
                      "the drop on Green left colours %s %s (\"%s\"), picked \"%s\", row %g", cellOf(3, 2).c_str(), cellOf(4, 2).c_str(),
                      u.data("live.message").c_str(), u.data("browse.picked").c_str(), u.get("browse.row"));
                dragTo(P.x + 60, rowY(3), F.x + 60, filterY("t:"), false, nullptr);   // onto New Tag...: its dialog, then a name
                CHECK(u.until([&] { return u.gui.modal() == "dialog_add_tag" && u.data("live.tag.what") == "2 patches"; }), "the drop on New Tag... opened \"%s\" for \"%s\"",
                      u.gui.modal().c_str(), u.data("live.tag.what").c_str());
                u.type("Pads");
                CHECK(u.until([&] { return u.data("live.message") == "Tagged 2 patches \"Pads\"" && u.lineOf("live.browse.filters", "t:Pads") > 0; }),
                      "New Tag... said \"%s\", the Tags list Pads at %d", u.data("live.message").c_str(), u.lineOf("live.browse.filters", "t:Pads"));
                CHECK(u.until([&] { return u.data("live.browse.filters").find("t:Pads\t3\t\tPads\t2\t") != std::string::npos; }), "the Tags count Pads as %s",
                      u.data("live.browse.filters").substr(u.data("live.browse.filters").find("t:Pads"), 30).c_str());
                u.settle();
                u.shot("library_tags");
                u.filter("t:Pads");   // the tag as a filter: its two patches
                CHECK(u.until([&] { return u.lines("live.browse.rows") == 2; }), "the Pads filter lists %d", u.lines("live.browse.rows"));
                u.filter("t:Pads");
                CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the Pads filter off lists %d", u.lines("live.browse.rows"));
                // the row menu on a pick offers to remove the picks' tags
                u.until([&] { return u.data("browse.picked") == "3\n4\n"; });
                u.row(list, 2, true);
                const auto labels = u.gui.menuLabels();
                CHECK(std::count(labels.begin(), labels.end(), "Remove \"Pads\"") == 1 && std::count(labels.begin(), labels.end(), "Remove \"Keepers\"") == 1 &&
                          labels[0] == "2 patches",
                      "the menu on the picks offers no Remove for Pads and Keepers (%zu items)", labels.size());
                u.choose("Remove \"Pads\"");
                CHECK(u.until([&] { return u.lineOf("live.browse.filters", "t:Pads") == 0; }), "Remove \"Pads\" left the tag listed");
                u.click("browse_info/mark_0");   // the picks' colour off again
                CHECK(u.until([&] { return cellOf(3, 2) == "0" && cellOf(4, 2) == "0"; }), "No Colour left %s %s", cellOf(3, 2).c_str(), cellOf(4, 2).c_str());
                // a press on a pick, let go: that row chosen, the picks gone
                u.row(list, 3);
                CHECK(u.until([&] { return u.get("browse.row") == 4 && u.lines("browse.picked") == 0; }), "a press on a pick chose row %g, %d picked", u.get("browse.row"),
                      u.lines("browse.picked"));
                // one row, unpicked, onto the column's Star: chosen by the press, starred by the drop
                const std::string eighth = cellOf(8, 3);
                Rect S;
                u.rect("browse_info/star", S);
                dragTo(P.x + 60, rowY(7), S.x + S.w / 2, S.y + S.h / 2, false, nullptr);
                CHECK(u.until([&] { return cellOf(8, 1) == "1" && u.data("live.message") == "Starred \"" + eighth + "\""; }) && u.get("browse.row") == 8,
                      "the drop on the column's Star left the star \"%s\" (\"%s\"), row %g", cellOf(8, 1).c_str(), u.data("live.message").c_str(), u.get("browse.row"));
                u.click("browse_info/star");   // and off
                CHECK(u.until([&] { return cellOf(8, 1) == "0"; }), "the column's Star left row 8 starred");
                // onto a Category row: a category is the patch's own data, so the factory's, read only, keep theirs and the
                // status line says why (a colour, the user's, goes on any patch)
                auto countOf = [&](const std::string& id) {   // the Filters column's count on the row of that id
                    const std::string d = u.data("live.browse.filters");
                    const size_t at = d.find(id + "\t") == 0 ? 0 : d.find("\n" + id + "\t");
                    if (at == std::string::npos) return -1;
                    std::string line = d.substr(at + (at ? 1 : 0));
                    line = line.substr(0, line.find('\n'));
                    for (int k = 0; k < 4; ++k) line = line.substr(std::min(line.find('\t'), line.size() - 1) + 1);
                    return std::atoi(line.c_str());
                };
                u.filter("h:0");   // the Marks folded, so that Guitar is in view
                CHECK(u.until([&] { return u.get("browse.fold") == 1 && u.lineOf("live.browse.filters", "c:6") > 0; }), "the Marks did not fold for Guitar");
                const std::string ninth = cellOf(9, 4);
                dragTo(P.x + 60, rowY(8), F.x + 60, filterY("c:6"), false, nullptr);
                CHECK(ghost == cellOf(9, 3) + "\nCategory Guitar", "the drag onto Guitar showed \"%s\"", ghost.c_str());
                CHECK(u.until([&] { return u.data("live.message") == "Yamaha FS1R's presets are read only: copy them to a bank of yours first"; }) && cellOf(9, 4) == ninth,
                      "the drop of a factory preset on Guitar said \"%s\", its category %s", u.data("live.message").c_str(), cellOf(9, 4).c_str());
                u.filter("h:0");
                CHECK(u.until([&] { return u.get("browse.fold") == 0; }), "the Marks did not open again");
                // Escape in a drag: nothing dropped
                u.gui.mouseMove(P.x + 60, rowY(8), false);
                u.gui.mouseDown(P.x + 60, rowY(8), false, false, false);
                for (int k = 1; k <= 8; ++k) u.gui.mouseMove(P.x + 60 - k * (P.x - F.x) / 8, rowY(8) + k * (filterY("s:1") - rowY(8)) / 8, false);
                CHECK(u.gui.keyDown(KeyEscape, false, false), "Escape in a drag was left to the host");
                u.gui.mouseUp(F.x + 60, filterY("s:1"), false);
                u.settle();
                CHECK(cellOf(9, 1) == "0", "a drag let go with Escape starred row 9");

                // Dragging patches onto a bank: a plain drop copies them in, Shift moves them, and a performance of the factory's,
                // read only, is copied even with Shift; the factory's own bank refuses, the ghost saying why. A patch file of a
                // folder goes whole (moved, it leaves its folder), anything else as sysex, a new file of the bank.
                {
                    const fs::path one = tmp / "Library" / "Drop One", two = tmp / "Library" / "Drop Two";
                    auto synps = [&](const fs::path& d) {
                        int n = 0;
                        for (auto& e : fs::directory_iterator(d, ec)) n += e.path().extension() == ".synp";
                        return n;
                    };
                    fs::path zap;
                    for (auto& e : fs::directory_iterator(tmp / "Library" / "Deleted" / "Renamed Bank", ec))
                        if (e.path().extension() == ".synp") zap = e.path();
                    fs::create_directories(one, ec);
                    fs::create_directories(two, ec);
                    fs::copy_file(zap, one / "Zap Edit.synp", ec);
                    {   // Drop Two's own, the same patch as another (a uid of its own)
                        std::ifstream in(zap, std::ios::binary);
                        const std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                        synp::Patch p;
                        std::string err;
                        CHECK(synp::read(bytes, p, err), "Zap Edit.synp does not read: %s", err.c_str());
                        p.meta.set("uid", synp::json::Value::string(synp::newUid()));
                        const std::vector<uint8_t> out = synp::write(p);
                        std::ofstream(two / "Seed.synp", std::ios::binary).write((const char*)out.data(), (std::streamsize)out.size());
                    }
                    CHECK(u.until([&] { return u.lineOf("bank.list", "Drop One") > 0 && u.lineOf("bank.list", "Drop Two") > 0; }, 8000), "the two folders are no banks");
                    Rect B;
                    u.rect(L + "banks", B);
                    const auto [bpitch, bhigh] = u.rowsOf(L + "banks");
                    auto bankY = [&](const std::string& name) { return B.y + u.lineOf("bank.list", name) * bpitch + bhigh / 2; };   // under the factory's row
                    u.row(L + "banks", 0);
                    CHECK(u.until([&] { return u.get("browse.bank") == 0 && u.lines("live.browse.rows") == 384; }), "the factory's bank: %d rows", u.lines("live.browse.rows"));
                    u.gui.wheel(P.x + 200, P.y + 100, 1e6, false);
                    u.run(2);
                    const std::string third = cellOf(3, 3), fourth = cellOf(4, 3);
                    const std::string dropped = u.data("live.bank.drop");
                    dragTo(P.x + 60, rowY(2), B.x + 60, B.y + bhigh / 2, false, "library_drop_refused");   // onto the factory's bank: refused
                    u.settle();
                    CHECK(u.data("live.bank.drop") == dropped && synps(one) == 1, "the factory's bank took a drop: \"%s\"", u.data("live.bank.drop").c_str());
                    dragTo(P.x + 60, rowY(2), B.x + 60, bankY("Drop One"), false, nullptr);   // the third performance copied in
                    CHECK(u.until([&] { return u.data("live.message") == "Copied \"" + third + "\" to Drop One" && synps(one) == 2; }, 8000),
                          "the drop on Drop One said \"%s\", %d files", u.data("live.message").c_str(), synps(one));
                    dragTo(P.x + 60, rowY(3), B.x + 60, bankY("Drop One"), true, "library_drag_copy");   // Shift on the factory's: still a copy, and says so
                    CHECK(ghost == fourth + "\nCopy to Drop One", "Shift on the factory's: the ghost said \"%s\"", ghost.c_str());
                    CHECK(u.until([&] { return u.data("live.message") == "Copied \"" + fourth + "\" to Drop One" && synps(one) == 3; }, 8000),
                          "Shift on the factory's said \"%s\", %d files", u.data("live.message").c_str(), synps(one));
                    // Drop One's own patch file (Zap Edit.synp), moved whole with Shift
                    u.row(L + "banks", u.lineOf("bank.list", "Drop One"));
                    CHECK(u.until([&] { return u.lines("live.browse.rows") == 3; }, 8000), "Drop One lists %d", u.lines("live.browse.rows"));
                    int at = 0;
                    for (int n = 1; n <= 3; ++n)
                        if (cellOf(n, 3) != third && cellOf(n, 3) != fourth) at = n;
                    CHECK(at > 0, "Drop One holds no patch of its own");
                    const std::string own = cellOf(at, 3);
                    dragTo(P.x + 60, rowY(at - 1), B.x + 60, bankY("Drop Two"), true, "library_drag_move");
                    CHECK(ghost == own + "\nMove to Drop Two", "Shift on Drop One's own: the ghost said \"%s\"", ghost.c_str());
                    CHECK(u.until([&] { return u.data("live.message") == "Moved \"" + own + "\" to Drop Two" && synps(one) == 2 && synps(two) == 2; }, 8000),
                          "the move said \"%s\", %d and %d files", u.data("live.message").c_str(), synps(one), synps(two));
                    auto bytesOf = [&](const fs::path& f) {
                        std::ifstream in(f, std::ios::binary);
                        return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    };
                    auto namesIn = [&](const fs::path& d) {
                        std::string s;
                        for (auto& e : fs::directory_iterator(d, ec)) s += (s.empty() ? "" : ", ") + e.path().filename().u8string();
                        return s;
                    };
                    CHECK(!bytesOf(zap).empty() && bytesOf(two / "Zap Edit.synp") == bytesOf(zap), "Zap Edit.synp did not go whole to Drop Two (%zu bytes there, %zu before; it holds %s, Drop One %s)",
                          bytesOf(two / "Zap Edit.synp").size(), bytesOf(zap).size(), namesIn(two).c_str(), namesIn(one).c_str());
                    // two picked, copied to Drop Two
                    CHECK(u.until([&] { return u.lines("live.browse.rows") == 2; }, 8000), "Drop One lists %d after the move", u.lines("live.browse.rows"));
                    u.row(list, 0);
                    pickRow(1, false, true);
                    CHECK(u.until([&] { return u.lines("browse.picked") == 2; }), "%d picked in Drop One", u.lines("browse.picked"));
                    dragTo(P.x + 60, rowY(1), B.x + 60, bankY("Drop Two"), false, nullptr);
                    CHECK(u.until([&] { return u.data("live.message") == "Copied 2 patches to Drop Two" && synps(two) == 4 && synps(one) == 2; }, 8000),
                          "the picks' copy said \"%s\", %d and %d files", u.data("live.message").c_str(), synps(one), synps(two));
                    // the two, starred and green, dropped on Category > Guitar: each patch file's own category written, its
                    // star and colour kept (a patch file keeps its key), and Guitar counts them
                    if (cellOf(1, 1) != "1" || cellOf(2, 1) != "1") {   // Star on picks that all have it takes it from them
                        u.row(list, 0, true);
                        u.choose("Star");
                        // the worker takes the menu's choice on its tick (33 ms): a swatch pressed in the same tick would take its place
                        CHECK(u.until([&] { return cellOf(1, 1) == "1" && cellOf(2, 1) == "1"; }), "Star on Drop One's two starred %s %s", cellOf(1, 1).c_str(),
                              cellOf(2, 1).c_str());
                    }
                    u.click("browse_info/mark_4");
                    CHECK(u.until([&] { return cellOf(1, 1) == "1" && cellOf(2, 1) == "1" && cellOf(1, 2) == "4" && cellOf(2, 2) == "4"; }),
                          "Drop One's two are starred %s %s, coloured %s %s", cellOf(1, 1).c_str(), cellOf(2, 1).c_str(), cellOf(1, 2).c_str(), cellOf(2, 2).c_str());
                    u.filter("h:0");
                    CHECK(u.until([&] { return u.get("browse.fold") == 1 && u.lineOf("live.browse.filters", "c:6") > 0; }), "the Marks did not fold for Guitar");
                    const int guitars = countOf("c:6");
                    CHECK(cellOf(1, 4) != "Guitar" && cellOf(2, 4) != "Guitar", "Drop One's two are Guitar already");
                    dragTo(P.x + 60, rowY(0), F.x + 60, filterY("c:6"), false, "library_drop_category");
                    CHECK(u.until([&] { return u.data("live.message") == "2 patches are now Guitar" && cellOf(1, 4) == "Guitar" && cellOf(2, 4) == "Guitar"; }, 8000),
                          "the drop on Guitar said \"%s\", the two are %s and %s", u.data("live.message").c_str(), cellOf(1, 4).c_str(), cellOf(2, 4).c_str());
                    CHECK(u.until([&] { return countOf("c:6") == guitars + 2; }, 10000), "Guitar counts %d, %d before", countOf("c:6"), guitars);
                    CHECK(cellOf(1, 1) == "1" && cellOf(2, 1) == "1" && cellOf(1, 2) == "4" && cellOf(2, 2) == "4", "the drop on Guitar left stars %s %s, colours %s %s",
                          cellOf(1, 1).c_str(), cellOf(2, 1).c_str(), cellOf(1, 2).c_str(), cellOf(2, 2).c_str());
                    u.filter("h:0");
                    u.gui.keyDown(KeyEscape, false, false);
                    fs::remove_all(one, ec);
                    fs::remove_all(two, ec);
                    CHECK(u.until([&] { return u.lineOf("bank.list", "Drop One") == 0 && u.lineOf("bank.list", "Drop Two") == 0; }, 8000), "the two banks stayed");
                    u.row(L + "banks", 0);
                    CHECK(u.until([&] { return u.get("browse.bank") == 0 && u.lines("live.browse.rows") == 384; }), "back on the factory's bank: %d rows",
                          u.lines("live.browse.rows"));
                }
            }

            // Colours named: from a patch's menu, a name of the user's own for yellow is the Filters column's and the menus'
            // and library-state.json's; emptied from the Filters column's menu, yellow is Yellow again
            auto filterLabel = [&](const std::string& id) {   // the Filters column's label of the row of that id
                const std::string d = u.data("live.browse.filters");
                for (size_t p = 0; p < d.size();) {
                    const size_t e = std::min(d.find('\n', p), d.size());
                    const std::string line = d.substr(p, e - p);
                    if (line.rfind(id + "\t", 0) == 0) {
                        size_t f = 0;
                        for (int k = 0; k < 3 && f != std::string::npos; ++k) f = line.find('\t', f) + 1;
                        return line.substr(f, line.find('\t', f) - f);
                    }
                    p = e + 1;
                }
                return std::string();
            };
            u.row(list, 2, true);
            u.choose("Name Colours...");
            CHECK(u.until([&] { return u.gui.modal() == "dialog_mark_names" && u.data("mark.new_name.3") == "Yellow"; }), "Name Colours opened \"%s\" with \"%s\"",
                  u.gui.modal().c_str(), u.data("mark.new_name.3").c_str());
            u.settle();
            CHECK(u.gui.focusPath() == M + "name_1", "Name Colours opened with the focus on \"%s\"", u.gui.focusPath().c_str());
            u.click(M + "name_3");
            u.type("  Leads ");   // Enter saves, as the dialog's default button
            CHECK(u.until([&] { return u.gui.modal().empty(); }), "Enter left Name Colours open");
            CHECK(u.until([&] { return u.data("live.mark.name.3") == "Leads" && filterLabel("s:4") == "Leads"; }), "yellow's name is \"%s\", its filter \"%s\"",
                  u.data("live.mark.name.3").c_str(), filterLabel("s:4").c_str());
            {
                std::ifstream in(tmp / "library-state.json", std::ios::binary);
                const std::string kept((std::istreambuf_iterator<char>(in)), {});
                CHECK(kept.find("\"markNames\"") != std::string::npos && kept.find("\"Leads\"") != std::string::npos, "library-state.json does not keep the name");
            }
            u.row(L + "filters", u.lineOf("live.browse.filters", "s:4") - 1, true);
            u.choose("Name Colours...");
            CHECK(u.until([&] { return u.gui.modal() == "dialog_mark_names" && u.data("mark.new_name.3") == "Leads"; }), "Name Colours from the Filters opened with \"%s\"",
                  u.data("mark.new_name.3").c_str());
            u.st->setData("mark.new_name.3", "");
            u.click(M + "save");
            CHECK(u.until([&] { return u.data("live.mark.name.3").empty() && filterLabel("s:4") == "Yellow"; }), "an empty name left yellow \"%s\", its filter \"%s\"",
                  u.data("live.mark.name.3").c_str(), filterLabel("s:4").c_str());

            u.click("tab_parts");
            CHECK(u.shows("opcol") && !u.shows("browse_info"), "the Parts page shows the bank and patch, not the operator column");
            u.click("tab_browser");
        }

        // An .fs1, as other editors save a performance (its bulk and its four voices'), dropped on the window
        // imports as a bank of its own and plays; one put in the library folder is a bank too. Several dropped
        // at once share a bank, each performance with its own voices, though a loose voice came between them.
        {
            const fs::path unit = tmp / "unit.syx", fs1 = tmp / "Dropped.fs1", second = tmp / "Second.fs1", loose = tmp / "Loose.syx", wav = tmp / "Dropped.wav";
            u.st->setData("sysex.export", unit.u8string());
            CHECK(u.until([&] { return fs::exists(unit) && fs::file_size(unit) > 0; }), "Export SysEx wrote nothing");
            u.settle();
            std::ifstream in(unit, std::ios::binary);
            const std::vector<uint8_t> dump((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            auto named = [](std::vector<uint8_t> m, const std::string& name) {   // a bulk's name, its checksum redone
                std::copy(name.begin(), name.end(), m.begin() + 9);
                int sum = 0;
                for (size_t k = 4; k + 2 < m.size(); ++k) sum += m[k];
                m[m.size() - 2] = (uint8_t)(-sum & 0x7F);
                return m;
            };
            // The dump's performance and part voices, the performance and part 1's voice renamed so that what loads shows; names padded to their length (12, 10).
            int bulks = 0;
            auto fs1Of = [&](const std::string& perf, const std::string& voice, std::vector<uint8_t>* first = nullptr) {
                std::vector<uint8_t> out;
                bulks = 0;
                for (size_t i = 0; i < dump.size();) {
                    const size_t j = std::find(dump.begin() + (long)i, dump.end(), (uint8_t)0xF7) - dump.begin();
                    if (j >= dump.size()) break;
                    const uint8_t ah = j - i > 9 ? dump[i + 6] : 0;
                    if (dump[i + 3] == 0x5E && (ah == 0x10 || (ah >= 0x40 && ah <= 0x43))) {
                        std::vector<uint8_t> m(dump.begin() + (long)i, dump.begin() + (long)j + 1);
                        if (ah == 0x10) m = named(m, perf);
                        if (ah == 0x40) m = named(m, voice);
                        if (ah == 0x40 && first) *first = m;
                        out.insert(out.end(), m.begin(), m.end());
                        ++bulks;
                    }
                    i = j + 1;
                }
                return out;
            };
            auto put = [](const fs::path& f, const std::vector<uint8_t>& b) { std::ofstream(f, std::ios::binary).write((const char*)b.data(), (std::streamsize)b.size()); };
            std::vector<uint8_t> looseVoice;
            put(fs1, fs1Of("Dropped Perf", "DROPVOX   "));
            CHECK(bulks == 5, "the unit's dump has %d performance and part voice bulks, not 5", bulks);
            put(second, fs1Of("Second Perf ", "SECONDVOX "));
            fs1Of("Unused Perf ", "LOOSEVOX  ", &looseVoice);
            put(loose, looseVoice);   // one voice for part 1, after no performance of its own
            CHECK(u.gui.dropAccepts(fs1.u8string()) && u.gui.dropAccepts((tmp / "X.SYX").u8string()) && u.gui.dropAccepts((tmp / "No Extension").u8string()) &&
                  u.gui.dropAccepts(tmp.u8string()), "the window refuses a file or a folder");
            put(wav, {'R', 'I', 'F', 'F'});   // a file the window takes and nothing can be read in: named, with the reason
            CHECK(u.gui.drop({wav.u8string()}), "the window refused the .wav");
            CHECK(u.until([&] { return u.data("live.message") == "Nothing FSVR can read in Dropped.wav: not a patch file FSVR knows"; }),
                  "the dropped .wav said \"%s\"", u.data("live.message").c_str());
            u.st->setData("live.browse.filter", "zz");   // the bank the import opens shows its rows, not the last bank's filter
            CHECK(u.gui.drop({fs1.u8string()}), "the window refused the .fs1");
            CHECK(u.until([&] { return u.lineOf("bank.list", "Dropped") > 0 && u.data("perf.name") == "Dropped Perf"; }),
                  "the dropped .fs1 did not import and play (\"%s\")", u.data("perf.name").c_str());
            CHECK(u.data("live.browse.filter").empty(), "the dropped .fs1's bank opened with \"%s\" in the filter", u.data("live.browse.filter").c_str());
            fs::copy_file(fs1, tmp / "Library" / "Copied.fs1", ec);
            CHECK(u.until([&] { return u.lineOf("bank.list", "Copied") > 0; }), "an .fs1 in the library folder is not a bank");

            const std::string shared = tmp.filename().u8string();   // the folder the files came from
            CHECK(u.gui.drop({fs1.u8string(), loose.u8string(), second.u8string()}), "the window refused three files");
            CHECK(u.until([&] { return u.lineOf("bank.list", shared) > 0 && u.get("browse.bank") == u.lineOf("bank.list", shared); }),
                  "the three files made no bank \"%s\" (%s)", shared.c_str(), u.data("live.message").c_str());
            // Each performance's file holds its own four voices, nine with the loose one; those the two hold alike are listed once.
            CHECK(u.until([&] { return u.lines("browse.perf.list") == 2 && u.lines("browse.voice.list") == 5; }), "the shared bank has %d performances and %d voices, not 2 and 5",
                  u.lines("browse.perf.list"), u.lines("browse.voice.list"));
            const char* const perfs[2] = {"Dropped Perf", "Second Perf"}, *const voices[2] = {"DROPVOX", "SECONDVOX"};
            for (int k = 0; k < 2; ++k) {
                u.set("browse.perf", 0);
                u.run(2);
                u.set("browse.perf", k + 1);
                CHECK(u.until([&] { return u.data("perf.name") == perfs[k] && u.data("part.voice.p1") == voices[k]; }),
                      "%s plays \"%s\" on part 1, not its own %s (performance \"%s\")", perfs[k], u.data("part.voice.p1").c_str(), voices[k], u.data("perf.name").c_str());
            }
        }

        // ---- the focus in a list and in a dialog: the arrows, Home, End and the Page keys move the selection as a
        // click does, Tab goes through a dialog's fields and stays in it, and the list has the keyboard again after
        {
            auto key = [&](Key k, bool shift = false) {
                const bool used = u.gui.keyDown(k, shift, false);
                u.run(2);
                return used;
            };
            auto focus = [&] { return u.gui.focusPath(); };
            const std::string L = "pages/library/", list = L + "programs", grid = L + "programs_grid", M = kModal;
            auto litRows = [&] {   // how many of the list's rows are drawn lit, wherever it is scrolled to
                Rect r;
                if (!u.gui.widgetRect(list, r)) return -1;
                const auto& px = u.gui.pixels();
                int n = 0;
                bool was = false;
                for (int y = r.y + 3; y < r.y + r.h - 3; ++y) {   // inside the focus ring
                    const bool on = (px[(size_t)y * u.gui.width() + r.x + r.w - 20] & 0xffffff) == 0x82ca9c;
                    n += on && !was;
                    was = on;
                }
                return n;
            };
            // The name in the row at a place among the rows found (live.browse.rows: n, star, mark, name, category, bank, code).
            auto nameAt = [&](int place) {
                const std::string d = u.data("live.browse.rows");
                size_t p = 0;
                for (int k = 0; k < place && p < d.size(); ++k) p = std::min(d.find('\n', p), d.size()) + 1;
                if (p >= d.size()) return std::string();
                const std::string line = d.substr(p, d.find('\n', p) - p);
                size_t c = 0;
                for (int k = 0; k < 3 && c != std::string::npos; ++k) c = line.find('\t', c) == std::string::npos ? std::string::npos : line.find('\t', c) + 1;
                return c == std::string::npos ? std::string() : line.substr(c, line.find('\t', c) - c);
            };
            auto loads = [&](const std::string& name) { return u.until([&] { return u.data("perf.name") == name; }); };
            // The key, then the row it should reach: that row chosen (browse.row counts from 1) and its patch loaded,
            // one row lit in the list (the grid's cells are not counted).
            auto reaches = [&](Key k, int place, bool inList = true) {
                const bool used = key(k);
                const std::string name = nameAt(place);
                return used && !name.empty() && u.until([&] { return u.get("browse.row") == place + 1 && u.data("perf.name") == name; }) &&
                       (!inList || litRows() == 1);
            };
            u.click("tab_browser");
            u.click(L + "tab_perf");
            u.set("browse.view", 0);
            u.row(L + "banks", 0);
            u.settle();
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the factory bank lists %d performances", u.lines("live.browse.rows"));
            Rect lr;
            const int page = u.rect(list, lr) ? std::max(1, lr.h / u.rowsOf(list).first - 1) : 1;   // a list's Page key moves what it shows, less a row
            u.row(list, 1);
            loads(nameAt(1));
            u.row(list, 0);
            CHECK(focus() == list && loads(nameAt(0)) && u.lit(list, 0), "a press on the first row left the focus on \"%s\", \"%s\" loaded", focus().c_str(),
                  u.data("perf.name").c_str());
            u.shot("focus_list");
            CHECK(reaches(KeyDown, 1) && u.lit(list, 1) && !u.lit(list, 0), "Down left row %g, \"%s\" loaded", u.get("browse.row"), u.data("perf.name").c_str());
            CHECK(reaches(KeyUp, 0) && reaches(KeyUp, 0) && u.lit(list, 0), "Up, and Up at the top, left row %g", u.get("browse.row"));
            CHECK(reaches(KeyPageDown, page) && u.lit(list, page), "Page Down left row %g, not %d", u.get("browse.row"), page + 1);
            CHECK(reaches(KeyPageDown, 2 * page), "Page Down again left row %g, %d rows lit", u.get("browse.row"), litRows());
            CHECK(reaches(KeyPageUp, page), "Page Up left row %g, %d rows lit", u.get("browse.row"), litRows());
            CHECK(reaches(KeyEnd, 383) && reaches(KeyDown, 383), "End, and Down at the end, left row %g, %d rows lit", u.get("browse.row"), litRows());
            CHECK(reaches(KeyUp, 382), "Up from the last row left row %g, %d rows lit", u.get("browse.row"), litRows());
            CHECK(reaches(KeyHome, 0) && u.lit(list, 0), "Home left row %g, \"%s\" loaded", u.get("browse.row"), u.data("perf.name").c_str());
            CHECK(!key(KeyLeft) && !key(KeyRight) && !u.gui.keyDown(KeyNone, false, false), "a focused list took Left, Right or Space from the host");
            // with a search the keys move among the rows it found
            u.click(L + "search");
            u.typeKeys("zap", "live.browse.filter");
            CHECK(u.until([&] { return u.lines("live.browse.rows") >= 2 && u.lines("live.browse.rows") < 384; }, 3000), "\"zap\" found %d rows",
                  u.lines("live.browse.rows"));
            u.run(3);
            key(KeyEscape);   // ends the typing, the text kept
            u.row(list, 0);
            CHECK(focus() == list && reaches(KeyDown, 1) && u.lit(list, 1), "Down in the rows found left row %g", u.get("browse.row"));
            CHECK(reaches(KeyHome, 0) && u.lit(list, 0), "Home in the rows found left row %g", u.get("browse.row"));
            Rect fr;
            if (u.rect(L + "search", fr)) u.clickAt(fr.x + fr.w - fr.h / 2, fr.y + fr.h / 2);   // its cross
            key(KeyEscape);
            CHECK(u.until([&] { return u.lines("live.browse.rows") == 384; }), "the search's cross left %d rows", u.lines("live.browse.rows"));
            u.row(list, 0);
            loads(nameAt(0));

            // Shift+F10 opens the selected row's menu, the row given to it as a right-click gives it
            CHECK(reaches(KeyDown, 1) && key(KeyF10, true) && u.data("browse.context").rfind("1\t", 0) == 0 &&
                      u.data("browse.context").find("\t" + nameAt(1) + "\t") != std::string::npos,
                  "Shift+F10 on %s's row named \"%s\"", nameAt(1).c_str(), u.data("browse.context").c_str());
            CHECK(u.gui.menuLabels().size() > 2 && u.gui.menuLabels()[0] == nameAt(1), "Shift+F10 on %s's row opened no menu of its own", nameAt(1).c_str());
            {   // the menu names the keys that choose its items without it: Rename, Delete, and the attributes'
                std::vector<std::string> want(18, "");   // the name, Star to Similar, the colours, No Colour, Name Colours...
                for (const char* s : {"F2", "Delete", "", "Enter", "Ctrl+C", "Ctrl+V", "", ""}) want.push_back(s);   // and Analyse Again
                if (u.field("live.browse.rows", 2, 10) == "1") want.push_back("");   // and Analyse 1 New Sound, while it has no analysis
                std::string got;
                for (auto& s : u.gui.menuShortcuts()) got += "[" + s + "]";
                CHECK(u.gui.menuShortcuts() == want, "the row's menu names its keys as %s", got.c_str());
            }
            u.shot("focus_row_menu");
            key(KeyEscape);
            // and those keys choose them on the selected row, with no menu open
            CHECK(focus() == list && key(KeyF2) && u.until([&] { return u.gui.modal() == "dialog_rename"; }) && u.data("browse.context").rfind("1\t", 0) == 0,
                  "F2 on the second row opened \"%s\" for \"%s\"", u.gui.modal().c_str(), u.data("browse.context").c_str());
            key(KeyEscape);
            CHECK(u.gui.modal().empty() && focus() == list && key(KeyEnter) && u.until([&] { return u.gui.modal() == "dialog_attributes"; }),
                  "Enter on the row opened \"%s\", the focus on \"%s\"", u.gui.modal().c_str(), focus().c_str());
            key(KeyEscape);
            CHECK(key(KeyDelete) && u.until([&] { return u.gui.modal() == "dialog_delete"; }), "Delete on the row opened \"%s\"", u.gui.modal().c_str());
            key(KeyEscape);
            CHECK(key(KeyBackspace) && u.until([&] { return u.gui.modal() == "dialog_delete"; }), "Backspace on the row opened \"%s\"", u.gui.modal().c_str());
            key(KeyEscape);
            u.st->setData("live.message", "");
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'C') && u.until([&] { return u.data("live.message").rfind("Copied", 0) == 0; }),
                  "Ctrl+C on the row said \"%s\"", u.data("live.message").c_str());
            CHECK(u.gui.keyDown(KeyNone, false, true, false, 'V') && u.data("item.request") == "paste", "Ctrl+V on the row asked \"%s\"", u.data("item.request").c_str());
            u.settle();
            CHECK(!u.chord('X', false, false) && !u.gui.keyDown(KeyF7, false, false), "a focused row took X or F7, keys nothing binds");
            CHECK(focus() == list && reaches(KeyHome, 0), "the row's keys left the focus on \"%s\"", focus().c_str());

            // a dialog with nothing to focus: the list under it has the keyboard again when it closes
            u.row(list, 1, true);
            u.choose("Delete");
            CHECK(u.until([&] { return u.gui.modal() == "dialog_delete"; }) && focus().empty(), "the Delete dialog opened with the focus on \"%s\"", focus().c_str());
            CHECK(key(KeyTab) && focus().empty() && key(KeyDown) && u.get("browse.row") == 1, "a key reached the list behind a dialog");
            key(KeyEscape);
            CHECK(u.gui.modal().empty() && focus() == list && key(KeyDown) && loads(nameAt(1)), "after the dialog the focus is on \"%s\", \"%s\" loaded", focus().c_str(),
                  u.data("perf.name").c_str());
            key(KeyHome);
            loads(nameAt(0));

            // the grid: Left and Right move a cell, Up and Down a line of five
            u.set("browse.view", 1);
            u.run(3);
            Rect gr;
            if (u.rect(grid, gr)) {
                u.clickAt(gr.x + 75, gr.y + 22);   // the first cell
                CHECK(focus() == grid && loads(nameAt(0)), "a press on the grid's first cell left the focus on \"%s\"", focus().c_str());
                CHECK(reaches(KeyRight, 1, false) && reaches(KeyRight, 2, false) && reaches(KeyLeft, 1, false), "Right, Right and Left in the grid left row %g",
                      u.get("browse.row"));
                CHECK(reaches(KeyDown, 6, false) && reaches(KeyUp, 1, false), "Down and Up in the grid left row %g", u.get("browse.row"));
                CHECK(reaches(KeyHome, 0, false), "Home in the grid left row %g", u.get("browse.row"));
                key(KeyEscape);
            }
            u.set("browse.view", 0);
            u.run(3);
            u.row(list, 0);

            // the Save dialog opens with the name focused, and Tab stays inside; a field the focus reaches waits for
            // its first key, which replaces the text
            CHECK(u.openSave([&] { u.click("topbar/save_menu"); u.choose("Save As..."); }), "Save As did not open the Save modal");
            CHECK(focus() == M + "name" && !u.gui.typing(), "the Save dialog opened with the focus on \"%s\", not the name", focus().c_str());
            CHECK(key(KeyTab, true) && focus() == M + "banks" && !u.gui.typing(), "Shift+Tab from the name went to \"%s\"", focus().c_str());
            CHECK(key(KeyHome) && u.get("save.bank") == 0 && u.shows(M + "bank_name"), "Home in its bank list did not choose <New Bank>");
            u.shot("focus_dialog");
            CHECK(key(KeyTab) && focus() == M + "name" && !u.gui.typing(), "Tab went to \"%s\", typing %d", focus().c_str(), u.gui.typing());
            u.typeKeys("Tabbed");
            CHECK(key(KeyTab) && u.data("save.name") == "Tabbed" && focus() == M + "bank_name" && !u.gui.typing(), "Tab from the name left \"%s\", the focus on \"%s\"",
                  u.data("save.name").c_str(), focus().c_str());
            CHECK(key(KeyEnd) && u.gui.typing() && key(KeyBackspace) && key(KeyEscape) && u.data("save.bank_name") == "My Presets" && focus().empty(),
                  "End, Backspace and Escape on a waiting field left \"%s\", the focus on \"%s\"", u.data("save.bank_name").c_str(), focus().c_str());
            for (int k = 0; k < 3; ++k) key(KeyTab);   // the bank list, the name, the bank's name
            CHECK(focus() == M + "bank_name" && key(KeyTab) && focus() == M + "banks" && !u.gui.typing(), "Tab from the last field went to \"%s\"", focus().c_str());
            CHECK(key(KeyTab, true) && focus() == M + "bank_name" && !u.gui.typing(), "Shift+Tab from the first went to \"%s\"", focus().c_str());
            // Escape on a focused field closes the dialog, as Cancel does
            CHECK(key(KeyEscape) && u.gui.modal().empty() && focus() == list, "after Escape in the Save dialog the modal is \"%s\", the focus on \"%s\"",
                  u.gui.modal().c_str(), focus().c_str());
            key(KeyEscape);
            CHECK(focus().empty() && !u.gui.wantsKeys(), "Escape did not let go of the list");
        }

        // ---- every page's controls: each dial and fader drags, each dropdown opens a menu, each toggle flips
        int dials = 0, drops = 0, toggles = 0;
        for (auto& p : pages) {
            u.click(p.first);
            for (const auto& w : u.gui.probes()) {
                const Widget& x = *w.w;
                const bool here = w.path.rfind("pages/", 0) == 0 || w.path.rfind("topbar/", 0) == 0 || w.path.rfind("opcol/", 0) == 0;
                if (!here || w.path.find("hollow_modal") != std::string::npos) continue;
                const int cx = w.r.x + w.r.w / 2, cy = w.r.y + w.r.h / 2;
                if (x.kind == Kind::Dial && w.param >= 0 && x.midi < 0) {
                    const double before = u.st->get((size_t)w.param);
                    const int d = x.vertical ? (before >= u.st->def((size_t)w.param).max ? 50 : -50) : 0, h = x.vertical ? 0 : (before >= u.st->def((size_t)w.param).max ? -50 : 50);
                    u.drag(cx, cy, h, d);
                    CHECK(u.st->get((size_t)w.param) != before, "%s: dragging %s left it at %g", p.second, w.path.c_str(), before);
                    ++dials;
                } else if (x.kind == Kind::Dropdown && x.menuStyle != "native") {
                    u.clickAt(cx, cy);
                    CHECK(!u.gui.menuLabels().empty(), "%s: %s opened no menu", p.second, w.path.c_str());
                    u.gui.keyDown(KeyEscape, false, false);
                    ++drops;
                } else if (x.kind == Kind::Button && x.toggle && w.param >= 0 && x.action.type == Action::None && w.path.find("midi_learn") == std::string::npos &&
                           w.path.find("show_") == std::string::npos) {
                    const double before = u.st->get((size_t)w.param);
                    u.clickAt(cx, cy);
                    CHECK(u.st->get((size_t)w.param) != before, "%s: %s did not toggle", p.second, w.path.c_str());
                    u.clickAt(cx, cy);
                    ++toggles;
                }
                CHECK(u.gui.modal().empty(), "%s: %s opened the modal \"%s\"", p.second, w.path.c_str(), u.gui.modal().c_str());
                if (!u.gui.modal().empty()) u.gui.keyDown(KeyEscape, false, false);
            }
        }
        CHECK(dials > 100 && drops > 30 && toggles > 10, "the sweep found only %d dials, %d dropdowns, %d toggles", dials, drops, toggles);
        std::printf("check_gui: swept %d dials and faders, %d dropdowns and %d toggles on %zu pages\n", dials, drops, toggles, sizeof pages / sizeof pages[0]);
        u.proc.reset();
    }
    fs::remove_all(tmp, ec);
    if (!fails) std::printf("check_gui: the top bar, its menus and toggles, every page and the Operators tab's sub-tabs, the keyboard shortcuts and their tooltips, the focus and its keys, the Parts page's steppers, keyboard, velocity curve and radios, copy and paste, the Fseq speed, the browser's right-click menus and ratings, every dialog, the modal's veil, Escape and close X, the close prompt, the Options page and About all pass\n");
    return fails ? 1 : 0;
}
