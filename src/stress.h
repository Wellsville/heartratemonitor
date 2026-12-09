#pragma once
#include <math.h>

// Per-person stress score from HRV.
//
// Resting RMSSD varies several-fold between people, so a fixed scale says
// more about who is wearing the sensor than how they feel. Instead, the first
// few minutes of valid HRV after the sensor goes on are taken as that viewer's
// resting baseline (median, so a brief spike doesn't skew it). Stress is then
// how far RMSSD has fallen below the baseline:
//
//   RMSSD >= baseline            ->   0
//   RMSSD = (1 - fullDrop) * baseline -> 100   (default: 35% of the baseline)
//
// No Arduino dependencies, so it can be unit-tested on the host.
class StressBaseline {
 public:
  static constexpr int MAX_SAMPLES = 60;

  StressBaseline(int samplesNeeded, float fullDrop)
      : needed_(samplesNeeded < 1 ? 1 : (samplesNeeded > MAX_SAMPLES ? MAX_SAMPLES : samplesNeeded)),
        fullDrop_(fullDrop) {
    reset();
  }

  void reset() {
    count_ = 0;
    baseline_ = 0;
  }

  // Feed one RMSSD reading taken while HRV is valid. Ignored once ready.
  void addSample(float rmssd) {
    if (ready() || rmssd <= 0) return;
    // Insertion into a sorted array keeps the median trivial.
    int i = count_++;
    while (i > 0 && samples_[i - 1] > rmssd) {
      samples_[i] = samples_[i - 1];
      i--;
    }
    samples_[i] = rmssd;
    if (count_ >= needed_) {
      baseline_ = (count_ % 2) ? samples_[count_ / 2]
                               : 0.5f * (samples_[count_ / 2 - 1] + samples_[count_ / 2]);
    }
  }

  // Restore a baseline saved earlier (e.g. from flash after a restart).
  // Ignores values that can't be a real resting RMSSD.
  bool restore(float baseline) {
    if (!(baseline >= 1.0f && baseline <= 500.0f)) return false;  // also rejects NaN
    count_ = needed_;
    baseline_ = baseline;
    return true;
  }

  bool ready() const { return baseline_ > 0; }
  float baseline() const { return baseline_; }
  int progress() const { return ready() ? 100 : (100 * count_) / needed_; }

  int stress(float rmssd) const {
    if (!ready()) return 0;
    const float drop = (baseline_ - rmssd) / baseline_;  // 0 = at baseline
    const int s = (int)lroundf(100.0f * drop / fullDrop_);
    return s < 0 ? 0 : (s > 100 ? 100 : s);
  }

 private:
  const int needed_;
  const float fullDrop_;
  float samples_[MAX_SAMPLES];
  int count_;
  float baseline_;
};
