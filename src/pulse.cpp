#include "pulse.h"

#include <math.h>
#include <string.h>

// SPO2_A / SPO2_B. Optional so the host test builds without include/.
#if __has_include("settings.h")
#include "settings.h"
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

// Doubling check. A strong secondary (dicrotic) wave about halfway between
// beats can be counted as a beat of its own, typically at slow resting rates
// right after the history restarts, when the refractory period is only
// 300 ms. The doubled rhythm is regular, so the quality gate passes and twice
// the heart rate is published (seen on a viewer at ~66 bpm reading 137 right
// after a calibration reset cleared the history).
// Then the waveform repeats much better after two detected intervals (one
// real heartbeat) than after one (systolic wave vs secondary wave).
constexpr int DOUBLING_WINDOW = 300;      // samples compared (3 s)
constexpr int DOUBLING_STEP = 2;          // every 2nd sample: ~3 Hz low-passed
constexpr int DOUBLING_MAX_LAG = 150;     // real heartbeat <= 1.5 s (HR >= 40)
constexpr int DOUBLING_MAX_MULT = 3;      // check 2 and 3 beats per heartbeat
constexpr float DOUBLING_MIN_CORR = 0.6f; // repeats well after two intervals...
constexpr float DOUBLING_MARGIN = 0.4f;   // ...and much worse after one
constexpr int DOUBLING_CONFIRM = 2;       // consecutive checks before acting
constexpr float DOUBLING_REFRACTORY = 0.75f;  // of the real interval, on restart

// Halving check, the mirror image. If every other heartbeat is missed (weak
// beats during hand motion), the detected interval is two heartbeats. Then the
// refractory period (60% of it) is longer than one heartbeat and blocks every
// real beat in between, so the detector stays locked at half the rate (seen on
// two viewers at ~92 bpm reading ~46 for minutes at a time, 16-28% of a game).
// A false doubling restart on alternating strong/weak beats locks it the same
// way. When locked, the waveform repeats as well after half a detected interval
// (one real heartbeat) as after a whole one; on a real rhythm half an interval
// lands the systolic upstroke on diastole, which correlates poorly.
constexpr float HALVING_MIN_CORR = 0.6f;  // repeats well after half an interval
constexpr int HALVING_MIN_LAG = 30;       // real heartbeat >= 300 ms (<= 200 bpm)
constexpr int HALVING_CONFIRM = 2;        // consecutive checks before acting
constexpr float HALVING_REFRACTORY = 0.6f;    // of the real interval, on restart

constexpr int HR_WINDOW = 8;              // beats averaged for bpm
constexpr uint32_t HR_STALE = 4 * PulseProcessor::FS;  // no beat for 4 s
// Signal-quality gate: only report when the rhythm is believable.
constexpr int QUALITY_MIN_RR = 6;           // accepted intervals needed
constexpr int QUALITY_WINDOW = 10;          // recent beat outcomes examined
constexpr int QUALITY_MIN_ACCEPTED = 7;     // ...of which this many accepted
constexpr float QUALITY_MAX_MAD = 0.10f;    // spread of last 8 R-R vs median
constexpr int HRV_MIN_PAIRS = 20;
constexpr double HRV_MAX_DIFF = 0.2;      // successive-difference artifact limit
constexpr float SPO2_DC_ALPHA = 0.01f;    // DC level for AC/DC (~0.16 Hz)
constexpr int SPO2_MIN_BEATS = 5;         // per-beat ratios needed
#ifndef SPO2_A
#define SPO2_A 110.0f                     // SpO2 = SPO2_A - SPO2_B * R
#endif
#ifndef SPO2_B
#define SPO2_B 25.0f
#endif
}  // namespace

void PulseProcessor::reset() {
  n_ = 0;
  rrHead_ = rrCount_ = freshCount_ = 0;
  ratioHead_ = ratioCount_ = 0;
  lastAcceptIdx_ = 0;
  consecutiveRejects_ = 0;
  accepted_ = 0;
  outcomes_ = 0;
  outcomeCount_ = 0;
  refractoryFloor_ = 0;
  blanked_ = false;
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
  waveCount_ = 0;
  doubledStreak_ = 0;
  halvedStreak_ = 0;
}

void PulseProcessor::blankSample() {
  if (!blanked_) {
    blanked_ = true;
    int32_t left = BLANK_DROP_MS - (int32_t)((n_ - lastAcceptIdx_) * (1000 / FS));
    while (left > 0 && rrCount_ > 0) {
      rrHead_ = (rrHead_ + RR_N - 1) % RR_N;
      rrCount_--;
      left -= rr_[rrHead_];
    }
    freshCount_ = 0;
    outcomes_ = 0;
    outcomeCount_ = 0;
    consecutiveRejects_ = 0;
    refractoryFloor_ = 0;
  }
  n_++;
  markGap();
}

