#pragma once
// Jaw clench gesture detector for the smart helmet.
//
// Inputs: one sample (in g) from the head ADXL345 and one from the chin ADXL345,
// about 400 samples per second. Output: how many clenches the rider did in a row.
//
// How it works:
//   1. Each sensor has its slow part (gravity, head tilt) removed with a baseline filter.
//   2. The size of what is left is smoothed into an "envelope" for each sensor.
//   3. signal = chin envelope - head envelope. Road vibration and bumps hit both sensors,
//      so they cancel. A jaw clench mostly shows on the chin sensor, so it remains.
//   4. A clench starts when signal >= onG and ends when it stays below offG for a short time.
//   5. Clenches that follow each other closely are counted as one gesture. When the rider
//      pauses, the gesture is finished and update() returns the count once.
//
// False-trigger protection: only works when 'active' is true, ignores strong vibration,
// needs a quiet moment before the first clench (so talking never starts a gesture),
// rejects clenches that are too short or too long, and drops sequences with too many clenches.

#include <stdint.h>
#include <math.h>

class JawGesture {
 public:
  struct Config {
    float onG = 0.06f;                  // start of a clench (signal in g)
    float offG = 0.03f;                 // end of a clench
    float headWeight = 1.0f;            // how much of the head envelope is subtracted
    float rideMargin = 0.6f;            // thresholds rise by this much of the head vibration level
    float vetoG = 0.35f;                // head envelope above this = rough road or impact, ignore
    uint32_t minClenchMs = 40;          // shorter than this is a tap or noise
    uint32_t maxClenchMs = 500;         // longer than this is yawning, chewing or talking
    uint32_t releaseMs = 50;            // signal must stay below offG this long to end a clench
    uint32_t minGapMs = 60;             // clenches closer than this are one vibration burst
    uint32_t maxGapMs = 450;            // longest pause inside a gesture
    uint32_t finishMs = 550;            // pause that ends the gesture
    uint32_t quietBeforeMs = 400;       // calm needed before the first clench
    uint8_t maxClenches = 5;            // more than this is not a gesture
    uint32_t settleMs = 1500;           // ignore everything this long after start or reset
  } cfg;

  // head[3] and chin[3] in g, t in ms, active = jaw control allowed right now.
  // Returns 0, or the number of clenches when a gesture has just finished.
  int update(const float* head, const float* chin, uint32_t t, bool active) {
    if (!started_) {
      for (int i = 0; i < 3; i++) { baseH_[i] = head[i]; baseC_[i] = chin[i]; }
      started_ = true;
      lastT_ = t;
      settleUntil_ = t + cfg.settleMs;
      calmSince_ = t;
      aboveOff_ = false;
      calmBefore_ = 0;
    }
    if (t < lastT_) t = lastT_;  // keep time moving forward
    lastT_ = t;

    // 1. remove the slow part (about 1 Hz at 400 Hz sampling)
    const float a = 0.0025f;
    float h2 = 0, c2 = 0;
    for (int i = 0; i < 3; i++) {
      float dh = head[i] - baseH_[i];
      float dc = chin[i] - baseC_[i];
      baseH_[i] += a * dh;
      baseC_[i] += a * dc;
      h2 += dh * dh;
      c2 += dc * dc;
    }
    float magH = sqrtf(h2);
    float magC = sqrtf(c2);

    // 2. envelope: fast attack, slower release
    envH_ += (magH > envH_ ? 0.30f : 0.10f) * (magH - envH_);
    envC_ += (magC > envC_ ? 0.30f : 0.10f) * (magC - envC_);

    // 3. what only the chin sensor feels
    float s = envC_ - cfg.headWeight * envH_;
    if (s < 0) s = 0;
    signal_ = s;
    // On a vibrating road the cancelling is never perfect, so both levels rise a little.
    float onLvl = cfg.onG + cfg.rideMargin * envH_;
    float offLvl = cfg.offG + 0.5f * cfg.rideMargin * envH_;

    if (!active || t < settleUntil_) {
      softReset(t);
      aboveOff_ = false;
      calmSince_ = t;
      return 0;
    }

    // Strong shaking of the head sensor: road, bump or impact. Not a jaw gesture.
    if (envH_ > cfg.vetoG) {
      softReset(t);
      aboveOff_ = false;
      calmSince_ = t;
      return 0;
    }

    // Track how long it was calm before the signal started to rise.
    bool above = s >= offLvl;
    if (above && !aboveOff_) calmBefore_ = t - calmSince_;
    if (!above && aboveOff_) calmSince_ = t;
    aboveOff_ = above;

    // 4. clench state machine
    if (inClench_) {
      if (s >= offLvl) belowSince_ = t;  // still above the off level
      uint32_t dur = t - clenchStart_;
      if (dur > cfg.maxClenchMs) {
        // too long: yawning, chewing or talking. Void the whole gesture and wait for calm.
        softReset(t);
        return 0;
      }
      if (t - belowSince_ >= cfg.releaseMs) {
        inClench_ = false;
        uint32_t len = belowSince_ - clenchStart_;
        if (len >= cfg.minClenchMs) {
          if (count_ > 0 && (clenchStart_ - lastEnd_) < cfg.minGapMs) {
            // bursts too close together: counts as the same clench
          } else if (count_ == 0 && !quietEnough_) {
            // no calm before this one (talking): ignore it
          } else {
            count_++;
            lastEnd_ = belowSince_;
            if (count_ > cfg.maxClenches) { softReset(t); return 0; }
          }
        }
      }
      return 0;
    }

    // not in a clench
    if (s >= onLvl) {
      if (count_ > 0 && (t - lastEnd_) > cfg.maxGapMs) {
        // pause was too long to be part of the sequence: finish the old one first
        int n = count_;
        softReset(t);
        return n;
      }
      quietEnough_ = calmBefore_ >= cfg.quietBeforeMs || count_ > 0;
      inClench_ = true;
      clenchStart_ = t;
      belowSince_ = t;
      return 0;
    }

    if (count_ > 0 && (t - lastEnd_) >= cfg.finishMs) {
      int n = count_;
      count_ = 0;
      return n;
    }
    return 0;
  }

  float signal() const { return signal_; }

  void reset() {
    started_ = false;
    softReset(0);
    envH_ = envC_ = 0;
    signal_ = 0;
  }

 private:
  void softReset(uint32_t) {
    inClench_ = false;
    count_ = 0;
    quietEnough_ = false;
  }

  bool started_ = false;
  float baseH_[3] = {0, 0, 0};
  float baseC_[3] = {0, 0, 0};
  float envH_ = 0, envC_ = 0, signal_ = 0;
  bool inClench_ = false;
  bool quietEnough_ = false;
  int count_ = 0;
  bool aboveOff_ = false;
  uint32_t lastT_ = 0, settleUntil_ = 0, calmSince_ = 0, calmBefore_ = 0;
  uint32_t clenchStart_ = 0, belowSince_ = 0, lastEnd_ = 0;
};
