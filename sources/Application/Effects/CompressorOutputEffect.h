/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _COMPRESSOR_OUTPUT_EFFECT_H_
#define _COMPRESSOR_OUTPUT_EFFECT_H_

#include "OutputEffect.h"

#include <cstdint>

// Stereo peak-linked master bus compressor with soft knee, attack, release,
// and makeup gain. Transparent (bypassed) when Ratio and Makeup are both 0.
class CompressorOutputEffect final : public OutputEffect {
public:
  static constexpr int MinimumParameterValue = 0;
  static constexpr int MaximumParameterValue = 0xFF;

  static constexpr int DefaultThreshold = 0xC0; // ~ -12 dB
  static constexpr int DefaultRatio = 0x00;     // 1:1 (bypassed)
  static constexpr int DefaultAttack = 0x40;    // ~ 10 ms
  static constexpr int DefaultRelease = 0x60;   // ~ 100 ms
  static constexpr int DefaultMakeup = 0x00;    // 0 dB

  CompressorOutputEffect();

  int32_t GetTailFrameCount() const override { return 0; }
  void Reset() override;
  void Render(const AudioSample *input, AudioSample *output,
              int samplecount) override;

  bool IsBypassed() const { return bypassed_; }
  float GetGainReductionDb() const { return envGainReductionDb_; }

  int GetThreshold() const { return threshold_.GetInt(); }
  int GetRatio() const { return ratio_.GetInt(); }
  int GetAttack() const { return attack_.GetInt(); }
  int GetRelease() const { return release_.GetInt(); }
  int GetMakeup() const { return makeup_.GetInt(); }

private:
  static constexpr size_t VariableCount = 5;

  etl::ivector<Variable *> *Variables() override { return &variables_; }
  void ApplyParameters() override;

  etl::vector<Variable *, VariableCount> variables_;
  WatchedVariable threshold_;
  WatchedVariable ratio_;
  WatchedVariable attack_;
  WatchedVariable release_;
  WatchedVariable makeup_;

  float thresholdDb_ = -12.0f;
  float ratioSlope_ = 0.0f; // 1.0 - (1.0 / ratio)
  float attackCoeff_ = 0.0f;
  float releaseCoeff_ = 0.0f;
  float makeupDb_ = 0.0f;
  float envGainReductionDb_ = 0.0f;
  bool bypassed_ = true;
};

#endif
