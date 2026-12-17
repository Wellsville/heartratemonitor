// Host-side test of the heart-rate reaction score.
// Build and run:  g++ -O2 -std=c++17 -Isrc test/test_reaction.cpp -o /tmp/test_reaction && /tmp/test_reaction
#include "reaction.h"
#include <cstdio>
#include <initializer_list>

static int failures = 0;
static void check(bool ok, const char *what) {
  printf("%s %s\n", ok ? "PASS" : "FAIL", what);
  if (!ok) failures++;
}

int main() {
  HrReaction r(10, 4, 20);
  check(!r.ready() && r.score(150) == 0, "no score before enough history");
  r.addSample(0);
  r.addSample(-5);
  check(r.count() == 0, "invalid readings ignored");

  for (float hr : {70, 72, 71}) r.addSample(hr);
  check(!r.ready(), "not ready at 3 of 4 readings");
  r.addSample(110);  // a spike
  check(r.ready(), "ready at 4 readings");
  check(r.reference() == 71.5f, "reference is the median (spike barely moves it)");
  check(r.score(71.5f) == 0, "at reference -> 0");
  check(r.score(60) == 0, "below reference -> 0");
  check(r.score(81.5f) == 50, "+10 bpm -> 50");
  check(r.score(91.5f) == 100, "+20 bpm -> 100");
  check(r.score(200) == 100, "clamped at 100");

  // Slow drift over the evening: the reference follows it, so a viewer who
  // settles at a higher rate returns to ~0 instead of staying "reacting".
  HrReaction d(10, 4, 20);
  for (int i = 0; i < 10; i++) d.addSample(80);
  check(d.score(95) == 75, "sudden +15 bpm -> 75");
  for (int i = 0; i < 10; i++) d.addSample(95);
  check(d.reference() == 95 && d.score(95) == 0, "sustained new level becomes the reference");

  // Window is a ring: only the last N readings count.
  HrReaction w(4, 2, 20);
  for (float hr : {100, 100, 100, 100, 60, 60, 60}) w.addSample(hr);
  check(w.count() == 4 && w.reference() == 60, "old readings drop out of the window");

  r.reset();
  check(!r.ready() && r.count() == 0, "reset clears history");

  printf(failures ? "%d FAILED\n" : "all passed\n", failures);
  return failures ? 1 : 0;
}
