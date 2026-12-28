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

TEST_CASE("ChorusFlangerOutputEffect defaults to transparent bypass") {
  ChorusFlangerOutputEffect fx;
  fx.Reset();
  fx.PrepareRender();
  CHECK(fx.IsBypassed());

  std::vector<AudioSample> input(kBlockFrames * 2, 0.25f);
  std::vector<AudioSample> output(kBlockFrames * 2, 0.0f);
  fx.Render(input.data(), output.data(), kBlockFrames);

  for (size_t i = 0; i < output.size(); ++i) {
    CHECK(output[i] == doctest::Approx(0.25f));
  }
}

TEST_CASE("ChorusFlangerOutputEffect produces delayed stereo output in chorus mode") {
  ChorusFlangerOutputEffect fx;
  fx.Reset();
  fx.FindVariable(FourCC::VarChorusFlangerMode)
      ->SetInt(ChorusFlangerOutputEffect::ModeChorus);
  fx.FindVariable(FourCC::VarChorusFlangerRate)->SetInt(0x80);
  fx.FindVariable(FourCC::VarChorusFlangerDepth)->SetInt(0x80);
  fx.FindVariable(FourCC::VarChorusFlangerFeedback)->SetInt(0x00);
  fx.FindVariable(FourCC::VarChorusFlangerMix)->SetInt(0xFF); // 100% wet
  fx.PrepareRender();
  CHECK_FALSE(fx.IsBypassed());
  CHECK(fx.GetTailFrameCount() > 0);

  std::vector<AudioSample> buffer(kBlockFrames * 2);
  bool foundWetL = false;
  bool foundWetR = false;
  for (int block = 0; block < 8; ++block) {
    if (block == 0) {
      FillImpulse(buffer, 0.75f);
    } else {
      std::fill(buffer.begin(), buffer.end(), 0.0f);
    }
    fx.Render(buffer.data(), buffer.data(), kBlockFrames);
    for (int i = 0; i < kBlockFrames; ++i) {
      if (std::fabs(buffer[i * 2]) > 0.05f) {
        foundWetL = true;
      }
      if (std::fabs(buffer[i * 2 + 1]) > 0.05f) {
        foundWetR = true;
      }
    }
  }

  CHECK(foundWetL);
  CHECK(foundWetR);
}

TEST_CASE("ChorusFlangerOutputEffect flanger mode repeats with feedback") {
  ChorusFlangerOutputEffect fx;
  fx.Reset();
  fx.FindVariable(FourCC::VarChorusFlangerMode)
      ->SetInt(ChorusFlangerOutputEffect::ModeFlanger);
  fx.FindVariable(FourCC::VarChorusFlangerRate)->SetInt(0x40);
  fx.FindVariable(FourCC::VarChorusFlangerDepth)->SetInt(0x40);
  fx.FindVariable(FourCC::VarChorusFlangerFeedback)->SetInt(0xC0);
  fx.FindVariable(FourCC::VarChorusFlangerMix)->SetInt(0xFF);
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

  // With high feedback, the impulse should repeat multiple times.
  CHECK(wetPeakCount >= 2);
}

TEST_CASE("Project owns and resets master chorus/flanger parameters") {
  Project project("chfl-reset");
  OutputEffect *fx = project.GetChorusFlangerEffect();
  REQUIRE(fx != nullptr);

  Variable *mix = project.FindVariable(FourCC::VarChorusFlangerMix);
  REQUIRE(mix != nullptr);
  CHECK(mix == fx->FindVariable(FourCC::VarChorusFlangerMix));
  mix->SetInt(0xA0);
  CHECK(mix->GetInt() == 0xA0);

  project.Load("chfl-reset");
  CHECK(mix->GetInt() == ChorusFlangerOutputEffect::DefaultMix);
}