float PulseProcessor::BandPass::process(float x) {
  dc += (x - dc) * DC_ALPHA;
  const float h = x - dc;
  hp += (h - hp) * DC_ALPHA;
  lp1 += (h - hp - lp1) * LP_ALPHA;
  lp2 += (lp1 - lp2) * LP_ALPHA;
  // Slope, like the beat detector: suppresses breathing drift, which would
  // otherwise pull R toward 1.
  const float old = hist[pos];
  hist[pos] = lp2;
  pos = (pos + 1) % SLOPE_SPAN;
  return lp2 - old;
}

void PulseProcessor::startSpo2Interval() {
  sqRed_ = sqIr_ = 0;
  sqN_ = 0;
}

bool PulseProcessor::addSample(uint32_t red, uint32_t ir) {
  const uint32_t acceptedBefore = accepted_;
  blanked_ = false;

  // --- filter ---
  const float x = (float)ir;
  if (!primed_) {
    bpRed_.prime((float)red);
    bpIr_.prime(x);
    dcRed_ = (float)red;
    dcIr_ = x;
    startSpo2Interval();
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
  wave_[n_ & (WAVE_N - 1)] = lp2_;
  if (waveCount_ < WAVE_N) waveCount_++;

  // --- SpO2 accumulation (same filter on both channels) ---
  const float acRed = bpRed_.process((float)red);
  const float acIr = bpIr_.process(x);
  dcRed_ += ((float)red - dcRed_) * SPO2_DC_ALPHA;
  dcIr_ += (x - dcIr_) * SPO2_DC_ALPHA;
  if (n_ >= settleUntil_) {
    sqRed_ += (double)acRed * acRed;
    sqIr_ += (double)acIr * acIr;
    sqN_++;
  }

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
    startSpo2Interval();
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
    if (freshCount_ >= 3) refractory = fmaxf(refractory, medianRecent(5) * REFRACTORY_FRAC * FS / 1000.0f);
    else refractory = fmaxf(refractory, refractoryFloor_);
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
    startSpo2Interval();
    return;
  }
  const float rrMsF = (float)((t - lastBeatT_) * (1000.0 / FS));
  lastBeatT_ = t;
  const uint16_t rr = (uint16_t)lroundf(fminf(rrMsF, 60000.0f));

  bool ok = rr >= RR_MIN_MS && rr <= RR_MAX_MS;
  if (ok && freshCount_ >= 3) {
    const float ref = medianRecent(5);
    ok = fabsf(rr - ref) <= ref * RR_MAX_DEVIATION;
  }

  recordOutcome(ok);
  if (!ok) {
    startSpo2Interval();
    lastAccepted_ = false;
    if (++consecutiveRejects_ >= MAX_CONSECUTIVE_REJECTS) {
      // Probably locked onto a stale rhythm: start the history over.
      rrCount_ = freshCount_ = 0;
      consecutiveRejects_ = 0;
    }
    return;
  }

  consecutiveRejects_ = 0;
  pushRr(rr);
  lastAcceptIdx_ = (uint32_t)t;
  if (freshCount_ >= 3) refractoryFloor_ = 0;  // the median takes over
  checkDoubling();
  checkHalving();

  // One ratio of ratios per clean beat interval. RMS of the band-passed
  // signal stands in for the AC amplitude; with the same filter and pulse
  // shape on both channels the ratio equals the peak-to-peak ratio.
  if (sqN_ > FS / 4 && sqIr_ > 0 && dcRed_ > 0 && dcIr_ > 0) {
    const float r = (float)(sqrt(sqRed_ / sqIr_) * (dcIr_ / dcRed_));
    ratio_[ratioHead_] = r;
    ratioHead_ = (ratioHead_ + 1) % SPO2_N;
    if (ratioCount_ < SPO2_N) ratioCount_++;
  }
  startSpo2Interval();
}

// Pearson correlation of the newest `len` waveform samples with the same span
// `lag` samples earlier.
float PulseProcessor::waveCorr(int lag, int len) const {
  // float, not double: the ESP8266 has no FPU and the waveform is zero-mean.
  float sa = 0, sb = 0, saa = 0, sbb = 0, sab = 0;
  int m = 0;
  for (int i = 0; i < len; i += DOUBLING_STEP, m++) {
    const float a = wave_[(n_ - i) & (WAVE_N - 1)];
    const float b = wave_[(n_ - i - lag) & (WAVE_N - 1)];
    sa += a; sb += b; saa += a * a; sbb += b * b; sab += a * b;
  }
  const float va = saa - sa * sa / m, vb = sbb - sb * sb / m;
  if (va <= 0 || vb <= 0) return 0;
  return (sab - sa * sb / m) / sqrtf(va * vb);
}

