// Plays a riff (synp/riff.h) into the engine once, for the browser's Play.
#pragma once
#include "synp/riff.h"
#include <algorithm>
#include <atomic>
#include <mutex>
#include <utility>
#include <vector>

namespace fsvr {

class RiffPlayer {
public:
    void play(synp::Riff riff) {
        std::lock_guard<std::mutex> g(m_);
        std::swap(riff_, riff);   // the one before is freed here, never on the audio thread
        next_ = 0;
        at_ = 0;
        cut_ = playing_ = true;
    }

    void stop() {
        playing_ = false;
        cut_ = true;
    }

    bool playing() const { return playing_; }

    // The audio thread, each block: send(frame, bytes, size) takes every message due in it, and the note offs of what
    // still sounds once the riff ends, stops or gives way to another.
    template <class Send> void run(int frames, double rate, Send send) {
        std::unique_lock<std::mutex> lk(m_, std::try_to_lock);
        if (!lk) return;   // play() is putting one in: it starts a block later
        if (cut_.exchange(false)) release(0, send);
        if (!playing_) return;
        const double end = at_ + frames * 1e6 / rate;
        for (; next_ < riff_.events.size() && (double)riff_.events[next_].us < end; ++next_) {
            const synp::RiffEvent& e = riff_.events[next_];
            const int kind = e.bytes[0] >> 4, channel = e.bytes[0] & 15;
            uint8_t& held = held_[channel][e.bytes[1] & 127];
            if (kind == 9 && e.bytes[2]) ++held;
            else if ((kind == 8 || kind == 9) && held) --held;
            used_[channel] = true;
            send(std::clamp((int)(((double)e.us - at_) * rate / 1e6), 0, frames - 1), e.bytes, e.size);
        }
        at_ = end;
        if (next_ < riff_.events.size() || at_ < (double)riff_.length) return;
        release(frames - 1, send);
        playing_ = false;
    }

private:
    template <class Send> void release(int frame, Send& send) {
        for (int channel = 0; channel < 16; ++channel) {
            if (!std::exchange(used_[channel], false)) continue;
            for (int note = 0; note < 128; ++note)
                for (; held_[channel][note]; --held_[channel][note]) {
                    const uint8_t off[3] = {(uint8_t)(0x80 | channel), (uint8_t)note, 0};
                    send(frame, off, 3);
                }
            const uint8_t sustain[3] = {(uint8_t)(0xB0 | channel), 64, 0};
            send(frame, sustain, 3);
        }
    }

    std::mutex m_;
    synp::Riff riff_;
    std::atomic<bool> playing_{false}, cut_{false};
    size_t next_ = 0;   // the next message
    double at_ = 0;     // and the time, in us
    uint8_t held_[16][128] = {};
    bool used_[16] = {};
};

} // namespace fsvr
