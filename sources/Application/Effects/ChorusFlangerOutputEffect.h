/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _CHORUS_FLANGER_OUTPUT_EFFECT_H_
#define _CHORUS_FLANGER_OUTPUT_EFFECT_H_

#include "OutputEffect.h"
#include "Services/Audio/AudioConstants.h"

#include <cstdint>

// Stereo modulated-delay send/return chorus / flanger effect with quadrature
// LFO, linear interpolation, and mode-scaled feedback. Outputs wet signal only
// so per-channel send levels control the dry/wet balance in the Mixer.
class ChorusFlangerOutputEffect final : public OutputEffect {
public:
  enum Mode : int {
    ModeChorus = 0,
    ModeFlanger = 1,
    ModeCount = 2,
  };

  static constexpr int MinimumParameterValue = 0;
  static constexpr int MaximumParameterValue = 0xFF;

  static constexpr int DefaultMode = ModeChorus;
  static constexpr int DefaultRate = 0x30;     // ~ 0.25 Hz
  static constexpr int DefaultDepth = 0x60;    // moderate depth
  static constexpr int DefaultFeedback = 0x00; // no feedback

  static constexpr uint32_t kBufferFrameCount = 2048; // ~46.4 ms @ 44.1 kHz
  static constexpr uint32_t kBufferMask = kBufferFrameCount - 1;
  static constexpr size_t kMemorySize =
      static_cast<size_t>(kBufferFrameCount) * sizeof(AudioSample) * 2U;

  ChorusFlangerOutputEffect();

  int32_t GetTailFrameCount() const override;
  void Reset() override;
  void Render(const AudioSample *input, AudioSample *output,
              int samplecount) override;

  int GetMode() const { return mode_.GetInt(); }
  int GetRate() const { return rate_.GetInt(); }
  int GetDepth() const { return depth_.GetInt(); }
  int GetFeedback() const { return feedback_.GetInt(); }

private:
  struct StereoFrame {
    AudioSample left_;
    AudioSample right_;
  };

  static constexpr size_t VariableCount = 4;

  etl::ivector<Variable *> *Variables() override { return &variables_; }
  void ApplyParameters() override;

  etl::vector<Variable *, VariableCount> variables_;
  WatchedVariable mode_;
  WatchedVariable rate_;
  WatchedVariable depth_;
  WatchedVariable feedback_;

  StereoFrame *delayBuffer_ = nullptr;
  uint32_t writeFrame_ = 0;
  float lfoPhase_ = 0.0f;
  float lfoPhaseInc_ = 0.0f;
  float baseDelayFrames_ = 0.0f;
  float depthFrames_ = 0.0f;
  float feedbackGain_ = 0.0f;
  uint16_t feedbackTailRepeatCount_ = 1;
};

static_assert((ChorusFlangerOutputEffect::kBufferFrameCount &
               ChorusFlangerOutputEffect::kBufferMask) == 0,
              "Chorus/Flanger delay buffer size must be a power of 2");

#endif
