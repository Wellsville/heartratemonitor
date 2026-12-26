// Host-side test of the hand-motion detector on synthetic accelerometer data.
// Build and run:  g++ -O2 -std=c++17 -Isrc test/test_motion.cpp -o /tmp/test_motion && /tmp/test_motion
#include "motion.h"
#include <cmath>
#include <cstdio>
#include <random>

static int failures = 0;
static void check(bool ok, const char *what) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok) failures++;
}

constexpr int FS = 50;  // samples/s, as in settings.h

// Feeds `seconds` of samples starting at t (ms); f(ts) gives the extra
// acceleration (g) on top of gravity, which tilts by `tiltDeg` over the span.
// MPU-6050-like noise: ~4 mg RMS per axis after its low-pass filter.
template <typename F>
uint32_t feed(MotionDetector &m, uint32_t t, double seconds, F f, double tiltDeg = 0,
              double noiseMg = 4, unsigned seed = 1) {
  std::mt19937 rng(seed);
  std::normal_distribution<double> nd(0, noiseMg / 1000);
  const int n = (int)(seconds * FS);
  for (int i = 0; i < n; i++) {
    const double ts = (double)i / FS;
    const double a = tiltDeg * M_PI / 180 * ts / seconds;  // slow tilt about x
    double x = 0, y = sin(a), z = cos(a);
    double ex = 0, ey = 0, ez = 0;
    f(ts, ex, ey, ez);
    m.addSample((float)(x + ex + nd(rng)), (float)(y + ey + nd(rng)), (float)(z + ez + nd(rng)), t);
    t += 1000 / FS;
  }
  return t;
}

int main() {
  const auto none = [](double, double &, double &, double &) {};

  {
    MotionDetector m(FS, 30, 10000);
    check(!m.ready() && !m.moving(0), "nothing before data");
    uint32_t t = feed(m, 0, 30, none);
    printf("     still: %.1f mg\n", m.activity());
    check(m.ready() && m.activity() < 15 && !m.moving(t), "hand resting: not moving");
  }
  {
    MotionDetector m(FS, 30, 10000);
    uint32_t t = feed(m, 0, 30, none, /*tiltDeg=*/30);
    printf("     slow 30 deg tilt over 30 s: %.1f mg\n", m.activity());
    check(!m.moving(t), "slow tilt (settling into the couch): not moving");
  }
  {
    MotionDetector m(FS, 30, 10000);
    uint32_t t = feed(m, 0, 10, none);
    t = feed(m, t, 3, [](double ts, double &x, double &, double &) { x = 0.06 * sin(2 * M_PI * 3 * ts); });
    printf("     fidget 0.06 g at 3 Hz: %.1f mg\n", m.activity());
    check(m.moving(t), "fidgeting: moving");
  }
  {
    MotionDetector m(FS, 30, 10000);
    uint32_t t = feed(m, 0, 10, none);
    t = feed(m, t, 4, [](double ts, double &x, double &y, double &) {
      x = 0.4 * sin(2 * M_PI * 1.5 * ts);
      y = 0.2 * cos(2 * M_PI * 1.5 * ts);
    });
    printf("     arm waving: %.1f mg\n", m.activity());
    check(m.activity() > 150 && m.moving(t), "waving arms: moving, high activity");
    // Stops: still counts as moving for the hold time, then clears.
    t = feed(m, t, 5, none, 0, 4, 2);
    check(m.moving(t), "still moving 5 s after stopping (hold)");
    t = feed(m, t, 8, none, 0, 4, 3);
    check(!m.moving(t), "clears after the 10 s hold");
  }
  {
    MotionDetector m(FS, 30, 10000);
    uint32_t t = feed(m, 0, 10, none);
    // Standing up: one ~0.25 g push over about a second.
    t = feed(m, t, 2, [](double ts, double &, double &, double &z) {
      z = ts < 1 ? 0.25 * sin(M_PI * ts) : 0;
    });
    check(m.moving(t), "standing up: moving");
  }

  {
    MotionDetector m(FS, 30, 10000, 200, 2000);
    uint32_t t = feed(m, 0, 10, none);
    t = feed(m, t, 4, [](double ts, double &x, double &, double &) { x = 0.15 * sin(2 * M_PI * 2 * ts); });
    check(m.moving(t) && !m.hard(t), "moderate movement: moving, not hard");
    t = feed(m, t, 4, [](double ts, double &x, double &, double &) { x = 0.6 * sin(2 * M_PI * 2 * ts); });
    check(m.hard(t), "clapping: hard");
    t = feed(m, t, 5, none, 0, 4, 2);
    check(!m.hard(t), "hard clears a few seconds after stopping");
  }

  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
