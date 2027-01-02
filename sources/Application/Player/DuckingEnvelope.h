/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2025 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _DUCKING_ENVELOPE_H_
#define _DUCKING_ENVELOPE_H_

#include "Application/Audio/AudioSample.h"
#include "Services/Audio/AudioConstants.h"
#include <stdint.h>

// Note-triggered ducking envelope for one target channel.
//
// A successful new note or retrigger on the configured source channel calls
// Trigger(), which ramps the gain down to (1 - depth) over a short fixed
// attack, then back up to unity over the configured release time. Retriggering
// while the envelope is moving restarts the attack from the current gain, so
// repeated notes never produce clicks.
//
// The envelope is advanced once per stereo frame. Process() applies the gain
// to an interleaved stereo buffer; Advance() only moves the envelope (used
// when the channel is silent, muted, or otherwise not rendered) so that later
// notes do not inherit a stale gain.

class DuckingEnvelope {
public:
  // Short fixed attack time, in milliseconds
  static constexpr float kAttackMs = 2.0f;

  enum class Phase : uint8_t {
    Idle,   // gain is unity; processing can be skipped entirely
    Attack, // ramping down towards (1 - depth)
    Release // ramping back up towards unity
  };

  DuckingEnvelope() { Reset(); }

  void Reset() {
    gain_ = 1.0f;
    phase_ = Phase::Idle;
    targetGain_ = 1.0f;
    attackStep_ = 0.0f;
    releaseStep_ = 0.0f;
  }

  // Start (or restart) a duck. depth01 is the fraction of gain removed, in
  // [0, 1]. releaseMs is the time in milliseconds to return to unity; it is
  // clamped to a sane minimum. The attack always restarts from the current
  // gain so retriggers are click-free.
  void Trigger(float depth01, float releaseMs) {
    if (depth01 < 0.0f) {
      depth01 = 0.0f;
    } else if (depth01 > 1.0f) {
      depth01 = 1.0f;
    }
    if (releaseMs < 1.0f) {
      releaseMs = 1.0f;
    }

    targetGain_ = 1.0f - depth01;
    float attackSamples = kAttackMs * (kAudioSampleRateHz / 1000.0f);
    float releaseSamples = releaseMs * (kAudioSampleRateHz / 1000.0f);
    attackStep_ = (gain_ - targetGain_) / attackSamples;
    releaseStep_ = gain_ / releaseSamples;
    phase_ = Phase::Attack;
  }

  // True while the envelope sits at unity gain and can be bypassed.
  bool IsBypassed() const { return phase_ == Phase::Idle; }

  // Current gain (1.0 when idle).
  float GetGain() const { return gain_; }

  Phase GetPhase() const { return phase_; }

  // Advance the envelope by `count` stereo frames without applying gain.
  // Used when the target channel produces no audio this block.
  void Advance(int count) {
    if (phase_ == Phase::Idle || count <= 0) {
      return;
    }
    for (int i = 0; i < count; i++) {
      Step();
    }
  }

  // Advance the envelope by `count` stereo frames and multiply both channels
  // of the interleaved buffer by the current gain. `count` is the number of
  // frames, so the buffer holds 2 * count samples.
  void Process(AudioSample *buffer, int count) {
    if (phase_ == Phase::Idle || count <= 0) {
      return;
    }
    for (int i = 0; i < count; i++) {
      float gain = Step();
      buffer[2 * i] *= gain;
      buffer[2 * i + 1] *= gain;
    }
  }

private:
  // Move the envelope one frame and return the gain to apply.
  float Step() {
    switch (phase_) {
    case Phase::Attack:
      gain_ -= attackStep_;
      if (gain_ <= targetGain_) {
        gain_ = targetGain_;
        phase_ = Phase::Release;
      }
      break;
    case Phase::Release:
      gain_ += releaseStep_;
      if (gain_ >= 1.0f) {
        gain_ = 1.0f;
        phase_ = Phase::Idle;
      }
      break;
    case Phase::Idle:
      gain_ = 1.0f;
      break;
    }
    return gain_;
  }

  float gain_;
  float targetGain_;
  float attackStep_;
  float releaseStep_;
  Phase phase_;
};

#endif