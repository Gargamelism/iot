# S3 sound upgrades, step 4: two-pole resonant low-pass

Parent: `plans/2026-11-16_s3_sound_upgrades.md`, step 4. Builds on steps 1-3 (done).

## Context

The brightness filter is one `OnePoleLowpass` (`synth/tone.h:27-44`) on the mixed signal, after
post-mix distortion and before the env·master gain (`synth/audio_task.cpp:163`). Its 6 dB/oct
slope leaves a lot of top end in even when it is closed, so a pluck dulls evenly instead of
"closing" like a string. Brass also has no blat as the filter opens. A 12 dB/oct Chamberlin
state-variable filter (SVF) with per-patch resonance fixes both.

Facts the design relies on (verified):

- The filter runs **once per frame on the mix**, not per voice. Its cost does not scale with
  voice count.
- Coefficients are set once per block (`AUDIO_BLOCK_FRAMES` 256, about 5.8 ms) from
  `toneCutoffHz()` (`audio_task.cpp:121-124`). This step does not change that.
- Patch cutoffs (`voices.h:136-141`): every filtered patch has `cutoffMaxHz` ≤ 10000 and
  `cutoffMinHz` ≥ 600. `kToneOpen` sets min = max = Nyquist (22050) to mean "bypassed".
- `mixOscillators()` returns `int16_t`, normalized so the mix cannot clip, and
  `scaleToOutputQ31()` takes `int16_t` (`oscillator.h:100-106`). The filter output must
  therefore stay in int16.
- The only users of `OnePoleLowpass` and `toneCoefficientQ16()` are `audio_task.cpp` and
  `test/test_tone.cpp` (grepped `synth/`). Older plans mention them only as history.
- Baseline: `bash synth/test/run.sh` gives `test_tone` 11/11 and `test_envelope` 68/70 (known
  failures at lines 101 and 106). All other tests pass.

### Stability: why 2× oversampling

The Chamberlin update for each pass is

```
low  += f·band
high  = x − low − q·band
band += f·high          f = 2·sin(π·fc/fs'),  q = 1/Q
```

Its homogeneous matrix is `[[1, f], [−f, 1 − f² − f·q]]`, which is stable iff `f² + 2fq < 4`,
i.e. `f < −q + √(q² + 4)`. The highest stable cutoff (computed):

| Q | fs' = 44.1 kHz | fs' = 88.2 kHz (2×) |
|---|---|---|
| 0.5 | 6.0 kHz | 12.0 kHz |
| 0.707 | 7.6 kHz | 15.3 kHz |
| 1 | 9.4 kHz | 18.7 kHz |
| 4 | 15.2 kHz | 30.4 kHz |

Low Q is the binding case. Without oversampling, Q 0.707 cannot reach the patches' 10 kHz.
Running the SVF **twice per sample** with the same input (zero-order-hold 2× oversampling)
and clamping the cutoff to `SAMPLE_RATE_HZ / 4` (11025 Hz, f = 0.765) keeps every Q ≥ 0.5 well
inside the stable region. It also keeps the response close to the analog one up to 10 kHz.
The cost is about 2 × 12 cycles per frame, which matches the parent plan's +~25.

### Prototype (host, scratch copy, Q16 coefficients, 8 extra state bits, 2× passes)

| | measured |
|---|---|
| DC, fc 100 Hz, Q 0.707, input ±1000 | +999 / −1001 |
| DC, fc 600 Hz, Q 4, input 32767 | 32766 |
| gain at fc (fc 600/1000/5000 Hz), Q 0.707 | −3.0 / −3.0 / −3.2 dB |
| gain at fc, Q 1 / Q 2 / Q 4 (fc 1 kHz) | 0.0 / +6.0 / +12.0 dB |
| gain at 2·fc, Q 0.707 (fc 1 kHz) | −12.0 dB (the one-pole gives about −7) |
| gain at fc, fc 10 kHz, Q 0.707 | −4.6 dB (warping near the top, acceptable) |
| impulse 32000, Q 0.707-4, cutoff clamped: max \|y\| over the last 1000 of 44100 samples | ≤ 1 |
| full-scale sine at fc, Q 2 / Q 4, unclamped | peak 63961 / 127922 |

The last row means the output **must saturate** to int16. Without that, the int16 return
wraps into a full-scale click.

## Design

**Resonance range.** `resonanceQ` is clamped to [0.5, 4] inside the coefficient function. The
lower bound keeps the 11025 Hz clamp stable (12.0 kHz limit at Q 0.5). The upper bound is +12 dB,
plenty for "mild". The default is 0.707 (Butterworth: no peak, just the steeper slope).

