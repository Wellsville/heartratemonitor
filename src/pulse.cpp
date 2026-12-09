#include "pulse.h"

#include <math.h>
#include <string.h>

#ifdef ARDUINO
#include "spo2_algorithm.h"
#endif

namespace {
// Filter: two-stage DC removal (EMA, corner ~0.8 Hz), two EMA low-pass stages (~3 Hz),
// then the first difference. Beats are detected on the slope: its peak is the
// steepest point of the systolic upstroke, a sharp timing point that ignores
// slow baseline drift from breathing and small posture shifts.
constexpr float DC_ALPHA = 0.05f;
constexpr float LP_ALPHA = 0.15f;

constexpr int SETTLE_SAMPLES = 150;       // 1.5 s after (re)start
constexpr float THRESH_FRAC = 0.5f;       // fraction of running amplitude
constexpr float MIN_AMP = 1.5f;           // noise floor, ADC counts/sample
constexpr float ARTIFACT_FACTOR = 4.0f;   // pulse > 4x usual = motion
constexpr int REFRACTORY = 30;            // 300 ms -> max 200 bpm
constexpr float REFRACTORY_FRAC = 0.6f;   // ...or 60% of the recent R-R

constexpr uint16_t RR_MIN_MS = 300;       // 200 bpm
constexpr uint16_t RR_MAX_MS = 1500;      // 40 bpm
constexpr float RR_MAX_DEVIATION = 0.3f;  // vs median of recent beats
constexpr int MAX_CONSECUTIVE_REJECTS = 4;

constexpr int HR_WINDOW = 8;              // beats averaged for bpm
constexpr uint32_t HR_STALE = 4 * PulseProcessor::FS;  // no beat for 4 s
// Signal-quality gate: only report when the rhythm is believable.
constexpr int QUALITY_MIN_RR = 6;           // accepted intervals needed
constexpr int QUALITY_WINDOW = 10;          // recent beat outcomes examined
constexpr int QUALITY_MIN_ACCEPTED = 7;     // ...of which this many accepted
constexpr float QUALITY_MAX_MAD = 0.10f;    // spread of last 8 R-R vs median
constexpr int HRV_MIN_PAIRS = 20;
constexpr double HRV_MAX_DIFF = 0.2;      // successive-difference artifact limit
}  // namespace

void PulseProcessor::reset() {
  n_ = 0;
  rrHead_ = rrCount_ = 0;
  decHead_ = decCount_ = 0;
  lastAcceptIdx_ = 0;
  consecutiveRejects_ = 0;
  accepted_ = 0;
  outcomes_ = 0;
  outcomeCount_ = 0;
  markGap();
}

void PulseProcessor::markGap() {
  primed_ = false;
  amp_ = 0;
  settleUntil_ = n_ + SETTLE_SAMPLES;
  inPulse_ = false;
  needNext_ = false;
  haveLastBeat_ = false;
  lastAccepted_ = false;
  lastPeakIdx_ = n_;
  accIr_ = accRed_ = 0;
  accN_ = 0;
  decCount_ = 0;  // SpO2 needs 4 s of contiguous data
}

