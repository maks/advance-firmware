/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "ChorusFlangerOutputEffect.h"

#include "Services/Audio/AudioDriver.h"
#include "System/Console/n_assert.h"
#include "config/MemorySections.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kTwoPi = 6.28318530717958647692f;
constexpr float kHalfPi = 1.57079632679489661923f;

constexpr float kMinRateHz = 0.05f;
constexpr float kMaxRateHz = 5.0f;

// Chorus: lush modulated delay around 15 ms with up to +-10 ms swing.
constexpr float kChorusBaseDelayMs = 15.0f;
constexpr float kChorusMaxDepthMs = 10.0f;
constexpr float kChorusMaxFeedback = 0.50f;

// Flanger: tight comb delay around 3 ms with up to +-2.5 ms swing.
constexpr float kFlangerBaseDelayMs = 3.0f;
constexpr float kFlangerMaxDepthMs = 2.5f;
constexpr float kFlangerMaxFeedback = 0.90f;

const char *const kModeNames[ChorusFlangerOutputEffect::ModeCount] = {
    "CHORUS",
    "FLANGE",
};

#if defined(ADV) && !defined(HOST_TEST) && !defined(WASM)
__attribute__((aligned(32))) __attribute__((section(".RAM_D2")))
uint8_t gChorusFlangerMemory[ChorusFlangerOutputEffect::kMemorySize];
#else
alignas(32)
    uint8_t gChorusFlangerMemory[ChorusFlangerOutputEffect::kMemorySize];
#endif

int ClampParam(int value) {
  return std::clamp(value, ChorusFlangerOutputEffect::MinimumParameterValue,
                    ChorusFlangerOutputEffect::MaximumParameterValue);
}

float NormalizeParam(int value) {
  return static_cast<float>(ClampParam(value)) /
         static_cast<float>(ChorusFlangerOutputEffect::MaximumParameterValue);
}

float MsToFrames(float ms) {
  return ms * (static_cast<float>(kAudioSampleRateHz) / 1000.0f);
}

AudioSample SoftClamp(AudioSample sample) {
  return std::clamp(sample, kAudioSampleMin, kAudioSampleMax);
}

} // namespace

ChorusFlangerOutputEffect::ChorusFlangerOutputEffect()
    : OutputEffect(&variables_),
      mode_(FourCC::VarChorusFlangerMode, kModeNames, ModeCount, DefaultMode),
      rate_(FourCC::VarChorusFlangerRate, DefaultRate),
      depth_(FourCC::VarChorusFlangerDepth, DefaultDepth),
      feedback_(FourCC::VarChorusFlangerFeedback, DefaultFeedback),
      mix_(FourCC::VarChorusFlangerMix, DefaultMix) {
  delayBuffer_ = reinterpret_cast<StereoFrame *>(gChorusFlangerMemory);

  variables_.push_back(&mode_);
  variables_.push_back(&rate_);
  variables_.push_back(&depth_);
  variables_.push_back(&feedback_);
  variables_.push_back(&mix_);

  ObserveParameter(mode_);
  ObserveParameter(rate_);
  ObserveParameter(depth_);
  ObserveParameter(feedback_);
  ObserveParameter(mix_);

  ApplyParameters();
  Reset();
}

void ChorusFlangerOutputEffect::ApplyParameters() {
  const int rawMix = ClampParam(mix_.GetInt());
  mixWet_ = NormalizeParam(rawMix);
  bypassed_ = (rawMix == 0);

  const float normRate = NormalizeParam(rate_.GetInt());
  const float rateHz = kMinRateHz * std::pow(kMaxRateHz / kMinRateHz, normRate);
  lfoPhaseInc_ = (kTwoPi * rateHz) / static_cast<float>(kAudioSampleRateHz);

  const float normDepth = NormalizeParam(depth_.GetInt());
  const float normFeedback = NormalizeParam(feedback_.GetInt());

  const bool isFlanger = (mode_.GetInt() == ModeFlanger);
  if (isFlanger) {
    baseDelayFrames_ = MsToFrames(kFlangerBaseDelayMs);
    depthFrames_ = MsToFrames(kFlangerMaxDepthMs) * normDepth;
    feedbackGain_ = kFlangerMaxFeedback * normFeedback;
  } else {
    baseDelayFrames_ = MsToFrames(kChorusBaseDelayMs);
    depthFrames_ = MsToFrames(kChorusMaxDepthMs) * normDepth;
    feedbackGain_ = kChorusMaxFeedback * normFeedback;
  }
}

