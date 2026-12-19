// engine/render.cpp - the sample loop: channels, filter voices, part buses, effects.
#include "engine/synth.h"

void Synth::render(float* outL, float* outR, int frames) {
    std::lock_guard<std::mutex> lk(mtx);
    const tuning::NoDenormals flush;
    ctlSerial++;                               // MIDI and edits land between render calls
    fx_sync();
    filter_latch();
    for (int p = 0; p < 4; p++) if (fltSw >> p & 1) filter_sync(p);
    // Part routing: a part with its insertion switch on feeds the insertion bus only, any other the dry bus and both sends.
    Sends s;
    for (int p = 0; p < 4; p++) {
        const uint8_t* q = perf.part[p].p;
        s.ins[p] = (q[0x14] & 1) != 0;
        s.dry[p] = sendlvl(q[0x11]);
        s.var[p] = sendlvl(q[0x12]); s.rev[p] = sendlvl(q[0x13]);
    }
    sense_tick(frames / (double)SR);
    // Ours: the loop runs in segments, a tick to the next, every channel over the whole segment and then the mix a
    // sample at a time (render_segment). Nothing a channel's sample reads moves between ticks but what its own
    // samples before it wrote, so a segment's samples are the serial loop's to the bit; the self check holds the two
    // together. The serial loop takes over while the engine sleeps, when sleep could begin inside this call, and
    // under FSVR_RENDER=serial.
    if (serialOnly || asleep || quiet + frames >= SR) { render_serial(outL, outR, frames, s); return; }
    for (int i = 0; i < frames;) {
        tickAcc += TICK_HZ / SR; while (tickAcc >= 1) { tickAcc -= 1; tick(); }
        int n = 1;                             // to the next tick, the accumulator stepped as the serial loop steps it
        while (i + n < frames && n < SEG_MAX && tickAcc + TICK_HZ / SR < 1) { tickAcc += TICK_HZ / SR; n++; }
        render_segment(outL + i, outR + i, n, s);
        i += n;
    }
}

// A segment: every active channel over its n samples into chanOut, then the samples one by one. The channels that
// sound go through the lane kernel W at a time, those of one part together so a group's lanes share a voice; a
// lane that goes silent or inactive before the end is put back and rendered the scalar way, as is every channel
// the kernel does not take (a silent one counting down, and all of them on the Fast steps).
void Synth::render_segment(float* outL, float* outR, int n, const Sends& s) {
    const int nf = flt_banks() * FILTER_CHANNELS;
    bool busy[SEG_MAX] = {};
    int until[MAX_CHAN] = {};                  // the sample a channel rendered up to; 0 for one that was not active
    bool done[MAX_CHAN] = {};
    const fsvr::TgKernels& K = fsvr::tg_kernels();
    if (egDecimation == 1) {
        int order[MAX_CHAN], count = 0;
        for (int p = 0; p < 4; p++) for (int c = 0; c < nchan; c++) if (ch[c].active && !ch[c].silent && ch[c].part == p) order[count++] = c;
        for (int i = 0; i + 1 < count; i += K.lanes) {   // a group of one is the scalar loop's
            fsvr::tonegen::Group& G = group;
            G.lanes = std::min(K.lanes, count - i);
            for (int l = 0; l < G.lanes; l++) {
                const int c = order[i + l];
                G.chan[l] = &ch[c]; G.voice[l] = &perf.part[ch[c].part].voice; G.fseq[l] = fseq_on(ch[c].part); G.out[l] = chanOut[c];
            }
            G.gateDb = gateDb; G.ctlDecimation = ctlDecimation; G.ctlSerial = ctlSerial; G.now = now;
            K.render_group(G, n);
            for (int l = 0; l < G.lanes; l++) if (G.flipAt[l] < 0) { until[order[i + l]] = n; done[order[i + l]] = true; }
        }
        for (int c = 0; c < nchan; c++) if (done[c]) { for (int t = 0; t < n; t++) busy[t] = true; break; }   // a lane the kernel kept sounded throughout
    }
    for (int c = 0; c < nchan; c++) {
        if (done[c]) continue;
        Chan& C = ch[c];
        until[c] = C.active ? render_chan_block(C, perf.part[C.part].voice, fseq_on(C.part), gateDb, ctlDecimation, egDecimation, ctlSerial, now, chanOut[c], busy, n) : 0;
    }
    // The channels that rendered, in channel order, so the sums below are the serial loop's to the bit and a sample
    // does not walk the channels that did not.
    int live[MAX_CHAN], nlive = 0;
    for (int c = 0; c < nchan; c++) if (until[c] > 0) live[nlive++] = c;
    for (int t = 0; t < n; t++) {
        double pl[4] = {}, pr[4] = {}, v[MAX_CHAN];
        std::fill(v, v + nf, 0.0);             // the filter banks' slots; nothing reads past them
        for (int k = 0; k < nlive; k++) {
            const int c = live[k];
            if (t >= until[c]) continue;
            const Chan& C = ch[c];
            const double m = chanOut[c][t];
            if (c < nf && (C.filtered || !fltWide)) v[c] = m; else { pl[C.part] += m * C.panL; pr[C.part] += m * C.panR; }
        }
        mix_sample(outL, outR, t, v, pl, pr, busy[t], s);
    }
    now += n;
}

