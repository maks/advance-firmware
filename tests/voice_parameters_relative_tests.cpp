/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "doctest/doctest.h"

#include "Application/Instruments/VoiceParameters.h"

namespace {

int32_t ReadField(VoiceParameters &voice, FourCC field) {
  Variable *variable = voice.FindVariable(field);
  REQUIRE(variable != nullptr);
  return variable->GetInt();
}

} // namespace

TEST_CASE("Relative voice edits step by one native unit") {
  VoiceParameters voice;

  REQUIRE(ReadField(voice, FourCC::VoiceFilterCutoff) == 255);
  voice.ApplyMidiRelativeDelta(FourCC::VoiceFilterCutoff, -1);
  CHECK(ReadField(voice, FourCC::VoiceFilterCutoff) == 254);
  voice.ApplyMidiRelativeDelta(FourCC::VoiceFilterCutoff, 1);
  CHECK(ReadField(voice, FourCC::VoiceFilterCutoff) == 255);

  // Pan starts at its midpoint default.
  const int32_t initialPan = ReadField(voice, FourCC::VoicePan);
  voice.ApplyMidiRelativeDelta(FourCC::VoicePan, 3);
  CHECK(ReadField(voice, FourCC::VoicePan) == initialPan + 3);
}

TEST_CASE("Relative voice edits clamp at parameter limits") {
  VoiceParameters voice;

  // Cutoff clamps at the maximum.
  voice.ApplyMidiRelativeDelta(FourCC::VoiceFilterCutoff, 10);
  CHECK(ReadField(voice, FourCC::VoiceFilterCutoff) == 255);

  // Resonance clamps at zero.
  voice.ApplyMidiRelativeDelta(FourCC::VoiceFilterResonance, -10);
  CHECK(ReadField(voice, FourCC::VoiceFilterResonance) == 0);

  // Zero delta never notifies or changes state.
  const int32_t before = ReadField(voice, FourCC::VoiceAmp);
  voice.ApplyMidiRelativeDelta(FourCC::VoiceAmp, 0);
  CHECK(ReadField(voice, FourCC::VoiceAmp) == before);
}

TEST_CASE("Relative voice edits ignore unsupported fields") {
  VoiceParameters voice;

  // Filter type is not an encoder-editable parameter.
  const int32_t before = ReadField(voice, FourCC::VoiceFilterType);
  voice.ApplyMidiRelativeDelta(FourCC::VoiceFilterType, 1);
  CHECK(ReadField(voice, FourCC::VoiceFilterType) == before);

  // Unknown fields are inert.
  voice.ApplyMidiRelativeDelta(static_cast<FourCC>(0x12345678), 1);
}