/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2025 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

// Note-triggered ducking: envelope behaviour, source/target mapping,
// project persistence, and wet/dry routing order.

#include "Application/Instruments/I_Instrument.h"
#include "Application/Model/Project.h"
#include "Application/Persistency/PersistencyDocument.h"
#include "Application/Player/DuckingEnvelope.h"
#include "Application/Player/PlayerChannelWetDry.h"
#include "Application/Player/PlayerDucking.h"
#include "boundary_test_utils.h"
#include "doctest/doctest.h"

#include "Externals/TinyXML2/tinyxml2.h"
#include <cstring>

namespace {

// Minimal instrument: PlayerDucking::ResolveTargets only needs to know that
// a note actually started with an instrument; tied notes and a missing
// instrument are rejected before any instrument state is read.
class StubInstrument : public I_Instrument {
public:
  StubInstrument() : I_Instrument(&vars_) {}

  bool Init() override { return true; }
  bool Start(int channel, unsigned char note, InstrumentStartMode mode) {
    (void)channel;
    (void)note;
    (void)mode;
    return true;
  }
  void Stop(int channel) override { (void)channel; }
  void OnStart() override {}
  bool IsInitialized() override { return true; }
  bool IsEmpty() override { return true; }
  InstrumentType GetType() override { return IT_SAMPLE; }
  void ProcessCommand(int channel, TrackerCommand cc, ushort value) override {
    (void)channel;
    (void)cc;
    (void)value;
  }
  int GetTable() override { return -1; }
  bool GetTableAutomation() override { return false; }
  void GetTableState(TableSaveState &state) override { (void)state; }
  void SetTableState(TableSaveState &state) override { (void)state; }
  etl::ivector<Variable *> *Variables() override { return &vars_; }

private:
  etl::vector<Variable *, 1> vars_;
};

bool loadProjectNode(PersistencyDocument &doc, const char *path) {
  if (!doc.Load(path)) {
    return false;
  }
  if (!doc.FirstChild() || strcmp(doc.ElemName(), "PICOTRACKER")) {
    return false;
  }
  if (!doc.FirstChild() || strcmp(doc.ElemName(), "PROJECT")) {
    return false;
  }
  return true;
}

// Attack length of the envelope in stereo frames: 2 ms at the audio rate,
// rounded up so the ramp is guaranteed complete.
constexpr int kAttackFrames = static_cast<int>(DuckingEnvelope::kAttackMs *
                                               (kAudioSampleRateHz / 1000.0f)) +
                              1;

} // namespace

TEST_CASE("DuckingEnvelope starts idle and bypassed") {
  DuckingEnvelope env;
  CHECK(env.IsBypassed());
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Idle);
  CHECK(env.GetGain() == doctest::Approx(1.0f));

  AudioSample buffer[6] = {1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f};
  env.Process(buffer, 3);
  env.Advance(10);

  // The idle envelope never touches the buffer and stays idle
  CHECK(buffer[0] == doctest::Approx(1.0f));
  CHECK(buffer[5] == doctest::Approx(6.0f));
  CHECK(env.IsBypassed());
}

TEST_CASE("DuckingEnvelope ramps down over the attack then releases to unity") {
  DuckingEnvelope env;
  env.Trigger(0.5f, 100.0f);
  CHECK_FALSE(env.IsBypassed());
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Attack);

  // Monotonic decrease through the attack
  float previous = env.GetGain();
  for (int i = 0; i < 4; ++i) {
    env.Advance(20);
    const float gain = env.GetGain();
    CHECK(gain < previous);
    previous = gain;
  }
  // 80 frames in, still attacking toward 0.5
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Attack);
  CHECK(env.GetGain() > 0.5f);

  // Completing the 2 ms attack lands exactly on the duck floor
  env.Advance(kAttackFrames - 80);
  CHECK(env.GetGain() == doctest::Approx(0.5f));
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Release);

  // Release climbs back towards unity
  env.Advance(1000);
  CHECK(env.GetGain() > 0.5f);
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Release);

  // ...and the envelope goes idle once unity is reached
  env.Advance(3500);
  CHECK(env.GetGain() == doctest::Approx(1.0f));
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Idle);
  CHECK(env.IsBypassed());
}