bool PulseProcessor::addSample(uint32_t red, uint32_t ir) {
  const uint32_t acceptedBefore = accepted_;

  // --- SpO2 decimation ---
  accIr_ += ir;
  accRed_ += red;
  if (++accN_ == 4) {
    irDec_[decHead_] = accIr_ / 4;
    redDec_[decHead_] = accRed_ / 4;
    decHead_ = (decHead_ + 1) % SPO2_N;
    if (decCount_ < SPO2_N) decCount_++;
    accIr_ = accRed_ = 0;
    accN_ = 0;
  }

  // --- filter ---
  const float x = (float)ir;
  if (!primed_) {
    dc_ = x;
    dc2_ = lp1_ = lp2_ = y_ = yPrev_ = 0;
    for (float &v : lpHist_) v = 0;
    lpPos_ = 0;
    primed_ = true;
  }
  dc_ += (x - dc_) * DC_ALPHA;
  // Blood volume rises at systole -> less reflected light, so invert to make
  // each heartbeat a positive peak.
  const float hp1 = dc_ - x;
  dc2_ += (hp1 - dc2_) * DC_ALPHA;
  const float ac = hp1 - dc2_;
  lp1_ += (ac - lp1_) * LP_ALPHA;
  lp2_ += (lp1_ - lp2_) * LP_ALPHA;
  // Slope over SLOPE_SPAN samples: a smoothed differentiator, much less
  // noisy than a single-sample difference.
  const float lpOld = lpHist_[lpPos_];
  lpHist_[lpPos_] = lp2_;
  lpPos_ = (lpPos_ + 1) % SLOPE_SPAN;
  yPrev_ = y_;
  y_ = lp2_ - lpOld;

  // --- amplitude tracking: decay slowly, faster if beats have stopped ---
  amp_ *= (n_ - lastPeakIdx_ > 2 * FS) ? 0.99f : 0.9995f;

  if (n_ < settleUntil_) {
    // Seed the amplitude from the last second of the settling period so the
    // first real beats are not mistaken for artifacts (or noise for beats).
    if (n_ + FS >= settleUntil_ && y_ > amp_) amp_ = y_;
  } else {
    const float thresh = fmaxf(amp_ * THRESH_FRAC, MIN_AMP);

    if (!inPulse_) {
      if (y_ > thresh && yPrev_ <= thresh) {
        inPulse_ = true;
        pMax_ = y_;
        pPrev_ = yPrev_;
        pMaxIdx_ = n_;
        needNext_ = true;
      }
    } else {
      if (needNext_) {
        pNext_ = y_;
        needNext_ = false;
      }
      if (y_ > pMax_) {
        pPrev_ = yPrev_;
        pMax_ = y_;
        pMaxIdx_ = n_;
        needNext_ = true;
      }
      if (y_ < pMax_ * 0.4f) {  // well past the peak: pulse complete
        inPulse_ = false;
        if (!needNext_) onPulseEnd();
      }
    }
  }

  n_++;
  return accepted_ != acceptedBefore;
}

void PulseProcessor::onPulseEnd() {
  // Motion artifact: much larger than the usual pulse. Adapt slowly (in case
  // the signal genuinely got stronger) and break the beat sequence.
  if (amp_ > MIN_AMP && pMax_ > amp_ * ARTIFACT_FACTOR) {
    recordOutcome(false);
    amp_ += (pMax_ - amp_) * 0.1f;
    haveLastBeat_ = false;
    lastAccepted_ = false;
    return;
  }

  // Parabolic interpolation of the peak position.
  double t = (double)pMaxIdx_;
  const float denom = pPrev_ - 2 * pMax_ + pNext_;
  if (denom < 0) {
    float d = 0.5f * (pPrev_ - pNext_) / denom;
    if (d > 0.5f) d = 0.5f;
    if (d < -0.5f) d = -0.5f;
    t += d;
  }

  // Too soon after the previous beat: dicrotic notch or noise.
  if (haveLastBeat_) {
    float refractory = REFRACTORY;
    if (rrCount_ >= 3) refractory = fmaxf(refractory, medianRecent(5) * REFRACTORY_FRAC * FS / 1000.0f);
    if (t - lastBeatT_ < refractory) return;
  }

  amp_ = (amp_ <= 0) ? pMax_ : amp_ * 0.75f + pMax_ * 0.25f;
  lastPeakIdx_ = pMaxIdx_;
  onBeat(t);
}

void PulseProcessor::onBeat(double t) {
  if (!haveLastBeat_) {
    haveLastBeat_ = true;
    lastBeatT_ = t;
    return;
  }
  const float rrMsF = (float)((t - lastBeatT_) * (1000.0 / FS));
  lastBeatT_ = t;
  const uint16_t rr = (uint16_t)lroundf(fminf(rrMsF, 60000.0f));

  bool ok = rr >= RR_MIN_MS && rr <= RR_MAX_MS;
  if (ok && rrCount_ >= 3) {
    const float ref = medianRecent(5);
    ok = fabsf(rr - ref) <= ref * RR_MAX_DEVIATION;
  }

  recordOutcome(ok);
  if (!ok) {
    lastAccepted_ = false;
    if (++consecutiveRejects_ >= MAX_CONSECUTIVE_REJECTS) {
      // Probably locked onto a stale rhythm: start the history over.
      rrCount_ = 0;
      consecutiveRejects_ = 0;
    }
    return;
  }

  consecutiveRejects_ = 0;
  pushRr(rr);
  lastAcceptIdx_ = (uint32_t)t;
}

void PulseProcessor::pushRr(uint16_t rr) {
  rr_[rrHead_] = rr;
  paired_[rrHead_] = lastAccepted_ && rrCount_ > 0;
  rrHead_ = (rrHead_ + 1) % RR_N;
  if (rrCount_ < RR_N) rrCount_++;
  lastAccepted_ = true;
  accepted_++;
}