**Headroom.** Saturate the output to int16 (`process()` clamps after the shift). A resonant
peak on a loud mix then hard-clips at full level, whatever the master volume (volume is
applied after the filter). Patch Q values stay ≤ 2 (+6 dB) to keep that rare. If it's
audible, the fallback is a one-line input pre-scale of `1/max(1, Q)`. It is not in this step,
because it changes patch loudness.

**API** (`tone.h`, replacing `toneCoefficientQ16` and `OnePoleLowpass`):

```cpp
const float TONE_Q_BUTTERWORTH = 0.7071f;
const float TONE_Q_MIN = 0.5f;
const float TONE_Q_MAX = 4.0f;

struct ToneConfig {
  EnvelopeConfig filter;
  uint16_t cutoffMinHz;
  uint16_t cutoffMaxHz;   // >= SAMPLE_RATE_HZ / 2 with cutoffMinHz the same: filter bypassed
  float resonanceQ = TONE_Q_BUTTERWORTH; // clamped to [TONE_Q_MIN, TONE_Q_MAX]
};

struct SvfCoefficients {
  int32_t fQ16;    // 2·sin(π·fc / (2·fs)), fc clamped to SAMPLE_RATE_HZ / 4
  int32_t dampQ16; // 1 / Q
  bool bypass;     // cutoff >= Nyquist: process() returns x unchanged
};

// Block rate.
SvfCoefficients toneSvfCoefficients(float cutoffHz, float resonanceQ);

class SvfLowpass {
public:
  void setCoefficients(const SvfCoefficients &c) { c_ = c; }
  int16_t process(int16_t x); // inline in the header: two passes, saturate to int16
private:
  static const int kStateFracBits = 8;
  SvfCoefficients c_ = {0, 0, true};
  int32_t low_ = 0, band_ = 0;
};
```

`process()`: if `bypass`, return `x`. Otherwise `xFixed = x << 8`, run the three-line update
twice with `int64_t` products `>> 16`, then return `low_ >> 8` clamped to [−32768, 32767].
State headroom: |band| stays within about Q·|x| ≤ 4·2^23 < 2^31, so int32 state is fine and
only the products need 64 bits (as the one-pole already does).

The default member initializer keeps every existing 3-field `ToneConfig` initializer in
`voices.h` valid (C++14 aggregate rules; the ESP32 core builds gnu++2b). `kToneOpen` needs no
change.

Out of scope:
- Per-sample coefficient ramping. The one-pole also stepped per block. Listen for zipper on
  `kTonePluck`'s fast sweep, and add it only if it's audible.
- Key tracking (the module 12 stretch goal).
- Band-pass or high-pass outputs. The SVF computes them for free, but nothing uses them.

## Steps

Four work units that can be written **in parallel**: no unit edits another's file. Nothing
compiles until A, B and C are all in, so run Verification after all of them.

- **Unit A**, step 1 (`tone.h`, `tone.cpp`)
- **Unit B**, step 2 (`test/test_tone.cpp`)
- **Unit C**, step 3 (`audio_task.cpp`, `voices.h`)
- **Unit D**, step 4 (docs)

1. **`synth/tone.h`, `synth/tone.cpp`**
   - Rewrite the header comment: "one-pole" becomes "two-pole (12 dB/oct) resonant Chamberlin
     SVF, run 2× oversampled for stability up to the SAMPLE_RATE_HZ / 4 cutoff clamp".
   - Add the constants, `resonanceQ`, `SvfCoefficients`, `toneSvfCoefficients()` and
     `SvfLowpass` as above. Delete `toneCoefficientQ16()` and `OnePoleLowpass`.
   - `toneSvfCoefficients()`: if `cutoffHz >= SAMPLE_RATE_HZ / 2`, return `{0, 0, true}`.
     Otherwise clamp the cutoff to `SAMPLE_RATE_HZ / 4` and Q to `[TONE_Q_MIN, TONE_Q_MAX]`,
     then `fQ16 = lroundf(2·sinf(π·fc / (2·SAMPLE_RATE_HZ)) · 65536)` and
     `dampQ16 = lroundf(65536 / Q)`. `toneCutoffHz()` is unchanged.

