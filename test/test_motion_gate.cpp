// Host-side test: hand movement at a steady rhythm must not be reported as
// heart rate when the samples are blanked, and the detector must recover.
// Build and run:  g++ -O2 -std=c++17 -Isrc test/test_motion_gate.cpp src/pulse.cpp -o /tmp/test_gate && /tmp/test_gate
#include "pulse.h"
#include <cmath>
#include <cstdio>
#include <random>

struct Result { int wrong = 0, during = 0, recover = -1; float hrvBefore = 0, hrvAfter = 0; };

// 200 s at 75 bpm; from 100 to 120 s movement at `rate` per minute, several
// times larger than the pulse. Blanking starts 1.5 s late and ends 2 s after.
static Result run(bool gate, double rate, unsigned seed) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> nd(0, 1);
  PulseProcessor p;
  Result r;
  double beat = 0.5, prev = -1;
  int i = 0;
  for (int n = 0; n < 20000; n++) {
    const double t = n / 100.0;
    if (t >= beat) { prev = beat; beat += 0.8 + 0.03 * sin(i++ * 0.9) + 0.01 * nd(rng); }
    const double d = t - prev;
    double pulse = prev < 0 ? 0 : (1 - exp(-d / 0.05)) * exp(-d / 0.25);
    double move = 0;
    if (t >= 100 && t < 120) {
      const double m = fmod(t - 100, 60 / rate);
      move = 3 * (1 - exp(-m / 0.05)) * exp(-m / 0.2);
    }
    const double ir = 120000 - 400 * (pulse + move) + 20 * nd(rng);
    if (gate && t >= 101.5 && t < 122) p.blankSample();
    else p.addSample((uint32_t)(ir * 0.75), (uint32_t)ir);
    if (n == 9999) r.hrvBefore = p.rmssd();
    if (n % 100 == 0 && t >= 100 && p.hasHeartRate()) {
      if (fabs(p.heartRate() - 75) > 10) r.wrong++;
      if (t >= 102 && t < 122) r.during++;
      if (t >= 122 && r.recover < 0 && fabs(p.heartRate() - 75) <= 5) r.recover = (int)t - 122;
    }
  }
  r.hrvAfter = p.rmssd();
  return r;
}

int main() {
  int failures = 0, ungatedWrong = 0;
  for (double rate : {95, 110, 125, 140})
    for (unsigned seed = 1; seed <= 5; seed++) {
      const Result a = run(false, rate, seed), b = run(true, rate, seed);
      ungatedWrong += a.wrong;
      const bool ok = b.wrong == 0 && b.during == 0 && b.recover >= 0 && b.recover <= 12 &&
                      fabsf(b.hrvAfter - b.hrvBefore) < 0.3f * b.hrvBefore;
      if (!ok) failures++;
      printf("%s move %3.0f/min: wrong s %d -> %d, back after %d s, HRV %.0f -> %.0f ms (ungated %.0f)\n",
             ok ? "PASS" : "FAIL", rate, a.wrong, b.wrong, b.recover, b.hrvBefore, b.hrvAfter, a.hrvAfter);
    }
  // The scenario must reproduce the problem, or passing proves nothing.
  if (!ungatedWrong) { printf("FAIL movement never misread without the gate\n"); failures++; }
  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
