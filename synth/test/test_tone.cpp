#include "../tone.h"
#include "../pins.h" // SAMPLE_RATE_HZ
#include "framework.h"
#include <cmath>
#include <cstdlib>

static SvfLowpass makeFilter(float cutoffHz, float q) {
  SvfLowpass filter;
  filter.setCoefficients(toneSvfCoefficients(cutoffHz, q));
  return filter;
}

// Peak output over the second half of n samples of a sine of amplitude amp.
static int peakOfSine(SvfLowpass &filter, float hz, float amp, int n) {
  int peak = 0;
  for (int i = 0; i < n; i++) {
    int16_t x = (int16_t)(amp * sinf(2.0f * (float)M_PI * hz * i / SAMPLE_RATE_HZ));
    int16_t y = filter.process(x);
    if (i >= n / 2 && std::abs(y) > peak) peak = std::abs(y);
  }
  return peak;
}

static float gainDb(float cutoffHz, float q, float hz) {
  const float amp = 8000.0f; // +12 dB still fits in int16
  SvfLowpass filter = makeFilter(cutoffHz, q);
  return 20.0f * log10f(peakOfSine(filter, hz, amp, SAMPLE_RATE_HZ / 2) / amp);
}

static void runTests() {
  // DC gain is 1 and a low cutoff still settles exactly: the extra state bits
  // keep tiny steps from truncating to 0 and stalling short of the target.
  {
    SvfLowpass filter = makeFilter(100.0f, TONE_Q_BUTTERWORTH);
    int16_t y = 0;
    for (int i = 0; i < SAMPLE_RATE_HZ; i++) y = filter.process(1000);
    CHECK_NEAR(y, 1000, 1);
    for (int i = 0; i < SAMPLE_RATE_HZ; i++) y = filter.process(-1000);
    CHECK_NEAR(y, -1000, 1);
  }
  // Full-scale DC at Q max: no overflow on the way, settles at the input.
  {
    SvfLowpass filter = makeFilter(600.0f, TONE_Q_MAX);
    int16_t y = 0;
    for (int i = 0; i < SAMPLE_RATE_HZ; i++) y = filter.process(32767);
    CHECK(y >= 32765);
  }

  // Response at the cutoff: -3 dB at Butterworth, then +20*log10(Q).
  CHECK_NEAR(gainDb(1000.0f, TONE_Q_BUTTERWORTH, 1000.0f), -3.0f, 0.5f);
  CHECK_NEAR(gainDb(1000.0f, 1.0f, 1000.0f), 0.0f, 0.5f);
  CHECK_NEAR(gainDb(1000.0f, 2.0f, 1000.0f), 6.0f, 0.5f);

  // 12 dB/oct: an octave above the cutoff is down ~12 dB (a one-pole gives ~-7).
  CHECK(gainDb(1000.0f, TONE_Q_BUTTERWORTH, 2000.0f) <= -10.0f);

  // Stable at both Q bounds with the cutoff clamped to SAMPLE_RATE_HZ / 4:
  // an impulse rings down to (almost) nothing within a second.
  const float qBounds[] = {TONE_Q_MAX, TONE_Q_MIN};
  for (float q : qBounds) {
    SvfLowpass filter = makeFilter(20000.0f, q);
    filter.process(32000);
    int tail = 0;
    for (int i = 0; i < SAMPLE_RATE_HZ; i++) {
      int16_t y = filter.process(0);
      if (i >= SAMPLE_RATE_HZ - 1000 && std::abs(y) > tail) tail = std::abs(y);
    }
    CHECK(tail <= 1);
  }

  // A resonant peak saturates instead of wrapping: a wrap jumps ~65535
  // between adjacent outputs, the clipped output at most ~18200.
  {
    SvfLowpass filter = makeFilter(1000.0f, TONE_Q_MAX);
    const int n = SAMPLE_RATE_HZ / 2;
    int peak = 0, maxStep = 0, prev = 0;
    for (int i = 0; i < n; i++) {
      int16_t x = (int16_t)(32000.0f * sinf(2.0f * (float)M_PI * 1000.0f * i / SAMPLE_RATE_HZ));
      int y = filter.process(x);
      if (i >= n / 2) {
        if (std::abs(y) > peak) peak = std::abs(y);
        if (std::abs(y - prev) > maxStep) maxStep = std::abs(y - prev);
      }
      prev = y;
    }
    CHECK(peak == 32767 || peak == 32768);
    CHECK(maxStep <= 32768);
  }

  // Silent stays silent.
  {
    SvfLowpass filter = makeFilter(1000.0f, TONE_Q_MAX);
    bool allZero = true;
    for (int i = 0; i < 1000; i++) allZero = allZero && filter.process(0) == 0;
    CHECK(allZero);
  }

  // At/above Nyquist the filter is a bit-exact pass-through (kToneOpen).
  {
    CHECK(toneSvfCoefficients(SAMPLE_RATE_HZ / 2, 2.0f).bypass);
    SvfLowpass filter = makeFilter(SAMPLE_RATE_HZ / 2, 2.0f);
    CHECK(filter.process(12345) == 12345);
    CHECK(filter.process(-32768) == -32768);
    CHECK(filter.process(32767) == 32767);
  }

  // Q is clamped to [TONE_Q_MIN, TONE_Q_MAX].
  CHECK(toneSvfCoefficients(1000.0f, 100.0f).dampQ16 == lroundf(65536.0f / TONE_Q_MAX));
  CHECK(toneSvfCoefficients(1000.0f, 0.1f).dampQ16 == lroundf(65536.0f / TONE_Q_MIN));

  // Cutoff mapping: env 0 -> min; env 1 at full volume -> max; env 1 at zero
  // volume -> 30% of the range.
  {
    ToneConfig tone = {{1, 300, 20, 150}, 1000, 11000};
    CHECK_NEAR(toneCutoffHz(tone, 0.0f, 1.0f), 1000.0f, 0.5f);
    CHECK_NEAR(toneCutoffHz(tone, 1.0f, 1.0f), 11000.0f, 0.5f);
    CHECK_NEAR(toneCutoffHz(tone, 1.0f, 0.0f), 4000.0f, 0.5f);
  }
}

TEST_MAIN()