void ChorusFlangerOutputEffect::Reset() {
  if (delayBuffer_ != nullptr) {
    memset(delayBuffer_, 0, kMemorySize);
  }
  writeFrame_ = 0;
  lfoPhase_ = 0.0f;
}

int32_t ChorusFlangerOutputEffect::GetTailFrameCount() const {
  if (bypassed_) {
    return 0;
  }
  return static_cast<int32_t>(baseDelayFrames_ + depthFrames_);
}

PICOTRACKER_FAST_CODE("chorus_flanger_output_effect_render")
void ChorusFlangerOutputEffect::Render(const AudioSample *input,
                                       AudioSample *output, int samplecount) {
  NAssert(delayBuffer_ != nullptr);
  NAssert(input != nullptr);
  NAssert(output != nullptr);
  NAssert(samplecount >= 0);
  NAssert(samplecount <= MAX_SAMPLE_COUNT);

  if (samplecount <= 0) {
    return;
  }

  if (bypassed_) {
    if (output != input) {
      memcpy(output, input,
             static_cast<size_t>(samplecount) * 2U * sizeof(AudioSample));
    }
    return;
  }

  float phase = lfoPhase_;
  const float phaseInc = lfoPhaseInc_;
  const float baseDelay = baseDelayFrames_;
  const float depth = depthFrames_;
  const float feedback = feedbackGain_;
  const float wet = mixWet_;
  const float dry = 1.0f - wet;
  const float maxDelay = static_cast<float>(kBufferFrameCount - 2U);
  uint32_t writeIdx = writeFrame_;

  for (int i = 0; i < samplecount; ++i) {
    const int sampleIdx = i * 2;
    const AudioSample inL = input[sampleIdx];
    const AudioSample inR = input[sampleIdx + 1];

    // Quadrature stereo LFO for wide stereo modulation.
    const float lfoL = std::sin(phase);
    const float lfoR = std::sin(phase + kHalfPi);
    phase += phaseInc;
    if (phase >= kTwoPi) {
      phase -= kTwoPi;
    }

    const float delayL = std::clamp(baseDelay + depth * lfoL, 1.0f, maxDelay);
    const float delayR = std::clamp(baseDelay + depth * lfoR, 1.0f, maxDelay);

    // Linear interpolation read for left channel.
    const float readPosL = static_cast<float>(writeIdx) - delayL;
    const float wrappedL =
        (readPosL < 0.0f) ? (readPosL + kBufferFrameCount) : readPosL;
    const uint32_t idxL0 = static_cast<uint32_t>(wrappedL) & kBufferMask;
    const uint32_t idxL1 = (idxL0 + 1U) & kBufferMask;
    const float fracL = wrappedL - std::floor(wrappedL);
    const AudioSample delayedL =
        delayBuffer_[idxL0].left_ +
        fracL * (delayBuffer_[idxL1].left_ - delayBuffer_[idxL0].left_);

    // Linear interpolation read for right channel.
    const float readPosR = static_cast<float>(writeIdx) - delayR;
    const float wrappedR =
        (readPosR < 0.0f) ? (readPosR + kBufferFrameCount) : readPosR;
    const uint32_t idxR0 = static_cast<uint32_t>(wrappedR) & kBufferMask;
    const uint32_t idxR1 = (idxR0 + 1U) & kBufferMask;
    const float fracR = wrappedR - std::floor(wrappedR);
    const AudioSample delayedR =
        delayBuffer_[idxR0].right_ +
        fracR * (delayBuffer_[idxR1].right_ - delayBuffer_[idxR0].right_);

    delayBuffer_[writeIdx] = {
        .left_ = SoftClamp(inL + delayedL * feedback),
        .right_ = SoftClamp(inR + delayedR * feedback),
    };
    writeIdx = (writeIdx + 1U) & kBufferMask;

    output[sampleIdx] = inL * dry + delayedL * wet;
    output[sampleIdx + 1] = inR * dry + delayedR * wet;
  }

  lfoPhase_ = phase;
  writeFrame_ = writeIdx;
}
