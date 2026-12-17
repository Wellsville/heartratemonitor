#pragma once
#include <math.h>
#include <string.h>

// "Reaction" score: how far heart rate is above this viewer's own recent
// level, for spotting in-the-moment responses to the game.
//
// The stress score compares HRV with a resting baseline taken once, so it
// mostly shows how the whole evening differs from that moment (on Dec 13 one
// viewer sat at 50-75% all game, another near 0). This instead compares with
// a rolling reference, the median heart rate of the last REACTION_WINDOW
// readings (default 20 min), so slow drift over the evening (posture, food,
// drinks, a tense game) cancels out and short spikes stand out:
//
//   HR <= reference          ->   0
//   HR = reference + fullRise ->  100
//
// Heart rate reacts within seconds, unlike RMSSD (a 2-minute window).
// It also rises when a viewer stands up or moves (on Dec 13 the biggest peaks
// were at halftime), so not every peak is the game.
// The median ignores the spikes themselves unless they last half the window.
//
// No Arduino dependencies, so it can be unit-tested on the host.
class HrReaction {
 public:
  static constexpr int MAX_SAMPLES = 180;

  HrReaction(int windowSamples, int minSamples, float fullRiseBpm)
      : window_(windowSamples < 1 ? 1 : (windowSamples > MAX_SAMPLES ? MAX_SAMPLES : windowSamples)),
        min_(minSamples < 1 ? 1 : (minSamples > window_ ? window_ : minSamples)),
        fullRise_(fullRiseBpm) {
    reset();
  }

  void reset() {
    count_ = 0;
    head_ = 0;
  }

  // Add one heart-rate reading (one per publish interval, only while heart
  // rate is valid).
  void addSample(float bpm) {
    if (!(bpm > 0)) return;
    hist_[head_] = bpm;
    head_ = (head_ + 1) % window_;
    if (count_ < window_) count_++;
  }

  // Enough history for a meaningful reference.
  bool ready() const { return count_ >= min_; }
  int count() const { return count_; }

  // Median of the stored readings (0 if not ready).
  float reference() const {
    if (!ready()) return 0;
    float v[MAX_SAMPLES];
    memcpy(v, hist_, count_ * sizeof(float));
    for (int i = 1; i < count_; i++) {  // insertion sort, <= 180 values every 10 s
      const float key = v[i];
      int j = i - 1;
      while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; j--; }
      v[j + 1] = key;
    }
    return (count_ % 2) ? v[count_ / 2] : 0.5f * (v[count_ / 2 - 1] + v[count_ / 2]);
  }

  // 0-100 for the given heart rate against the reference.
  int score(float bpm) const {
    if (!ready()) return 0;
    const int s = (int)lroundf(100.0f * (bpm - reference()) / fullRise_);
    return s < 0 ? 0 : (s > 100 ? 100 : s);
  }

 private:
  const int window_;
  const int min_;
  const float fullRise_;
  float hist_[MAX_SAMPLES];
  int head_;
  int count_;
};