float PulseProcessor::medianRecent(int k) const {
  if (k > rrCount_) k = rrCount_;
  uint16_t v[8];
  for (int i = 0; i < k; i++) v[i] = rr_[(rrHead_ + RR_N - 1 - i) % RR_N];
  for (int i = 1; i < k; i++) {  // insertion sort, k <= 8
    uint16_t key = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; j--; }
    v[j + 1] = key;
  }
  return (k % 2) ? v[k / 2] : 0.5f * (v[k / 2 - 1] + v[k / 2]);
}

void PulseProcessor::recordOutcome(bool accepted) {
  outcomes_ = (outcomes_ << 1) | (accepted ? 1 : 0);
  if (outcomeCount_ < 32) outcomeCount_++;
}

bool PulseProcessor::hasHeartRate() const {
  if (rrCount_ < QUALITY_MIN_RR || (n_ - lastAcceptIdx_) >= HR_STALE) return false;

  // Most recent beats must have passed validation...
  if (outcomeCount_ >= QUALITY_WINDOW) {
    const uint32_t recent = outcomes_ & ((1u << QUALITY_WINDOW) - 1);
    if (__builtin_popcount(recent) < QUALITY_MIN_ACCEPTED) return false;
  }
  // ...and the recent intervals must agree with each other. Noise that
  // happens to land in the valid range is scattered; a real rhythm is not.
  const float med = medianRecent(8);
  const int k = rrCount_ < 8 ? rrCount_ : 8;
  float dev[8];
  for (int i = 0; i < k; i++) dev[i] = fabsf(rr_[(rrHead_ + RR_N - 1 - i) % RR_N] - med);
  for (int i = 1; i < k; i++) {  // insertion sort
    float key = dev[i];
    int j = i - 1;
    while (j >= 0 && dev[j] > key) { dev[j + 1] = dev[j]; j--; }
    dev[j + 1] = key;
  }
  const float mad = (k % 2) ? dev[k / 2] : 0.5f * (dev[k / 2 - 1] + dev[k / 2]);
  return mad <= med * QUALITY_MAX_MAD;
}

float PulseProcessor::heartRate() const {
  const int k = rrCount_ < HR_WINDOW ? rrCount_ : HR_WINDOW;
  if (k == 0) return 0;
  uint32_t sum = 0;
  for (int i = 0; i < k; i++) sum += rr_[(rrHead_ + RR_N - 1 - i) % RR_N];
  return 60000.0f * k / sum;
}

// Successive differences over the R-R history. Pairs straddling a gap are
// skipped, and so are differences over 20% of the interval: at rest those are
// almost always a missed or extra beat, and one of them can double RMSSD.
int PulseProcessor::successiveDiffs(double &sumSq) const {
  sumSq = 0;
  int pairs = 0;
  for (int i = 0; i + 1 < rrCount_; i++) {
    const int cur = (rrHead_ + RR_N - 1 - i) % RR_N;
    const int prev = (cur + RR_N - 1) % RR_N;
    if (!paired_[cur]) continue;
    const double d = (double)rr_[cur] - (double)rr_[prev];
    if (fabs(d) > rr_[prev] * HRV_MAX_DIFF) continue;
    sumSq += d * d;
    pairs++;
  }
  return pairs;
}

bool PulseProcessor::hasHrv() const {
  double sumSq;
  return hasHeartRate() && successiveDiffs(sumSq) >= HRV_MIN_PAIRS;
}

float PulseProcessor::rmssd() const {
  double sumSq;
  const int pairs = successiveDiffs(sumSq);
  return pairs ? (float)sqrt(sumSq / pairs) : 0;
}

float PulseProcessor::hrvQuality() const {
  if (rrCount_ < 2) return 0;
  double sumSq;
  return (float)successiveDiffs(sumSq) / (rrCount_ - 1);
}

bool PulseProcessor::computeSpO2(int32_t &spo2) {
#ifdef ARDUINO
  if (decCount_ < SPO2_N) return false;
  static uint32_t ir[SPO2_N], red[SPO2_N];
  for (int i = 0; i < SPO2_N; i++) {
    const int idx = (decHead_ + i) % SPO2_N;  // oldest first
    ir[i] = irDec_[idx];
    red[i] = redDec_[idx];
  }
  int8_t valid, hrValid;
  int32_t hr;
  maxim_heart_rate_and_oxygen_saturation(ir, SPO2_N, red, &spo2, &valid, &hr, &hrValid);
  return valid && spo2 >= 70 && spo2 <= 100;
#else
  (void)spo2;
  return false;
#endif
}