TEST_CASE("DuckingEnvelope Process scales both interleaved channels") {
  constexpr int kFrames = 89; // one full attack at depth 0.5
  AudioSample buffer[2 * kFrames];
  for (int i = 0; i < 2 * kFrames; ++i) {
    buffer[i] = 1.0f;
  }

  DuckingEnvelope env;
  env.Trigger(0.5f, 100.0f);
  env.Process(buffer, kFrames);

  // Mid-attack both channels carry the same gain
  CHECK(buffer[88] == doctest::Approx(buffer[89]));
  CHECK(buffer[88] < 1.0f);
  CHECK(buffer[88] > 0.5f);

  // The final attack frame lands exactly on the duck floor
  CHECK(buffer[2 * (kFrames - 1)] == doctest::Approx(0.5f));
  CHECK(buffer[2 * (kFrames - 1) + 1] == doctest::Approx(0.5f));
}

TEST_CASE("DuckingEnvelope retrigger resumes from the current gain") {
  DuckingEnvelope env;
  env.Trigger(1.0f, 100.0f);
  env.Advance(40); // mid-attack
  const float midAttack = env.GetGain();
  CHECK(midAttack < 1.0f);
  CHECK(midAttack > 0.5f);

  // A deeper retrigger restarts the attack from the current gain
  env.Trigger(0.75f, 100.0f);
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Attack);
  env.Advance(1);
  const float afterRetrigger = env.GetGain();
  CHECK(afterRetrigger < midAttack);
  CHECK(afterRetrigger > midAttack - 0.05f); // no jump

  // ...and still reaches the new target
  env.Advance(kAttackFrames - 1); // one frame already consumed above
  CHECK(env.GetGain() == doctest::Approx(0.25f));

  // Retrigger during release also ramps down from the current gain
  env.Reset();
  env.Trigger(1.0f, 100.0f);
  env.Advance(kAttackFrames + 2000); // mid-release: gain ~0.45 and climbing
  const float climbing = env.GetGain();
  CHECK(climbing > 0.3f);
  CHECK(climbing < 0.6f);
  env.Trigger(0.75f, 100.0f); // target 0.25: ramps back down from here
  CHECK(env.GetPhase() == DuckingEnvelope::Phase::Attack);
  env.Advance(1);
  CHECK(env.GetGain() < climbing);
}

TEST_CASE("DuckingEnvelope Trigger clamps depth and release") {
  DuckingEnvelope env;

  // Depth above 1 clamps to full silence
  env.Trigger(2.0f, 100.0f);
  env.Advance(kAttackFrames);
  CHECK(env.GetGain() == doctest::Approx(0.0f));
  env.Reset();

  // Negative depth clamps to no duck at all
  env.Trigger(-1.0f, 100.0f);
  env.Advance(2);
  CHECK(env.GetGain() == doctest::Approx(1.0f));
  CHECK(env.IsBypassed());
  env.Reset();

  // Release below the 1 ms floor is clamped, not honoured literally
  env.Trigger(0.5f, 0.0f);
  env.Advance(kAttackFrames + 45); // 1 ms floor = 44.1 frames
  CHECK(env.GetGain() == doctest::Approx(1.0f));
  CHECK(env.IsBypassed());
}

TEST_CASE("DuckingEnvelope Reset returns to unity immediately") {
  DuckingEnvelope env;
  env.Trigger(1.0f, 500.0f);
  env.Advance(30);
  CHECK_FALSE(env.IsBypassed());

  env.Reset();
  CHECK(env.IsBypassed());
  CHECK(env.GetGain() == doctest::Approx(1.0f));

  AudioSample buffer[2] = {0.25f, 0.75f};
  env.Process(buffer, 1);
  CHECK(buffer[0] == doctest::Approx(0.25f));
  CHECK(buffer[1] == doctest::Approx(0.75f));
}
TEST_CASE("ResolveTargets maps configured duck sources to targets") {
  Project project("duck-map");
  StubInstrument instrument;

  // Channel 2 (index 1) ducks when channel 1 (index 0) plays, with its own
  // depth and release; channel 6 (index 5) also listens to channel 1.
  project.FindVariable(FourCC::VarChannel2DuckSource)->SetInt(1);
  project.FindVariable(FourCC::VarChannel2DuckDepth)->SetInt(70);
  project.FindVariable(FourCC::VarChannel2DuckRelease)->SetInt(25);
  project.FindVariable(FourCC::VarChannel6DuckSource)->SetInt(1);
  project.FindVariable(FourCC::VarChannel6DuckDepth)->SetInt(30);
  project.FindVariable(FourCC::VarChannel6DuckRelease)->SetInt(50);

  int targets[SONG_CHANNEL_COUNT];
  int depths[SONG_CHANNEL_COUNT];
  int releases[SONG_CHANNEL_COUNT];

  int count = PlayerDucking::ResolveTargets(project, &instrument, 0,
                                            InstrumentStartMode::NewNote,
                                            targets, depths, releases);
  REQUIRE(count == 2);
  CHECK(targets[0] == 1);
  CHECK(depths[0] == 70);
  CHECK(releases[0] == 250);
  CHECK(targets[1] == 5);
  CHECK(depths[1] == 30);
  CHECK(releases[1] == 500);

  // A note on any other channel ducks nothing
  count = PlayerDucking::ResolveTargets(project, &instrument, 2,
                                        InstrumentStartMode::NewNote, targets,
                                        depths, releases);
  CHECK(count == 0);
}

