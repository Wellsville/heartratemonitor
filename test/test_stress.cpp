// Host-side test of the per-person stress baseline.
// Build and run:  g++ -O2 -std=c++17 -Isrc test/test_stress.cpp -o /tmp/test_stress && /tmp/test_stress
#include <math.h>
#include "stress.h"
#include <cstdio>

static int failures = 0;
static void check(bool ok, const char *what) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok) failures++;
}

int main() {
  StressBaseline b(5, 0.5f);
  check(!b.ready() && b.progress() == 0, "starts uncalibrated");
  check(b.stress(10) == 0, "no stress before calibration");

  const float readings[] = {30, 34, 90 /* brief spike */, 32, 33};
  for (float r : readings) b.addSample(r);
  check(b.ready(), "ready after 5 samples");
  check(b.baseline() == 33, "baseline is the median (spike ignored)");

  b.addSample(5);
  check(b.baseline() == 33, "baseline fixed once ready");

  check(b.stress(40) == 0, "above baseline -> 0");
  check(b.stress(33) == 0, "at baseline -> 0");
  check(b.stress(24.75f) == 50, "25% drop -> 50");
  check(b.stress(16.5f) == 100, "50% drop -> 100");
  check(b.stress(5) == 100, "clamped at 100");

  StressBaseline low(5, 0.5f), high(5, 0.5f);
  for (int i = 0; i < 5; i++) { low.addSample(20); high.addSample(60); }
  check(low.stress(15) == high.stress(45), "same relative drop -> same score for different people");

  b.reset();
  check(!b.ready() && b.progress() == 0, "reset clears baseline");
  b.addSample(30);
  check(b.progress() == 20, "progress 1/5 = 20%");

  StressBaseline r(5, 0.5f);
  check(r.restore(33) && r.ready() && r.progress() == 100, "restore makes it ready");
  check(r.baseline() == 33 && r.stress(16.5f) == 100, "restored baseline scores like a calibrated one");
  r.addSample(10);
  check(r.baseline() == 33, "samples ignored after restore");
  StressBaseline bad(5, 0.5f);
  check(!bad.restore(0) && !bad.restore(-5) && !bad.restore(1e9f) && !bad.restore(NAN) && !bad.ready(),
        "garbage from blank flash rejected");
  r.reset();
  check(!r.ready(), "reset after restore clears it");

  printf(failures ? "\n%d FAILED\n" : "\nall passed\n", failures);
  return failures != 0;
}
