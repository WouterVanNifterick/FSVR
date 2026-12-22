# src/device: the public device

`fsvr::Device`, declared in `src/fsvr.h`: the one surface the plugin, the console and the tools use. **Ours.**

| File | What |
|---|---|
| `device.cpp` | `fsvr::Device`: host-rate resampling (a 64-tap windowed sinc), state as bulk dumps, MIDI in and sysex out, the Options page's engine settings (Quality/Speed, Filter on Every Voice, Polyphony: `setSpeed`, `setFilterPoly32`, `setPolyphony`), the effects bypass (`setFxBypass`), display helpers (`op_wave`, frequencies, `levels` for the operator and part meters, `effectClick` for the delay and early reflection plots, `effectLast` and `effectTail` for a reverb's last reflection and its decay, `effectSweep`, `effectTouch` for the LFO plots, `effectFilter` for the EQ plots, `effectDrive` and `effectDynamics` for the drive plots) |