TEST_CASE("ResolveTargets ignores tied notes and missing instruments") {
  Project project("duck-modes");
  StubInstrument instrument;
  project.FindVariable(FourCC::VarChannel2DuckSource)->SetInt(1);

  int targets[SONG_CHANNEL_COUNT];
  int depths[SONG_CHANNEL_COUNT];
  int releases[SONG_CHANNEL_COUNT];

  // Tied notes continue the previous note and must not retrigger ducking
  CHECK(PlayerDucking::ResolveTargets(project, &instrument, 0,
                                      InstrumentStartMode::TiedNote, targets,
                                      depths, releases) == 0);
  // Without an instrument no note actually started
  CHECK(PlayerDucking::ResolveTargets(project, nullptr, 0,
                                      InstrumentStartMode::NewNote, targets,
                                      depths, releases) == 0);
  // A retrigger (IRT) is a fresh note and does duck
  CHECK(PlayerDucking::ResolveTargets(project, &instrument, 0,
                                      InstrumentStartMode::Retrigger, targets,
                                      depths, releases) == 1);
}

TEST_CASE("Duck source accessors reject self-routing and invalid values") {
  Project project("duck-guard");

  // Channel 1 (index 0) pointing at itself is rejected
  project.FindVariable(FourCC::VarChannel1DuckSource)->SetInt(1);
  CHECK(project.GetDuckSource(0) == 0);

  // Sources beyond the channel count are rejected
  project.FindVariable(FourCC::VarChannel3DuckSource)->SetInt(9);
  CHECK(project.GetDuckSource(2) == 0);

  // Negative sources are rejected
  project.FindVariable(FourCC::VarChannel4DuckSource)->SetInt(-3);
  CHECK(project.GetDuckSource(3) == 0);

  // Out-of-range channel indices are rejected
  CHECK(project.GetDuckSource(-1) == 0);
  CHECK(project.GetDuckSource(SONG_CHANNEL_COUNT) == 0);

  // A valid cross-routing still resolves
  project.FindVariable(FourCC::VarChannel4DuckSource)->SetInt(1);
  CHECK(project.GetDuckSource(3) == 1);
}

TEST_CASE("Ducking parameters default to off with preloaded shape") {
  Project project("duck-defaults");
  for (int channel = 0; channel < SONG_CHANNEL_COUNT; ++channel) {
    CHECK(project.GetDuckSource(channel) == 0);
    CHECK(project.GetDuckDepth(channel) == 50);
    CHECK(project.GetDuckRelease(channel) == 10);
  }
}

TEST_CASE("Project load resets ducking parameters") {
  Project project("duck-reset");
  project.FindVariable(FourCC::VarChannel2DuckSource)->SetInt(1);
  project.FindVariable(FourCC::VarChannel2DuckDepth)->SetInt(90);
  project.FindVariable(FourCC::VarChannel2DuckRelease)->SetInt(90);

  project.Load("duck-reset");

  CHECK(project.GetDuckSource(1) == 0);
  CHECK(project.GetDuckDepth(1) == 50);
  CHECK(project.GetDuckRelease(1) == 10);
}

TEST_CASE("Ducking parameters round-trip and clamp through project XML") {
  BoundaryTestEnvironment env;
  env.fs.AddFile(
      "/duck-invalid.xml",
      "<PICOTRACKER><PROJECT VERSION=\"test\">\n"
      "<PARAMETER NAME=\"ducksrc2\" VALUE=\"2\"/>\n"    // self-routing on ch 2
      "<PARAMETER NAME=\"ducksrc3\" VALUE=\"2\"/>\n"    // ch 3 listens to ch 2
      "<PARAMETER NAME=\"ducksrc4\" VALUE=\"99\"/>\n"   // out of range -> 8
      "<PARAMETER NAME=\"duckdep1\" VALUE=\"-5\"/>\n"   // -> 0
      "<PARAMETER NAME=\"duckdep2\" VALUE=\"150\"/>\n"  // -> 100
      "<PARAMETER NAME=\"duckrel1\" VALUE=\"2000\"/>\n" // -> 100 (10ms units)
      "<PARAMETER NAME=\"duckrel2\" VALUE=\"-1\"/>\n"   // -> 0
      "</PROJECT></PICOTRACKER>");

  Project project("duck-restore");
  PersistencyDocument doc;
  REQUIRE(loadProjectNode(doc, "/duck-invalid.xml"));
  project.RestoreContent(&doc);
  REQUIRE_FALSE(doc.HadError());

  CHECK(project.GetDuckSource(1) == 0); // self-routing rejected
  CHECK(project.GetDuckSource(2) == 2); // valid cross-routing
  CHECK(project.GetDuckSource(3) == 8); // clamped to the last channel
  CHECK(project.GetDuckDepth(0) == 0);
  CHECK(project.GetDuckDepth(1) == 100);
  CHECK(project.GetDuckRelease(0) == 100);
  CHECK(project.GetDuckRelease(1) == 0);

  // Values are clamped on store, not just on read
  CHECK(project.FindVariable(FourCC::VarChannel2DuckDepth)->GetInt() == 100);
  CHECK(project.FindVariable(FourCC::VarChannel1DuckRelease)->GetInt() == 100);
}