2. **`synth/test/test_tone.cpp`**: replace the three one-pole blocks and keep the cutoff
   mapping block. Use a `peakOfSine(SvfLowpass&, hz, amp, n)` helper (the existing one plus an
   amplitude argument) and dB = 20·log10(peak/amp), with amp 8000 so +12 dB doesn't saturate.
   - **DC gain = 1:** fc 100 Hz, Q 0.707. One second of +1000 settles within ±1, then one
     second of −1000 settles within ±1. fc 600 Hz at Q `TONE_Q_MAX`, with input 32767, settles
     to ≥ 32765 (no overflow on the way).
   - **Response at the cutoff:** fc 1000 Hz. Q 0.707 gives −3 dB ±0.5, Q 1 gives 0 dB ±0.5, Q 2
     gives +6 dB ±0.5.
   - **12 dB slope:** fc 1000 Hz, Q 0.707, 2000 Hz input gives ≤ −10 dB. This also fails the
     old one-pole (about −7), so it guards the step.
   - **Stability at Q max:** coefficients from `toneSvfCoefficients(20000, TONE_Q_MAX)`, which
     clamps to 11025 Hz. Run one sample of 32000, then 44100 zeros. Every output over the last
     1000 samples has |y| ≤ 1. Repeat at `TONE_Q_MIN`.
   - **Saturation, not wrap:** fc 1000 Hz at `TONE_Q_MAX`, a full-scale (32000) 1 kHz sine.
     Over the second half, the peak is 32767 and no two adjacent outputs differ by more than
     32768. A wrap jumps about 65535. The clipped correct output moves at most about 18,200 per
     sample. (A sign-match check would be wrong: at fc the low-pass lags 90°.)
   - **Silent stays silent:** fresh filter, Q max, 1000 zeros in gives exactly 0 out.
   - **Bypass:** `toneSvfCoefficients(SAMPLE_RATE_HZ / 2, any).bypass` is true, and process
     passes 12345, −32768 and 32767 through bit-exactly.
   - **Clamping:** `toneSvfCoefficients(1000, 100).dampQ16 == lroundf(65536 / TONE_Q_MAX)` and
     `(1000, 0.1)` gives `65536 / TONE_Q_MIN`.

3. **`synth/audio_task.cpp`, `synth/voices.h`**
   - `audio_task.cpp:29`: `static SvfLowpass s_toneFilter;`. Lines 121-124: replace the call
     with
     `s_toneFilter.setCoefficients(toneSvfCoefficients(toneCutoffHz(tone, filterEnvGain, volume), tone.resonanceQ));`
     with `const ToneConfig &tone = kPatches[patchIndex].tone;`. Line 163 is unchanged.
     Update the comment at lines 26-27 ("one low-pass" becomes "one resonant 2-pole low-pass").
   - `voices.h:133-141`: add the fourth field to the brightness comment. Starting Q values, to
     tune by ear: `kTonePluck` 1.2, `kToneStruck` and `kToneStruckT` 1.0, `kToneBrass` 2.0
     (the blat), `kToneReed` left at the default. Cutoff values stay as they are for the first
     listen. With 12 dB/oct, the same cutoff sounds darker, so raising `cutoffMinHz` may be
     needed. Record what you changed.

4. **Docs**
   - `synth_course/modules/12-filters.mdx`, "Compare (spoiler)" (lines 145-149): replace the
     `toneCoefficientQ16`/`OnePoleLowpass` bullets with `toneSvfCoefficients()` (bypass at
     Nyquist, 2× oversampled, cutoff clamp) and `SvfLowpass` (8 state bits, int16
     saturation). Add one line saying the repo now ships the Stretch SVF and that the one-pole
     reference is `tone.h` at commit 6d945ed. The module's one-pole checklist and exercises
     stay.
   - Parent plan: mark step 4 ✅ done and link this file, once Verification passes.

## Verification

1. `bash synth/test/run.sh`: `test_tone` passes all new checks, and only the two known
   `test_envelope` failures remain.
2. `arduino-cli compile --fqbn esp32:esp32:esp32s3:CDCOnBoot=cdc synth` builds cleanly.
   "Global variables" grows by a few bytes (one more int32 of state, plus the coefficient
   struct).
3. On the board (**ask before uploading, every time**):
   - GTR, PNO and PNO2 on the gate switch: the decay should close, not just dull evenly. TPT:
     a blat as it speaks, and more with the volume pot up. SINE and HARS (kToneOpen): no
     change at all.
   - Listen for zipper on GTR's fast filter sweep (see out of scope) and for clipping on TPT
     at Q 2 at full volume (see Headroom).
   - Optional: the parent plan's one-time cycle-count print. Expected about +25 cycles per
     frame against the one-pole.
