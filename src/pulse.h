#pragma once
#include <stdint.h>

// Signal processing for a reflective PPG stream (MAX30102) sampled at 100 Hz.
//
// - Band-pass filters the IR channel and detects the steepest point of each
//   systolic upstroke with an adaptive threshold. Times are refined with
//   parabolic interpolation, so R-R intervals are finer than the 10 ms
//   sample period.
// - Validates R-R intervals (physiological range + outlier rejection) before
//   they feed heart rate and HRV.
// - Only intervals from truly consecutive beats are paired for RMSSD, so
//   gaps, rejected beats and data loss never produce fake variability.
// - SpO2 from the ratio of ratios R = (AC/DC red) / (AC/DC IR), measured
//   over each accepted beat interval and median-filtered over recent beats.
//
// No Arduino dependencies, so it can be unit-tested on the host.

class PulseProcessor {
 public:
  static constexpr int FS = 100;            // input sample rate (Hz)
  static constexpr int RR_N = 160;          // R-R history (~2 min at rest)
  static constexpr int SPO2_N = 9;          // per-beat R values kept (median)
  static constexpr int SLOPE_SPAN = 8;      // samples for the slope estimate

  PulseProcessor() { reset(); }

  // Forget everything (contact lost).
  void reset();

  // Samples were lost (FIFO overflow, long stall). Keeps R-R history but
  // restarts the filter and never pairs an interval across the gap.
  void markGap();

  // Feed one sample. Returns true if a new R-R interval was accepted.
  bool addSample(uint32_t red, uint32_t ir);

  bool hasHeartRate() const;           // false when signal quality is poor
  float heartRate() const;              // bpm, mean of recent intervals

  bool hasHrv() const;
  float rmssd() const;                  // ms
  // Fraction (0-1) of the R-R window usable for RMSSD: consecutive accepted
  // beats with no missed/extra beat between them. Low = noisy window.
  float hrvQuality() const;

  // SpO2 (%) from the median R of recent clean beats. Returns false if the
  // signal quality gate fails or too few beats have been measured.
  bool computeSpO2(float &spo2) const;
  // Median ratio of ratios (0 if not enough beats). Logged for calibration.
  float spo2Ratio() const;

  uint16_t lastRr() const { return rrCount_ ? rr_[(rrHead_ + RR_N - 1) % RR_N] : 0; }
  int rrCount() const { return rrCount_; }
  float filtered() const { return y_; }  // for plotting / tuning

 private:
  void onPulseEnd();
  void onBeat(double t);
  void pushRr(uint16_t rr);
  float medianRecent(int k) const;
  int successiveDiffs(double &sumSq) const;
  void recordOutcome(bool accepted);

  uint32_t n_;           // samples since reset
  uint32_t settleUntil_; // ignore beats until filter has settled

  // filter state
  bool primed_;
  float dc_, dc2_, lp1_, lp2_, y_, yPrev_;
  float lpHist_[SLOPE_SPAN];
  int lpPos_;

  // pulse detection state
  float amp_;
  bool inPulse_;
  float pMax_, pPrev_, pNext_;
  uint32_t pMaxIdx_;
  bool needNext_;
  uint32_t lastPeakIdx_;

  // beat timing
  bool haveLastBeat_;
  double lastBeatT_;     // in samples (double: stays exact over days)
  uint32_t lastAcceptIdx_;
  bool lastAccepted_;
  int consecutiveRejects_;
  uint32_t accepted_;     // total accepted intervals
  uint32_t outcomes_;     // bit history of recent beats, 1 = accepted
  int outcomeCount_;

  // R-R history
  uint16_t rr_[RR_N];
  bool paired_[RR_N];    // true if rr_[i] directly follows the previous entry
  int rrHead_, rrCount_;

  // SpO2: identical band-pass on red and IR, so the AC ratio isn't skewed by
  // the filter. Sums of squares are accumulated between accepted beats.
  struct BandPass {
    float dc, hp, lp1, lp2;
    float hist[SLOPE_SPAN];
    int pos;
    void prime(float x) { dc = x; hp = lp1 = lp2 = 0; for (float &v : hist) v = 0; pos = 0; }
    float process(float x);
  };
  void startSpo2Interval();
  BandPass bpRed_, bpIr_;
  float dcRed_, dcIr_;   // slow DC levels for normalisation
  double sqRed_, sqIr_;  // sum of AC^2 over the current beat interval
  int sqN_;
  float ratio_[SPO2_N];
  int ratioHead_, ratioCount_;
};
