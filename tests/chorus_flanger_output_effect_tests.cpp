/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "doctest/doctest.h"

#include "Application/Effects/ChorusFlangerOutputEffect.h"
#include "Application/Model/Project.h"

#include <algorithm>
#include <cmath>
#include <vector>

namespace {

constexpr int kBlockFrames = 256;

void FillImpulse(std::vector<AudioSample> &buf, AudioSample value) {
  std::fill(buf.begin(), buf.end(), 0.0f);
  buf[0] = value;
  buf[1] = value;
}

} // namespace

TEST_CASE("ChorusFlangerOutputEffect returns wet-only delayed stereo output") {
  ChorusFlangerOutputEffect fx;
  fx.FindVariable(FourCC::VarChorusFlangerMode)
      ->SetInt(ChorusFlangerOutputEffect::ModeChorus);
  fx.FindVariable(FourCC::VarChorusFlangerRate)->SetInt(0x80);
  fx.FindVariable(FourCC::VarChorusFlangerDepth)->SetInt(0x80);
  fx.FindVariable(FourCC::VarChorusFlangerFeedback)->SetInt(0x00);
  fx.PrepareRender();
  CHECK(fx.GetTailFrameCount() > 0);

  std::vector<AudioSample> input(kBlockFrames * 2);
  std::vector<AudioSample> output(kBlockFrames * 2, 0.0f);
  int peakFrameL = -1;
  int peakFrameR = -1;
  for (int block = 0; block < 8; ++block) {
    if (block == 0) {
      FillImpulse(input, 0.75f);
    } else {
      std::fill(input.begin(), input.end(), 0.0f);
    }
    fx.Render(input.data(), output.data(), kBlockFrames);
    if (block == 0) {
      // Wet-only: immediate impulse frame should NOT pass dry through.
      CHECK(output[0] == doctest::Approx(0.0f));
      CHECK(output[1] == doctest::Approx(0.0f));
    }
    for (int i = 0; i < kBlockFrames; ++i) {
      if (peakFrameL < 0 && std::fabs(output[i * 2]) > 0.05f) {
        peakFrameL = block * kBlockFrames + i;
      }
      if (peakFrameR < 0 && std::fabs(output[i * 2 + 1]) > 0.05f) {
        peakFrameR = block * kBlockFrames + i;
      }
    }
  }

  CHECK(peakFrameL > 0);
  CHECK(peakFrameR > 0);
  // Quadrature LFO shifts left and right delay times apart.
  CHECK(peakFrameL != peakFrameR);
}

TEST_CASE("ChorusFlangerOutputEffect flanger mode repeats with feedback") {
  ChorusFlangerOutputEffect fx;
  fx.FindVariable(FourCC::VarChorusFlangerMode)
      ->SetInt(ChorusFlangerOutputEffect::ModeFlanger);
  fx.FindVariable(FourCC::VarChorusFlangerRate)->SetInt(0x40);
  fx.FindVariable(FourCC::VarChorusFlangerDepth)->SetInt(0x40);
  fx.FindVariable(FourCC::VarChorusFlangerFeedback)->SetInt(0xC0);
  fx.PrepareRender();

  std::vector<AudioSample> buffer(kBlockFrames * 2);
  int wetPeakCount = 0;
  for (int block = 0; block < 8; ++block) {
    if (block == 0) {
      FillImpulse(buffer, 0.6f);
    } else {
      std::fill(buffer.begin(), buffer.end(), 0.0f);
    }
    fx.Render(buffer.data(), buffer.data(), kBlockFrames);
    for (int i = 0; i < kBlockFrames; ++i) {
      if (std::fabs(buffer[i * 2]) > 0.1f) {
        ++wetPeakCount;
      }
    }
  }

  CHECK(wetPeakCount >= 2);
}

TEST_CASE("ChorusFlangerOutputEffect Reset clears buffered delay audio") {
  ChorusFlangerOutputEffect fx;
  fx.FindVariable(FourCC::VarChorusFlangerMode)
      ->SetInt(ChorusFlangerOutputEffect::ModeFlanger);
  fx.FindVariable(FourCC::VarChorusFlangerDepth)->SetInt(0x00);
  fx.FindVariable(FourCC::VarChorusFlangerFeedback)->SetInt(0x80);
  fx.PrepareRender();

  std::vector<AudioSample> input(kBlockFrames * 2, 0.0f);
  std::vector<AudioSample> output(kBlockFrames * 2, 0.0f);
  FillImpulse(input, 0.8f);
  fx.Render(input.data(), output.data(), kBlockFrames);

  fx.Reset();
  std::fill(input.begin(), input.end(), 0.0f);
  for (int block = 0; block < 4; ++block) {
    fx.Render(input.data(), output.data(), kBlockFrames);
    for (AudioSample sample : output) {
      CHECK(sample == doctest::Approx(0.0f));
    }
  }
}

TEST_CASE("Project mounts chorus/flanger in FX2 with per-channel sends") {
  Project project("chfl-fx2-sends");
  OutputEffect *fx2 = project.GetOutputEffect(kOutputEffectChorusFlangerIndex);
  REQUIRE(fx2 != nullptr);

  Variable *rate = project.FindVariable(FourCC::VarChorusFlangerRate);
  REQUIRE(rate != nullptr);
  CHECK(rate == fx2->FindVariable(FourCC::VarChorusFlangerRate));
  rate->SetInt(0x90);

  Variable *ch1Send = project.FindVariable(FourCC::VarChannel1FX2Send);
  REQUIRE(ch1Send != nullptr);
  ch1Send->SetInt(0x80, true);
  CHECK(project.GetChannelFXSend(0, kOutputEffectChorusFlangerIndex) == 0x80);
  CHECK(project.IsMixRoutingDirty());

  project.Load("chfl-fx2-sends");
  CHECK(rate->GetInt() == ChorusFlangerOutputEffect::DefaultRate);
  CHECK(project.GetChannelFXSend(0, kOutputEffectChorusFlangerIndex) == 0);
}
