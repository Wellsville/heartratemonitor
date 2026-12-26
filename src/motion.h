#pragma once
#include <math.h>
#include <stdint.h>

// Hand motion from an accelerometer strapped next to the pulse sensor.
//
// Heart rate rises when a viewer stands up, walks or waves their arms, not
// only when the game is exciting (on Dec 13 the biggest reaction peaks were at
// halftime). Movement also disturbs the optical pulse signal. This tells the
// two apart: it reports how much the hand is moving, and whether it moved
// recently.
//
// Each axis is low-pass filtered (time constant ~1 s) to follow gravity as the
// hand slowly tilts; what is left is motion. Its RMS over each 1 s window is
// the activity level in milli-g. "Moving" = activity above the threshold
// within the last holdMs, so a reaction peak just after someone sits back down
// still counts as movement.
//
// No Arduino dependencies, so it can be unit-tested on the host.
class MotionDetector {
 public:
  // hardMg / hardHoldMs: motion strong enough to make the pulse signal
  // unusable (see hard()). Off by default.
  MotionDetector(int sampleRateHz, float thresholdMg, uint32_t holdMs,
                 float hardMg = 1e9f, uint32_t hardHoldMs = 0)
      : rate_(sampleRateHz < 1 ? 1 : sampleRateHz),
        threshold_(thresholdMg),
        hold_(holdMs),
        hardThreshold_(hardMg),
        hardHold_(hardHoldMs),
        alpha_(1.0f / (sampleRateHz < 1 ? 1 : sampleRateHz)) {  // ~1 s time constant
    reset();
  }

  void reset() {
    primed_ = false;
    n_ = 0;
    winN_ = 0;
    sumSq_ = 0;
    activity_ = -1;
    movedAt_ = 0;
    everMoved_ = false;
    hardAt_ = 0;
    everHard_ = false;
  }

  // One sample, in g, taken at tMs (millis()).
  void addSample(float x, float y, float z, uint32_t tMs) {
    if (!primed_) {
      lx_ = x; ly_ = y; lz_ = z;
      primed_ = true;
    }
    lx_ += (x - lx_) * alpha_;
    ly_ += (y - ly_) * alpha_;
    lz_ += (z - lz_) * alpha_;
    // Let the filter settle on gravity before measuring (2 s).
    if (n_ < 2 * rate_) {
      n_++;
      return;
    }
    const float dx = x - lx_, dy = y - ly_, dz = z - lz_;
    sumSq_ += dx * dx + dy * dy + dz * dz;
    if (++winN_ >= rate_) {
      activity_ = 1000.0f * sqrtf(sumSq_ / winN_);
      if (activity_ > threshold_) {
        movedAt_ = tMs;
        everMoved_ = true;
      }
      if (activity_ > hardThreshold_) {
        hardAt_ = tMs;
        everHard_ = true;
      }
      winN_ = 0;
      sumSq_ = 0;
    }
  }

  // At least one full 1 s window measured.
  bool ready() const { return activity_ >= 0; }
  // Motion over the last full second, in milli-g (0 if not ready).
  float activity() const { return activity_ < 0 ? 0 : activity_; }
  // Moved above the threshold within the hold time.
  bool moving(uint32_t nowMs) const { return everMoved_ && nowMs - movedAt_ < hold_; }
  // Clapping, waving: beats detected now may be hand movements. The hold
  // bridges short dips between claps.
  bool hard(uint32_t nowMs) const { return everHard_ && nowMs - hardAt_ < hardHold_; }

 private:
  const int rate_;
  const float threshold_;
  const uint32_t hold_;
  const float hardThreshold_;
  const uint32_t hardHold_;
  const float alpha_;
  bool primed_;
  float lx_, ly_, lz_;
  int n_, winN_;
  float sumSq_;
  float activity_;
  uint32_t movedAt_;
  bool everMoved_;
  uint32_t hardAt_;
  bool everHard_;
};
