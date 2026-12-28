/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "doctest/doctest.h"

#include "Application/Effects/CompressorOutputEffect.h"
#include "Application/Model/Project.h"

#include <cmath>
#include <vector>

namespace {

constexpr int kBlockFrames = 256;

void FillStereoConstant(std::vector<AudioSample> &buf, AudioSample left,
                        AudioSample right) {
  for (size_t i = 0; i < buf.size(); i += 2) {
    buf[i] = left;
    buf[i + 1] = right;
  }
}

} // namespace

TEST_CASE("CompressorOutputEffect defaults to transparent bypass") {
  CompressorOutputEffect comp;
  comp.PrepareRender();
  CHECK(comp.IsBypassed());

  std::vector<AudioSample> input(kBlockFrames * 2);
  std::vector<AudioSample> output(kBlockFrames * 2, 0.0f);
  FillStereoConstant(input, 0.5f, -0.25f);

  comp.Render(input.data(), output.data(), kBlockFrames);

  for (int i = 0; i < kBlockFrames; ++i) {
    CHECK(output[i * 2] == doctest::Approx(0.5f));
    CHECK(output[i * 2 + 1] == doctest::Approx(-0.25f));
  }
}

TEST_CASE("CompressorOutputEffect reduces loud signals above threshold") {
  CompressorOutputEffect comp;
  comp.FindVariable(FourCC::VarCompressorThreshold)->SetInt(0x40); // low thresh
  comp.FindVariable(FourCC::VarCompressorRatio)->SetInt(0xFF);     // 20:1
  comp.FindVariable(FourCC::VarCompressorAttack)->SetInt(0x00);    // fast
  comp.FindVariable(FourCC::VarCompressorRelease)->SetInt(0x20);
  comp.FindVariable(FourCC::VarCompressorMakeup)->SetInt(0x00);
  comp.PrepareRender();

  std::vector<AudioSample> buffer(kBlockFrames * 2);
  FillStereoConstant(buffer, 0.8f, 0.8f);

  // Process several blocks so the attack envelope settles.
  for (int block = 0; block < 8; ++block) {
    FillStereoConstant(buffer, 0.8f, 0.8f);
    comp.Render(buffer.data(), buffer.data(), kBlockFrames);
  }

  CHECK(comp.GetGainReductionDb() < -6.0f);
  CHECK(std::fabs(buffer[0]) < 0.8f);
  CHECK(buffer[0] == doctest::Approx(buffer[1])); // stereo-linked gain
}

TEST_CASE("CompressorOutputEffect makeup gain boosts quiet signal") {
  CompressorOutputEffect comp;
  comp.FindVariable(FourCC::VarCompressorThreshold)->SetInt(0xFF); // 0 dB
  comp.FindVariable(FourCC::VarCompressorRatio)->SetInt(0x00);     // 1:1
  comp.FindVariable(FourCC::VarCompressorMakeup)->SetInt(0x80);    // ~ +12 dB
  comp.PrepareRender();
  CHECK_FALSE(comp.IsBypassed());

  std::vector<AudioSample> buffer(kBlockFrames * 2);
  FillStereoConstant(buffer, 0.1f, -0.1f);
  comp.Render(buffer.data(), buffer.data(), kBlockFrames);

  CHECK(buffer[0] > 0.35f);
  CHECK(buffer[1] < -0.35f);
}

TEST_CASE("CompressorOutputEffect preserves stereo image on asymmetric input") {
  CompressorOutputEffect comp;
  comp.FindVariable(FourCC::VarCompressorThreshold)->SetInt(0x60);
  comp.FindVariable(FourCC::VarCompressorRatio)->SetInt(0xC0);
  comp.FindVariable(FourCC::VarCompressorAttack)->SetInt(0x00);
  comp.PrepareRender();

  std::vector<AudioSample> buffer(kBlockFrames * 2);
  for (int block = 0; block < 4; ++block) {
    FillStereoConstant(buffer, 0.8f, 0.4f);
    comp.Render(buffer.data(), buffer.data(), kBlockFrames);
  }

  // Left and right should share the exact same attenuation ratio (2:1).
  CHECK(buffer[0] == doctest::Approx(buffer[1] * 2.0f));
}

TEST_CASE("Project owns and resets master compressor parameters") {
  Project project("comp-reset");
  OutputEffect *comp = project.GetCompressorEffect();
  REQUIRE(comp != nullptr);

  Variable *ratio = project.FindVariable(FourCC::VarCompressorRatio);
  REQUIRE(ratio != nullptr);
  CHECK(ratio == comp->FindVariable(FourCC::VarCompressorRatio));
  ratio->SetInt(0x80);
  CHECK(ratio->GetInt() == 0x80);

  project.Load("comp-reset");
  CHECK(ratio->GetInt() == CompressorOutputEffect::DefaultRatio);
}
