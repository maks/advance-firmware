/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "ChorusFlangerOutputEffect.h"

#include "Externals/braids/dsp.h"
#include "Externals/braids/resources.h"
#include "Services/Audio/AudioDriver.h"
#include "System/Console/n_assert.h"
#include "config/MemorySections.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kMinRateHz = 0.05f;
constexpr float kMaxRateHz = 5.0f;
constexpr float kFeedbackTailThreshold = 0.001f;
constexpr uint32_t kQuadraturePhaseOffset = 1U << 30;
constexpr double kPhaseScale =
    4294967296.0 / static_cast<double>(kAudioSampleRateHz);
constexpr float kInvWavSineScale = 1.0f / 32768.0f;

constexpr float MsToFrames(float ms) {
  return ms * (static_cast<float>(kAudioSampleRateHz) / 1000.0f);
}

// Chorus: lush modulated delay around 15 ms with up to +-10 ms swing.
constexpr float kChorusBaseDelayFrames = MsToFrames(15.0f);
constexpr float kChorusMaxDepthFrames = MsToFrames(10.0f);
constexpr float kChorusMaxFeedback = 0.50f;

// Flanger: tight comb delay around 3 ms with up to +-2.5 ms swing.
constexpr float kFlangerBaseDelayFrames = MsToFrames(3.0f);
constexpr float kFlangerMaxDepthFrames = MsToFrames(2.5f);
constexpr float kFlangerMaxFeedback = 0.90f;

constexpr float kMaxAllowedDelayFrames =
    static_cast<float>(ChorusFlangerOutputEffect::kBufferFrameCount - 2U);
static_assert(kChorusBaseDelayFrames - kChorusMaxDepthFrames >= 1.0f &&
                  kChorusBaseDelayFrames + kChorusMaxDepthFrames <=
                      kMaxAllowedDelayFrames,
              "Chorus delay range must fit within the delay buffer");
static_assert(kFlangerBaseDelayFrames - kFlangerMaxDepthFrames >= 1.0f &&
                  kFlangerBaseDelayFrames + kFlangerMaxDepthFrames <=
                      kMaxAllowedDelayFrames,
              "Flanger delay range must fit within the delay buffer");

const char *const kModeNames[ChorusFlangerOutputEffect::ModeCount] = {
    "CHORUS",
    "FLANGE",
};

#if defined(ADV) && !defined(HOST_TEST) && !defined(WASM)
__attribute__((aligned(32))) __attribute__((section(".RAM_D2")))
uint8_t gChorusFlangerMemory[ChorusFlangerOutputEffect::kInternalMemorySize];
#else
alignas(32) uint8_t
    gChorusFlangerMemory[ChorusFlangerOutputEffect::kInternalMemorySize];
#endif

float NormalizeParam(int value) {
  const int clamped =
      std::clamp(value, ChorusFlangerOutputEffect::MinimumParameterValue,
                 ChorusFlangerOutputEffect::MaximumParameterValue);
  return static_cast<float>(clamped) /
         static_cast<float>(ChorusFlangerOutputEffect::MaximumParameterValue);
}

template <typename Accessor>
inline AudioSample ReadDelayedSample(uint32_t writeIdx, float delayFrames,
                                     Accessor sampleAt) {
  const uint32_t intDelay = static_cast<uint32_t>(delayFrames);
  const float frac = delayFrames - static_cast<float>(intDelay);
  const uint32_t idx0 =
      (writeIdx - intDelay) & ChorusFlangerOutputEffect::kBufferMask;
  const uint32_t idx1 = (idx0 - 1U) & ChorusFlangerOutputEffect::kBufferMask;
  const AudioSample s0 = sampleAt(idx0);
  const AudioSample s1 = sampleAt(idx1);
  return s0 + frac * (s1 - s0);
}

} // namespace

ChorusFlangerOutputEffect::ChorusFlangerOutputEffect()
    : OutputEffect(&variables_),
      mode_(FourCC::VarChorusFlangerMode, kModeNames, ModeCount, DefaultMode),
      rate_(FourCC::VarChorusFlangerRate, DefaultRate),
      depth_(FourCC::VarChorusFlangerDepth, DefaultDepth),
      feedback_(FourCC::VarChorusFlangerFeedback, DefaultFeedback) {
  delayBuffer_ = reinterpret_cast<StereoFrame *>(gChorusFlangerMemory);

  variables_.push_back(&mode_);
  variables_.push_back(&rate_);
  variables_.push_back(&depth_);
  variables_.push_back(&feedback_);

  ObserveParameter(mode_);
  ObserveParameter(rate_);
  ObserveParameter(depth_);
  ObserveParameter(feedback_);

  ApplyParameters();
  Reset();
}

