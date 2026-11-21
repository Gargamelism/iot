#include "tone.h"
#include "pins.h" // SAMPLE_RATE_HZ
#include <math.h>

float toneCutoffHz(const ToneConfig &tone, float filterEnvGain, float volume) {
  const float range = (float)tone.cutoffMaxHz - (float)tone.cutoffMinHz;
  return tone.cutoffMinHz + range * filterEnvGain * (0.3f + 0.7f * volume);
}

static const float kQ16One = 1 << 16;
static const float kNyquistHz = SAMPLE_RATE_HZ / 2;
// Highest cutoff that stays stable at TONE_Q_MIN with kOversample passes.
static const float kSvfMaxCutoffHz = SAMPLE_RATE_HZ / 4;

SvfCoefficients toneSvfCoefficients(float cutoffHz, float resonanceQ) {
  if (cutoffHz >= kNyquistHz) {
    return {0, 0, true};
  }
  const float fc = fminf(cutoffHz, kSvfMaxCutoffHz);
  const float q = fminf(fmaxf(resonanceQ, TONE_Q_MIN), TONE_Q_MAX);
  // Chamberlin tuning f = 2*sin(pi*fc/fs'), at the oversampled rate fs'.
  const float f = 2.0f * sinf((float)M_PI * fc / (SvfLowpass::kOversample * SAMPLE_RATE_HZ));
  return {(int32_t)lroundf(f * kQ16One), (int32_t)lroundf(kQ16One / q), false};
}
