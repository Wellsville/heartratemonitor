// Host-side test of the beat detector on a synthetic wrist PPG signal.
// Build and run:  g++ -O2 -std=c++17 -Isrc test/test_pulse.cpp src/pulse.cpp -o /tmp/test_pulse && /tmp/test_pulse [noise] [drift] [bump] [rr] [weak]
// bump = height of the secondary (dicrotic) wave vs the pulse (default 0.15);
// rr = mean beat interval in s (default 0.8). E.g. "20 400 0.45 0.9" is a
// strong secondary wave at a slow resting rate, which used to be counted as a
// beat of its own (double heart rate).
// weak = seconds (from t = 100 s) in which every other beat is only 15% of its
// height, as during hand motion: the detector misses those beats, and the long
// intervals used to lock it at half the heart rate. E.g. "20 400 0.15 0.65 10".

#include "pulse.h"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>
// Synthetic PPG: each beat is a dip in reflected IR (systolic upstroke + decay
// + dicrotic bump), on a DC level with respiration drift and noise.
int main(int argc, char** argv) {
  double noiseAmp = argc > 1 ? atof(argv[1]) : 20; double drift = argc > 2 ? atof(argv[2]) : 400;
  double bump = argc > 3 ? atof(argv[3]) : 0.15; double meanRr = argc > 4 ? atof(argv[4]) : 0.8;
  double weak = argc > 5 ? atof(argv[5]) : 0;
  std::mt19937 rng(1); std::normal_distribution<double> nd(0, 1);
  // true RR sequence: 75 bpm (default) with sinusoidal RSA +/- 40 ms and random jitter
  std::vector<double> beats; double t = 0.5;
  for (int i = 0; i < 400; i++) { beats.push_back(t);
    t += meanRr + 0.04 * sin(i * 0.9) + 0.01 * nd(rng); }
  double trueSumSq = 0; int trueN = 0;
  for (size_t i = 2; i < beats.size(); i++) {
    double a = beats[i]-beats[i-1], b = beats[i-1]-beats[i-2];
    trueSumSq += (a-b)*(a-b)*1e6; trueN++; }
  PulseProcessor p; std::vector<double> detected;
  const double trueHr = 60 / meanRr; int hrSeconds = 0, doubledSeconds = 0, halvedSeconds = 0;
  int N = (int)(beats.back() * 100);
  size_t bi = 0;
  for (int n = 0; n < N; n++) {
    double ts = n / 100.0, pulse = 0;
    for (size_t k = (bi > 2 ? bi - 2 : 0); k < beats.size() && beats[k] < ts + 1; k++) {
      double d = ts - beats[k];
      if (d < 0) continue;
      const double h = (k % 2 && beats[k] >= 100 && beats[k] < 100 + weak) ? 0.15 : 1.0;
      pulse += h * ((1 - exp(-d / 0.05)) * exp(-d / 0.25) + bump * exp(-pow((d - 0.45 * meanRr) / 0.06, 2)));
    }
    while (bi < beats.size() && beats[bi] < ts - 2) bi++;
    double ir = 120000 + drift * sin(ts * 2 * M_PI * 0.25) - 400 * pulse + noiseAmp * nd(rng);
    if (n == 30000) { for (int g = 0; g < 50; g++) p.addSample(0, 400000); } // motion spike
    if (n == 20000) p.markGap();
    // Red: half the IR modulation depth (R = 0.5 -> SpO2 97.5).
    double red = 90000 + 0.75 * drift * sin(ts * 2 * M_PI * 0.25) - 150 * pulse + noiseAmp * nd(rng);
    if (p.addSample((uint32_t)red, (uint32_t)ir)) detected.push_back(p.lastRr());
    if (n % 100 == 0 && p.hasHeartRate()) { hrSeconds++; if (p.heartRate() > 1.5 * trueHr) doubledSeconds++;
      if (p.heartRate() < 0.65 * trueHr) halvedSeconds++; }
  }
  printf("drift=%.0f noise=%.0f true beats=%zu accepted RR=%zu\n", drift, noiseAmp, beats.size(), detected.size());
  printf("HR=%.1f (true ~%.0f)  RMSSD=%.1f ms (true %.1f)  hasHrv=%d  quality=%.0f%%\n",
         p.heartRate(), trueHr, p.rmssd(), sqrt(trueSumSq / trueN), p.hasHrv(), 100 * p.hrvQuality());
  printf("Seconds with HR reported at ~2x: %d of %d  doubling resets=%u\n", doubledSeconds, hrSeconds, p.doublingResets());
  printf("Seconds with HR reported at ~1/2: %d of %d  halving resets=%u\n", halvedSeconds, hrSeconds, p.halvingResets());
  float spo2 = 0; bool ok = p.computeSpO2(spo2);
  printf("SpO2 R=%.3f (true 0.500)  SpO2=%.1f valid=%d\n", p.spo2Ratio(), spo2, ok);
}