// The reference: a sample at a time throughout.
void Synth::render_serial(float* outL, float* outR, int frames, const Sends& s) {
    // Ours: an engine with nothing to play sleeps. Once no channel has been active and the output has held one value for a second, which is every reverb tail and filter ring-down gone under the DAC's last step, each block computes its first sample in full and repeats it for the rest, and wakes the moment that sample moves or a channel starts. An idle instance was 12 % of a desktop core (A001 Zap!, A020 Vox Morph), the effect section and the filter chip running on silence; asleep it is 1/256 of that. The FS1R runs its chips regardless. What sleeping changes is invisible at the output: the effect LFOs and the filter's modulators advance one sample a block rather than a block, so they come back at another phase.
    bool skipping = false;
    for (int i = 0; i < frames; i++, now++) {
        if (asleep && i > 0) {
            // The rest of the block repeats the held sample, from wherever in it the engine fell asleep. A silent
            // channel's last envelopes still count down over those samples to the one the allocator frees it on.
            if (!skipping) { skipping = true; for (auto& c : chans()) if (c.active && c.silent && (c.freezeLeft -= frames - i) <= 0) c.active = false; }
            outL[i] = lastL; outR[i] = lastR; continue;
        }
        bool any = false;
        tickAcc += TICK_HZ / SR; while (tickAcc >= 1) { tickAcc -= 1; tick(); }
        // The channels, each panned onto its part's pair. While a part has its filter on the first sixteen
        // pass through the filter chip first, sounding or not, so that a filter rings out after its note.
        // With fltWide the other sixteen have filter voices too, and a channel of an unfiltered part goes straight on.
        const int nf = flt_banks() * FILTER_CHANNELS;
        double pl[4] = {}, pr[4] = {}, v[MAX_CHAN];
        std::fill(v, v + nf, 0.0);
        for (int n = 0; n < nchan; n++) {
            Chan& c = ch[n];
            if (!c.active) continue;
            if (!c.silent || c.freezeLeft < 0) any = true;   // a silent channel counting down plays nothing more
            const bool steps = !c.silent;
            const double m = render_chan(c, perf.part[c.part].voice, fseq_on(c.part), gateDb, ctlDecimation, egDecimation, ctlSerial);
            if (steps) c.ran = now + 1;
            if (n < nf && (c.filtered || !fltWide)) v[n] = m; else { pl[c.part] += m * c.panL; pr[c.part] += m * c.panR; }
        }
        mix_sample(outL, outR, i, v, pl, pr, any, s);
    }
}

