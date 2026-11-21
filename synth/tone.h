#pragma once

#include <stdint.h>
#include "envelope.h" // EnvelopeConfig

// Per-patch brightness: a two-pole (12 dB/oct) resonant Chamberlin
// state-variable low-pass on the mixed signal, run 2x oversampled for
// stability up to the SAMPLE_RATE_HZ / 4 cutoff clamp. Its cutoff is swept by
// its own envelope and opened further by the master volume pot, so plucks
// close as they decay and brass brightens (and blats) as it gets louder.
// Block rate: toneCutoffHz() -> toneSvfCoefficients(). Sample rate:
// SvfLowpass::process().
//
// Kept free of Arduino headers so test/run.sh can build it on the host.
constexpr float TONE_Q_BUTTERWORTH = 0.7071f;
constexpr float TONE_Q_MIN = 0.5f; // keeps the SAMPLE_RATE_HZ / 4 clamp stable
constexpr float TONE_Q_MAX = 4.0f; // +12 dB peak at the cutoff

struct ToneConfig {
  EnvelopeConfig filter; // sweeps the cutoff from cutoffMinHz (0) to cutoffMaxHz (1)
  uint16_t cutoffMinHz;
  uint16_t cutoffMaxHz;  // >= SAMPLE_RATE_HZ / 2 with cutoffMinHz the same: filter bypassed
  float resonanceQ = TONE_Q_BUTTERWORTH; // clamped to [TONE_Q_MIN, TONE_Q_MAX]
};

// cutoffMin + (cutoffMax - cutoffMin) * filterEnvGain * (0.3 + 0.7 * volume);
// filterEnvGain and volume are both 0..1.
float toneCutoffHz(const ToneConfig &tone, float filterEnvGain, float volume);

struct SvfCoefficients {
  int32_t fQ16;    // 2*sin(pi*fc / (kOversample*fs)), fc clamped to SAMPLE_RATE_HZ / 4
  int32_t dampQ16; // 1 / Q
  bool bypass;     // cutoff >= Nyquist: process() returns x unchanged
};

SvfCoefficients toneSvfCoefficients(float cutoffHz, float resonanceQ);

class SvfLowpass {
public:
  static const int kOversample = 2; // passes per sample, same input each pass

  void setCoefficients(const SvfCoefficients &c) { c_ = c; }

  // Two passes of low += f*band; high = x - low - q*band; band += f*high
  // with the same input (2x oversampling). The state carries kStateFracBits
  // extra fractional bits so low cutoffs settle exactly; |band| stays within
  // about Q*|x| <= 2^25, so int32 state is enough and only the products need
  // 64 bits. A resonant peak can exceed int16, so the output saturates
  // rather than wrapping into a full-scale click.
  int16_t process(int16_t x) {
    if (c_.bypass) return x;
    const int32_t xFixed = (int32_t)x * (1 << kStateFracBits);
    for (int pass = 0; pass < kOversample; pass++) {
      low_ += (int32_t)(((int64_t)band_ * c_.fQ16) >> 16);
      const int32_t high = xFixed - low_ - (int32_t)(((int64_t)band_ * c_.dampQ16) >> 16);
      band_ += (int32_t)(((int64_t)high * c_.fQ16) >> 16);
    }
    const int32_t y = low_ >> kStateFracBits;
    return (int16_t)(y > 32767 ? 32767 : (y < -32768 ? -32768 : y));
  }

private:
  static const int kStateFracBits = 8;
  SvfCoefficients c_ = {0, 0, true};
  int32_t low_ = 0;
  int32_t band_ = 0;
};