TEST_CASE("Ducking parameters survive a project save and reload") {
  BoundaryTestEnvironment env;

  Project saved("duck-save");
  saved.FindVariable(FourCC::VarChannel3DuckSource)->SetInt(2);
  saved.FindVariable(FourCC::VarChannel3DuckDepth)->SetInt(75);
  saved.FindVariable(FourCC::VarChannel3DuckRelease)->SetInt(30);

  {
    auto file = env.fs.Open("/duck-save.xml", "w");
    REQUIRE(file);
    tinyxml2::XMLPrinter printer(file.get());
    printer.OpenElement("PICOTRACKER");
    printer.OpenElement("PROJECT");
    saved.SaveContent(&printer);
    printer.CloseElement();
    printer.CloseElement();
    file.reset();
  }

  Project restored("duck-save");
  PersistencyDocument doc;
  REQUIRE(loadProjectNode(doc, "/duck-save.xml"));
  restored.RestoreContent(&doc);
  REQUIRE_FALSE(doc.HadError());

  CHECK(restored.GetDuckSource(2) == 2);
  CHECK(restored.GetDuckDepth(2) == 75);
  CHECK(restored.GetDuckRelease(2) == 30);

  // Untouched channels keep the defaults
  CHECK(restored.GetDuckSource(0) == 0);
  CHECK(restored.GetDuckDepth(0) == 50);
  CHECK(restored.GetDuckRelease(0) == 10);
}

TEST_CASE("Duck gain applies to dry output and FX sends alike") {
  // Mirrors PlayerChannel::Render: the envelope ducks the rendered buffer
  // before wet/dry routing, so the dry path and every FX send read the
  // ducked signal.
  constexpr int kFrames = 60;
  AudioSample buffer[2 * kFrames];
  AudioSample send0[2 * kFrames] = {};
  AudioSample send1[2 * kFrames] = {};
  AudioSample send2[2 * kFrames] = {};
  AudioSample send3[2 * kFrames] = {};
  for (int i = 0; i < 2 * kFrames; ++i) {
    buffer[i] = 1.0f;
  }

  DuckingEnvelope env;
  env.Trigger(0.5f, 100.0f);
  env.Process(buffer, kFrames);

  // ApplyWetDryRouting counts samples, not stereo frames (as in Render)
  PlayerChannelWetDry::ApplyWetDryRouting(buffer, 2 * kFrames, 0.8f, send0,
                                          0.5f, send1, 0.25f, send2, 0.0f,
                                          send3, 0.0f);

  // Reference: run a second envelope in lockstep, capture the gain each
  // frame would apply, and route the already-ducked signal by hand.
  DuckingEnvelope reference;
  reference.Trigger(0.5f, 100.0f);
  for (int i = 0; i < kFrames; ++i) {
    reference.Advance(1);
    const float gain = reference.GetGain();
    CHECK(buffer[2 * i] == doctest::Approx(0.8f * gain));
    CHECK(buffer[2 * i + 1] == doctest::Approx(0.8f * gain));
    CHECK(send0[2 * i] == doctest::Approx(0.5f * gain));
    CHECK(send0[2 * i + 1] == doctest::Approx(0.5f * gain));
    CHECK(send1[2 * i] == doctest::Approx(0.25f * gain));
    CHECK(send2[2 * i] == doctest::Approx(0.0f));
  }

  // The duck is audible: by the end of the block the signal is well below
  // unity and the sends followed it down.
  CHECK(buffer[2 * (kFrames - 1)] < 0.8f);
  CHECK(send0[2 * (kFrames - 1)] < 0.5f);
}
