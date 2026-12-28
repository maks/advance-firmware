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
#include <limits>

namespace {

constexpr float kMinThresholdDb = -48.0f;
constexpr float kMaxThresholdDb = 0.0f;
constexpr float kMinRatio = 1.0f;
constexpr float kMaxRatio = 20.0f;
constexpr float kMinAttackSeconds = 0.0001f; // 0.1 ms
constexpr float kMaxAttackSeconds = 0.200f;  // 200 ms
constexpr float kMinReleaseSeconds = 0.010f; // 10 ms
constexpr float kMaxReleaseSeconds = 1.000f; // 1000 ms
constexpr float kMaxMakeupDb = 24.0f;
constexpr float kKneeWidthDb = 6.0f;
constexpr float kHalfKneeDb = kKneeWidthDb * 0.5f;
constexpr float kGainReductionFloorDb = -1e-4f;
constexpr float kMaxNegOctaves = 24.0f;
constexpr float kDbToLnFactor = 0.11512925464970229f;   // ln(10) / 20
constexpr float kLog2ToDbFactor = 6.020599913279624f;   // 20 / log2(10)
constexpr float kDbToLog2Factor = 0.16609640474436812f; // log2(10) / 20

constexpr uint32_t kLutBits = 6U;
constexpr uint32_t kLutSize = 1U << kLutBits;
constexpr uint32_t kMantissaShift = 23U - kLutBits;
constexpr uint32_t kMantissaFracMask = (1U << kMantissaShift) - 1U;
constexpr float kMantissaFracScale =
    1.0f / static_cast<float>(1U << kMantissaShift);

// Flash (.rodata) LUTs for branchless IEEE-754 log2(1 + m) and 2^(-f).
// Linear interpolation yields < 0.0003 dB worst-case error with zero libm
// calls in the real-time render loop.
constexpr float kLog2MantissaLut[kLutSize + 1] = {
    0.000000000f, 0.022367813f, 0.044394119f, 0.066089190f, 0.087462841f,
    0.108524457f, 0.129283017f, 0.149747120f, 0.169925001f, 0.189824559f,
    0.209453366f, 0.228818690f, 0.247927513f, 0.266786541f, 0.285402219f,
    0.303780748f, 0.321928095f, 0.339850003f, 0.357552005f, 0.375039431f,
    0.392317423f, 0.409390936f, 0.426264755f, 0.442943496f, 0.459431619f,
    0.475733431f, 0.491853096f, 0.507794640f, 0.523561956f, 0.539158811f,
    0.554588852f, 0.569855608f, 0.584962501f, 0.599912842f, 0.614709844f,
    0.629356620f, 0.643856190f, 0.658211483f, 0.672425342f, 0.686500527f,
    0.700439718f, 0.714245518f, 0.727920455f, 0.741466986f, 0.754887502f,
    0.768184325f, 0.781359714f, 0.794415866f, 0.807354922f, 0.820178962f,
    0.832890014f, 0.845490051f, 0.857980995f, 0.870364720f, 0.882643049f,
    0.894817763f, 0.906890596f, 0.918863237f, 0.930737338f, 0.942514505f,
    0.954196310f, 0.965784285f, 0.977279923f, 0.988684687f, 1.000000000f,
};

constexpr float kExp2NegLut[kLutSize + 1] = {
    1.000000000f, 0.989228013f, 0.978572062f, 0.968030897f, 0.957603281f,
    0.947287991f, 0.937083817f, 0.926989563f, 0.917004043f, 0.907126088f,
    0.897354538f, 0.887688246f, 0.878126080f, 0.868666918f, 0.859309649f,
    0.850053177f, 0.840896415f, 0.831838290f, 0.822877739f, 0.814013711f,
    0.805245166f, 0.796571076f, 0.787990423f, 0.779502200f, 0.771105413f,
    0.762799075f, 0.754582214f, 0.746453864f, 0.738413073f, 0.730458897f,
    0.722590403f, 0.714806669f, 0.707106781f, 0.699489836f, 0.691954941f,
    0.684501211f, 0.677127773f, 0.669833762f, 0.662618322f, 0.655480606f,
    0.648419777f, 0.641435008f, 0.634525479f, 0.627690379f, 0.620928906f,
    0.614240268f, 0.607623680f, 0.601078366f, 0.594603558f, 0.588198496f,
    0.581862429f, 0.575594615f, 0.569394317f, 0.563260809f, 0.557193371f,
    0.551191292f, 0.545253866f, 0.539380399f, 0.533570200f, 0.527822589f,
    0.522136891f, 0.516512440f, 0.510948574f, 0.505444643f, 0.500000000f,
};

inline float FastLog2(float x) {
  uint32_t bits = 0;
  memcpy(&bits, &x, sizeof(bits));
  const int32_t exponent = static_cast<int32_t>((bits >> 23) & 0xFFU) - 127;
  const uint32_t mantissa = bits & 0x7FFFFFU;
  const uint32_t idx = mantissa >> kMantissaShift;
  const float frac =
      static_cast<float>(mantissa & kMantissaFracMask) * kMantissaFracScale;
  return static_cast<float>(exponent) + kLog2MantissaLut[idx] +
         frac * (kLog2MantissaLut[idx + 1U] - kLog2MantissaLut[idx]);
}

// Evaluates 2^x for x <= 0 using integer exponent construction and the LUT.
inline float FastExp2Neg(float x) {
  const float negX = -x;
  if (negX >= kMaxNegOctaves) {
    return 0.0f;
  }
  const uint32_t intPart = static_cast<uint32_t>(negX);
  const float frac = negX - static_cast<float>(intPart);
  const float pos = frac * static_cast<float>(kLutSize);
  const uint32_t idx = static_cast<uint32_t>(pos);
  const float t = pos - static_cast<float>(idx);
  const float fracScale =
      kExp2NegLut[idx] + t * (kExp2NegLut[idx + 1U] - kExp2NegLut[idx]);
  const uint32_t pow2Bits = (127U - intPart) << 23;
  float pow2 = 0.0f;
  memcpy(&pow2, &pow2Bits, sizeof(pow2));
  return pow2 * fracScale;
}

int ClampParam(int value) {
  return std::clamp(value, CompressorOutputEffect::MinimumParameterValue,
                    CompressorOutputEffect::MaximumParameterValue);
}

float NormalizeClamped(int clampedValue) {
  return static_cast<float>(clampedValue) /
         static_cast<float>(CompressorOutputEffect::MaximumParameterValue);
}

float ComputeEnvelopeCoeff(int paramValue, float minSeconds, float maxSeconds) {
  const float normalized = NormalizeClamped(ClampParam(paramValue));
  const float timeSeconds =
      minSeconds * std::pow(maxSeconds / minSeconds, normalized);
  const float samples =
      std::max(1.0f, timeSeconds * static_cast<float>(kAudioSampleRateHz));
  return std::exp(-1.0f / samples);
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

  const float normThresh = NormalizeClamped(ClampParam(threshold_.GetInt()));
  thresholdDb_ =
      kMinThresholdDb + normThresh * (kMaxThresholdDb - kMinThresholdDb);

  const float normRatio = NormalizeClamped(rawRatio);
  const float ratio = kMinRatio * std::pow(kMaxRatio / kMinRatio, normRatio);
  ratioSlope_ = 1.0f - (1.0f / ratio);
  kneeCoeff_ = -ratioSlope_ / (2.0f * kKneeWidthDb);
  kneeStartLinear_ =
      (rawRatio > 0) ? std::exp((thresholdDb_ - kHalfKneeDb) * kDbToLnFactor)
                     : std::numeric_limits<float>::max();

  attackCoeff_ = ComputeEnvelopeCoeff(attack_.GetInt(), kMinAttackSeconds,
                                      kMaxAttackSeconds);
  releaseCoeff_ = ComputeEnvelopeCoeff(release_.GetInt(), kMinReleaseSeconds,
                                       kMaxReleaseSeconds);

  const float makeupDb = NormalizeClamped(rawMakeup) * kMaxMakeupDb;
  makeupGain_ =
      (rawMakeup > 0) ? std::exp(makeupDb * kDbToLnFactor) : kAudioSampleOne;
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
  const float slope = ratioSlope_;
  const float makeupGain = makeupGain_;

  // Fast path when Ratio is 1:1 and any prior gain reduction has finished
  // releasing: apply constant precomputed makeup gain without dynamics math.
  if (slope == 0.0f && envGrDb == 0.0f) {
    const int count = samplecount * 2;
    for (int i = 0; i < count; ++i) {
      output[i] = input[i] * makeupGain;
    }
    return;
  }

  const float threshDb = thresholdDb_;
  const float kneeCoeff = kneeCoeff_;
  const float kneeStartLinear = kneeStartLinear_;
  const float att = attackCoeff_;
  const float rel = releaseCoeff_;
  const float oneMinusAtt = 1.0f - att;
  const float oneMinusRel = 1.0f - rel;

  for (int i = 0; i < samplecount; ++i) {
    const int idx = i * 2;
    const AudioSample inL = input[idx];
    const AudioSample inR = input[idx + 1];

    const float peak = std::max(std::fabs(inL), std::fabs(inR));

    // Soft-knee gain computer returning gain reduction in dB (<= 0).
    // Signals at or below kneeStartLinear produce 0 dB reduction, so skip log2.
    float targetGrDb = 0.0f;
    if (peak > kneeStartLinear) {
      const float levelDb = FastLog2(peak) * kLog2ToDbFactor;
      const float overDb = levelDb - threshDb;
      if (overDb >= kHalfKneeDb) {
        targetGrDb = -slope * overDb;
      } else if (overDb > -kHalfKneeDb) {
        const float x = overDb + kHalfKneeDb;
        targetGrDb = kneeCoeff * x * x;
      }
    }

    if (targetGrDb < envGrDb) {
      envGrDb = att * envGrDb + oneMinusAtt * targetGrDb;
    } else if (envGrDb < 0.0f) {
      envGrDb = rel * envGrDb + oneMinusRel * targetGrDb;
      if (envGrDb > kGainReductionFloorDb) {
        envGrDb = 0.0f;
      }
    }

    const float gain =
        (envGrDb < 0.0f) ? (FastExp2Neg(envGrDb * kDbToLog2Factor) * makeupGain)
                         : makeupGain;

    output[idx] = inL * gain;
    output[idx + 1] = inR * gain;
  }

  envGainReductionDb_ = envGrDb;
}
