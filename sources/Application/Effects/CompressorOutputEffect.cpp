/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "CompressorOutputEffect.h"

#include "Services/Audio/AudioConstants.h"
#include "Services/Audio/AudioDriver.h"
#include "System/Console/n_assert.h"
#include "config/MemorySections.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr float kMinThresholdDb = -48.0f;
constexpr float kMaxThresholdDb = 0.0f;
constexpr float kMinRatio = 1.0f;
constexpr float kMaxRatio = 20.0f;
constexpr float kMinAttackSeconds = 0.0001f;  // 0.1 ms
constexpr float kMaxAttackSeconds = 0.200f;   // 200 ms
constexpr float kMinReleaseSeconds = 0.010f;  // 10 ms
constexpr float kMaxReleaseSeconds = 1.000f;  // 1000 ms
constexpr float kMaxMakeupDb = 24.0f;
constexpr float kKneeWidthDb = 6.0f;
constexpr float kHalfKneeDb = kKneeWidthDb * 0.5f;
constexpr float kFloorAmplitude = 1e-6f;
constexpr float kFloorDb = -120.0f;
constexpr float kDbToLnFactor = 0.11512925464970229f; // ln(10) / 20
constexpr float kLnToDbFactor = 8.685889638065035f;   // 20 / ln(10)

int ClampParam(int value) {
  return std::clamp(value, CompressorOutputEffect::MinimumParameterValue,
                    CompressorOutputEffect::MaximumParameterValue);
}

float NormalizeParam(int value) {
  return static_cast<float>(ClampParam(value)) /
         static_cast<float>(CompressorOutputEffect::MaximumParameterValue);
}

float ComputeTimeCoeff(float timeSeconds) {
  const float sampleRate = static_cast<float>(kAudioSampleRateHz);
  const float samples = std::max(1.0f, timeSeconds * sampleRate);
  return std::exp(-1.0f / samples);
}

float MapExponential(float normalized, float minVal, float maxVal) {
  return minVal * std::pow(maxVal / minVal, normalized);
}

} // namespace

CompressorOutputEffect::CompressorOutputEffect()
    : OutputEffect(&variables_),
      threshold_(FourCC::VarCompressorThreshold, DefaultThreshold),
      ratio_(FourCC::VarCompressorRatio, DefaultRatio),
      attack_(FourCC::VarCompressorAttack, DefaultAttack),
      release_(FourCC::VarCompressorRelease, DefaultRelease),
      makeup_(FourCC::VarCompressorMakeup, DefaultMakeup) {
  variables_.push_back(&threshold_);
  variables_.push_back(&ratio_);
  variables_.push_back(&attack_);
  variables_.push_back(&release_);
  variables_.push_back(&makeup_);

  ObserveParameter(threshold_);
  ObserveParameter(ratio_);
  ObserveParameter(attack_);
  ObserveParameter(release_);
  ObserveParameter(makeup_);

  ApplyParameters();
  Reset();
}

void CompressorOutputEffect::ApplyParameters() {
  const int rawRatio = ClampParam(ratio_.GetInt());
  const int rawMakeup = ClampParam(makeup_.GetInt());

  const float normThresh = NormalizeParam(threshold_.GetInt());
  thresholdDb_ = kMinThresholdDb + normThresh * (kMaxThresholdDb - kMinThresholdDb);

  const float normRatio = NormalizeParam(rawRatio);
  const float ratio = kMinRatio + normRatio * (kMaxRatio - kMinRatio);
  ratioSlope_ = 1.0f - (1.0f / ratio);

  const float attackSec = MapExponential(
      NormalizeParam(attack_.GetInt()), kMinAttackSeconds, kMaxAttackSeconds);
  const float releaseSec =
      MapExponential(NormalizeParam(release_.GetInt()), kMinReleaseSeconds,
                     kMaxReleaseSeconds);

  attackCoeff_ = ComputeTimeCoeff(attackSec);
  releaseCoeff_ = ComputeTimeCoeff(releaseSec);

  makeupDb_ = NormalizeParam(rawMakeup) * kMaxMakeupDb;
  bypassed_ = (rawRatio == 0 && rawMakeup == 0);
}

void CompressorOutputEffect::Reset() { envGainReductionDb_ = 0.0f; }

PICOTRACKER_FAST_CODE("compressor_output_effect_render")
void CompressorOutputEffect::Render(const AudioSample *input,
                                    AudioSample *output, int samplecount) {
  NAssert(input != nullptr);
  NAssert(output != nullptr);
  NAssert(samplecount >= 0);
  NAssert(samplecount <= MAX_SAMPLE_COUNT);

  if (samplecount <= 0) {
    return;
  }

  if (bypassed_) {
    envGainReductionDb_ = 0.0f;
    if (output != input) {
      memcpy(output, input,
             static_cast<size_t>(samplecount) * 2U * sizeof(AudioSample));
    }
    return;
  }

  float envGrDb = envGainReductionDb_;
  const float threshDb = thresholdDb_;
  const float slope = ratioSlope_;
  const float att = attackCoeff_;
  const float rel = releaseCoeff_;
  const float oneMinusAtt = 1.0f - att;
  const float oneMinusRel = 1.0f - rel;
  const float makeupDb = makeupDb_;

  for (int i = 0; i < samplecount; ++i) {
    const int idx = i * 2;
    const AudioSample inL = input[idx];
    const AudioSample inR = input[idx + 1];

    const float peak = std::max(std::fabs(inL), std::fabs(inR));
    const float levelDb =
        (peak > kFloorAmplitude) ? (std::log(peak) * kLnToDbFactor) : kFloorDb;

    // Soft-knee gain computer returning gain reduction in dB (<= 0).
    float targetGrDb = 0.0f;
    const float overDb = levelDb - threshDb;
    if (slope > 0.0f) {
      if (overDb >= kHalfKneeDb) {
        targetGrDb = -slope * overDb;
      } else if (overDb > -kHalfKneeDb) {
        const float x = overDb + kHalfKneeDb;
        targetGrDb = -(slope * x * x) / (2.0f * kKneeWidthDb);
      }
    }

    if (targetGrDb < envGrDb) {
      envGrDb = att * envGrDb + oneMinusAtt * targetGrDb;
    } else {
      envGrDb = rel * envGrDb + oneMinusRel * targetGrDb;
    }

    const float totalGainDb = envGrDb + makeupDb;
    const float gain = std::exp(totalGainDb * kDbToLnFactor);

    output[idx] = inL * gain;
    output[idx + 1] = inR * gain;
  }

  envGainReductionDb_ = envGrDb;
}