// One sample from the channels on: the filter chip over v, the filtered channels panned, the four buses, the
// effects, the output, and whether the engine may sleep.
void Synth::mix_sample(float* outL, float* outR, int i, double v[MAX_CHAN], double pl[4], double pr[4], bool any, const Sends& s) {
    const int nf = flt_banks() * FILTER_CHANNELS;
    flt.run(flt_banks(), v);
    for (int n = 0; n < nf; n++) { pl[ch[n].part] += v[n] * ch[n].panL; pr[ch[n].part] += v[n] * ch[n].panR; }
    for (int p = 0; p < 4; p++) partPeak[p] = std::max(partPeak[p], (float)std::max(std::fabs(pl[p]), std::fabs(pr[p])));
    // Four stereo buses into the effects: dry, insertion, variation send, reverb send.
    double bus[8] = {}, l, r;
    for (int p = 0; p < 4; p++) {
        if (s.ins[p]) { bus[2] += pl[p]; bus[3] += pr[p]; continue; }
        bus[0] += pl[p] * s.dry[p]; bus[1] += pr[p] * s.dry[p];
        bus[4] += pl[p] * s.var[p]; bus[5] += pr[p] * s.var[p];
        bus[6] += pl[p] * s.rev[p]; bus[7] += pr[p] * s.rev[p];
    }
    fx_sample(bus, l, r);
    // Ours: whatever happens upstream, the host never gets a NaN. gain stands in for the analogue volume
    // pot, after the DAC.
    if (!std::isfinite(l) || !std::isfinite(r)) l = r = 0.0;
    outL[i] = (float)(l * gain); outR[i] = (float)(r * gain);
    const bool held = outL[i] == lastL && outR[i] == lastR;
    lastL = outL[i]; lastR = outR[i];
    if (any || !held) { quiet = 0; asleep = false; } else if (++quiet >= SR) asleep = true;
}

// The effect section and its twin with No Effects (fxDry), each loaded and kept up with the performance.
void Synth::fx_load(const uint8_t* common) {
    uint8_t c[fsvr::vop3host::COMMON_BYTES];
    std::memcpy(c, common, sizeof c);
    Effects::noEffects(c);
    fx.load(common);
    fxDry.load(c);
    if (fxDryOn) fx.fade = 0; else fxDry.fade = 0;   // the side not playing fades in by the switch, not by the load
}

void Synth::fx_sync() {
    fx.sync((uint8_t*)&perf);
    uint8_t c[fsvr::vop3host::COMMON_BYTES];
    std::memcpy(c, &perf, sizeof c);
    Effects::noEffects(c);
    fxDry.sync(c);
}

// Ours: one sample of whichever side plays, and both across a switch. The side coming in takes over: the twin
// from the section's registers, so its DC blockers and EQ carry on, and the section as a load of the performance
// starts it, from silence, since what it held is from before the bypass. Either way it takes the bus words the
// other wrote last sample, which its first pass reads: words left from before the bypass were an impulse into the
// effects.
void Synth::fx_sample(const double bus[8], double& l, double& r) {
    if (fxSwap == 0 && fxDryOn != fxBypass) {
        fxDryOn = fxBypass;
        fxSwap = Effects::FADE_SAMPLES;
        if (fxDryOn) {
            std::copy(fx.state.r, fx.state.r + 128, fxDry.state.r);
            std::copy(fx.state.m, fx.state.m + 64, fxDry.state.m);
            std::copy(fx.state.in[0], fx.state.in[0] + 16, fxDry.state.in[0]);
            fxDry.fade = 0;
        } else {
            std::copy(fxDry.state.in[0], fxDry.state.in[0] + 16, fx.state.in[0]);   // before the load, whose clear programs read them
            fx.load((const uint8_t*)&perf);
            fx.fade = 0;
        }
    }
    if (fxSwap == 0) {
        if (fxDryOn) fxDry.runDry(bus, l, r); else fx.run(bus, l, r);
        return;
    }
    double wl, wr, dl, dr;
    fx.run(bus, wl, wr);
    fxDry.runDry(bus, dl, dr);
    const double g = 0.5 - 0.5 * std::cos(3.14159265358979323846 * (Effects::FADE_SAMPLES - --fxSwap) / Effects::FADE_SAMPLES);
    const double dry = fxDryOn ? g : 1 - g;      // the twin's share
    l = wl + (dl - wl) * dry;
    r = wr + (dr - wr) * dry;
}