void PulseProcessor::checkDoubling() {
  if (freshCount_ < DOUBLING_MAX_MULT + 1) return;
  const int lag1 = (int)lroundf(medianRecent(5) * FS / 1000.0f);
  if (waveCount_ <= DOUBLING_WINDOW + DOUBLING_MAX_LAG) {
    doubledStreak_ = 0;
    return;
  }
  const float c1 = waveCorr(lag1, DOUBLING_WINDOW);
  // Two or three detected intervals together (their sum, which equals the
  // real heartbeat even when the extra beats make them alternate long/short).
  // Only while that is still a plausible heartbeat (<= 1.5 s).
  bool doubled = false;
  int lagK = 0;
  uint32_t sum = 0;
  for (int k = 1; k <= DOUBLING_MAX_MULT && !doubled; k++) {
    sum += rr_[(rrHead_ + RR_N - k) % RR_N];
    if (k < 2) continue;
    lagK = (int)lroundf(sum * (float)FS / 1000.0f);
    if (lagK > DOUBLING_MAX_LAG) break;
    const float ck = waveCorr(lagK, DOUBLING_WINDOW);
    doubled = ck >= DOUBLING_MIN_CORR && ck - c1 >= DOUBLING_MARGIN;
  }
  if (!doubled) {
    doubledStreak_ = 0;
    return;
  }
  if (++doubledStreak_ >= DOUBLING_CONFIRM) {
    // Start the history over, and until it holds 3 intervals block peaks
    // closer than 3/4 of the real heartbeat, so only one wave per beat counts.
    doubledStreak_ = 0;
    rrCount_ = freshCount_ = 0;
    consecutiveRejects_ = 0;
    lastAccepted_ = false;
    refractoryFloor_ = lagK * DOUBLING_REFRACTORY;
    doublingResets_++;
  }
}

void PulseProcessor::checkHalving() {
  // Needs a settled history (not right after a doubling restart, whose
  // refractory floor may itself be what blocks the in-between beats: the next
  // checks then catch it) and a full window of waveform.
  if (freshCount_ < 4) return;
  const int lag1 = (int)lroundf(medianRecent(5) * FS / 1000.0f);
  const int lagH = (lag1 + 1) / 2;
  if (lagH < HALVING_MIN_LAG || waveCount_ <= DOUBLING_WINDOW + lag1) {
    halvedStreak_ = 0;
    return;
  }
  if (waveCorr(lagH, DOUBLING_WINDOW) < HALVING_MIN_CORR) {
    halvedStreak_ = 0;
    return;
  }
  if (++halvedStreak_ >= HALVING_CONFIRM) {
    // Start the history over with a refractory period that fits the real
    // heartbeat, so the beats in between are no longer blocked.
    halvedStreak_ = 0;
    doubledStreak_ = 0;
    rrCount_ = freshCount_ = 0;
    consecutiveRejects_ = 0;
    lastAccepted_ = false;
    refractoryFloor_ = lagH * HALVING_REFRACTORY;
    halvingResets_++;
  }
}

void PulseProcessor::pushRr(uint16_t rr) {
  rr_[rrHead_] = rr;
  paired_[rrHead_] = lastAccepted_ && rrCount_ > 0;
  rrHead_ = (rrHead_ + 1) % RR_N;
  if (rrCount_ < RR_N) rrCount_++;
  if (freshCount_ < RR_N) freshCount_++;
  lastAccepted_ = true;
  accepted_++;
}

float PulseProcessor::medianRecent(int k) const {
  if (k > freshCount_) k = freshCount_;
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
  if (freshCount_ < QUALITY_MIN_RR || (n_ - lastAcceptIdx_) >= HR_STALE) return false;
  // Looked doubled on the last check: hold off until it is confirmed or cleared.
  if (doubledStreak_ > 0) return false;
  if (halvedStreak_ > 0) return false;  // same for half the rate

  // Most recent beats must have passed validation...
  if (outcomeCount_ >= QUALITY_WINDOW) {
    const uint32_t recent = outcomes_ & ((1u << QUALITY_WINDOW) - 1);
    if (__builtin_popcount(recent) < QUALITY_MIN_ACCEPTED) return false;
  }
  // ...and the recent intervals must agree with each other. Noise that
  // happens to land in the valid range is scattered; a real rhythm is not.
  const float med = medianRecent(8);
  const int k = freshCount_ < 8 ? freshCount_ : 8;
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
  const int k = freshCount_ < HR_WINDOW ? freshCount_ : HR_WINDOW;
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

float PulseProcessor::spo2Ratio() const {
  const int k = ratioCount_;
  if (k < SPO2_MIN_BEATS) return 0;
  float v[SPO2_N];
  for (int i = 0; i < k; i++) v[i] = ratio_[i];
  for (int i = 1; i < k; i++) {  // insertion sort
    float key = v[i];
    int j = i - 1;
    while (j >= 0 && v[j] > key) { v[j + 1] = v[j]; j--; }
    v[j + 1] = key;
  }
  return (k % 2) ? v[k / 2] : 0.5f * (v[k / 2 - 1] + v[k / 2]);
}

// Common linear approximation, SpO2 = 110 - 25 R. Not calibrated for this
// sensor and placement, so treat it as rough; with a clip-on oximeter as a
// reference, fit SPO2_A and SPO2_B (settings.h) to the logged R.
bool PulseProcessor::computeSpO2(float &spo2) const {
  if (!hasHeartRate()) return false;
  const float r = spo2Ratio();
  if (r <= 0) return false;
  spo2 = SPO2_A - SPO2_B * r;
  if (spo2 > 100) spo2 = 100;
  return spo2 >= 70;
}