void ChorusFlangerOutputEffect::ApplyParameters() {
  const float normRate = NormalizeParam(rate_.GetInt());
  const float rateHz = kMinRateHz * std::pow(kMaxRateHz / kMinRateHz, normRate);
  lfoPhaseInc_ =
      static_cast<uint32_t>(static_cast<double>(rateHz) * kPhaseScale);

  const float normDepth = NormalizeParam(depth_.GetInt());
  const float normFeedback = NormalizeParam(feedback_.GetInt());

  const bool isFlanger = (mode_.GetInt() == ModeFlanger);
  if (isFlanger) {
    baseDelayFrames_ = kFlangerBaseDelayFrames;
    depthFrames_ = kFlangerMaxDepthFrames * normDepth;
    feedbackGain_ = kFlangerMaxFeedback * normFeedback;
  } else {
    baseDelayFrames_ = kChorusBaseDelayFrames;
    depthFrames_ = kChorusMaxDepthFrames * normDepth;
    feedbackGain_ = kChorusMaxFeedback * normFeedback;
  }

  uint16_t feedbackTailRepeatCount = 1;
  if (feedbackGain_ > kAudioSampleZero) {
    float level = feedbackGain_;
    while (level >= kFeedbackTailThreshold && feedbackTailRepeatCount < 128) {
      ++feedbackTailRepeatCount;
      level *= feedbackGain_;
    }
  }
  const uint32_t maxDelayFrames =
      static_cast<uint32_t>(std::ceil(baseDelayFrames_ + depthFrames_)) + 2U;
  tailFrameCount_ =
      static_cast<int32_t>(maxDelayFrames * feedbackTailRepeatCount);
}

void ChorusFlangerOutputEffect::Reset() {
  if (delayBuffer_ != nullptr) {
    memset(delayBuffer_, 0, kInternalMemorySize);
  }
  writeFrame_ = 0;
  lfoPhase_ = 0;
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

  StereoFrame *const delayBuf = delayBuffer_;
  uint32_t phase = lfoPhase_;
  const uint32_t phaseInc = lfoPhaseInc_;
  const float baseDelay = baseDelayFrames_;
  const float depthScale = depthFrames_ * kInvWavSineScale;
  const float feedback = feedbackGain_;
  uint32_t writeIdx = writeFrame_;

  auto leftAt = [delayBuf](uint32_t idx) { return delayBuf[idx].left_; };
  auto rightAt = [delayBuf](uint32_t idx) { return delayBuf[idx].right_; };

  for (int i = 0; i < samplecount; ++i) {
    const int sampleIdx = i * 2;
    const AudioSample inL = input[sampleIdx];
    const AudioSample inR = input[sampleIdx + 1];

    // Quadrature stereo LFO from the shared braids sine wavetable.
    const float delayL =
        baseDelay + depthScale * static_cast<float>(braids::Interpolate824(
                                     braids::wav_sine, phase));
    const float delayR =
        baseDelay +
        depthScale * static_cast<float>(braids::Interpolate824(
                         braids::wav_sine, phase + kQuadraturePhaseOffset));
    phase += phaseInc;

    const AudioSample delayedL = ReadDelayedSample(writeIdx, delayL, leftAt);
    const AudioSample delayedR = ReadDelayedSample(writeIdx, delayR, rightAt);

    if (feedback > kAudioSampleZero) {
      delayBuf[writeIdx] = {
          .left_ = std::clamp(inL + delayedL * feedback, kAudioSampleMin,
                              kAudioSampleMax),
          .right_ = std::clamp(inR + delayedR * feedback, kAudioSampleMin,
                               kAudioSampleMax),
      };
    } else {
      delayBuf[writeIdx] = {
          .left_ = inL,
          .right_ = inR,
      };
    }
    writeIdx = (writeIdx + 1U) & kBufferMask;

    // Wet-only return: dry signal stays on the channel bus.
    output[sampleIdx] = delayedL;
    output[sampleIdx + 1] = delayedR;
  }

  lfoPhase_ = phase;
  writeFrame_ = writeIdx;
}
