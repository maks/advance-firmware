/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "doctest/doctest.h"

#include "Application/Player/Player.h"
#include "Services/Midi/ControlSurface/ControlSurfaceBindings.h"
#include "Services/Midi/ControlSurface/SmcMixerSurface.h"
#include "Services/Midi/MidiMessage.h"
#include "Services/Midi/MidiService.h"

void ResetSmcPlayerTestState();
void SetSmcTestChannelVolume(int channel, int volume);
int GetSmcTestChannelVolume(int channel);
void SetSmcTestChannelMute(int channel, bool mute);
bool GetSmcTestChannelMute(int channel);
void SetSmcTestIsPlaying(bool playing);
int GetSmcLedSendCount();
bool GetSmcLastLedMessage(uint8_t &status, uint8_t &note, uint8_t &velocity);
int GetSmcVolumeApplyCount();
int GetSmcPlayCallCount();
int GetSmcStopCallCount();
int GetSmcVoiceDeltaCallCount();
int GetSmcLastVoiceDeltaChannel();
int GetSmcLastVoiceDeltaEncoder();
int GetSmcLastVoiceDeltaValue();

namespace {

constexpr uint16_t kSmcVid = 0x4353;
constexpr uint16_t kSmcPid = 0x4B4D;
constexpr uint16_t kLaunchpadVid = 0x1235;
constexpr uint16_t kLaunchpadPid = 0x0113;
constexpr uint16_t kApcVid = 0x09E8;
constexpr uint16_t kApcPid = 0x004F;
constexpr uint16_t kGenericVid = 0x046D;
constexpr uint16_t kGenericPid = 0xC52B;

// Builds a 4-byte USB-MIDI packet header for a channel message.
uint8_t PacketHeader(uint8_t cin, uint8_t cable) {
  return static_cast<uint8_t>((cable << 4) | cin);
}

MidiMessage PitchBend(int fader, int raw) {
  return MidiMessage(static_cast<uint8_t>(MidiMessage::MIDI_PITCH_BEND + fader),
                     static_cast<uint8_t>(raw & 0x7F),
                     static_cast<uint8_t>((raw >> 7) & 0x7F));
}

MidiMessage EncoderCc(int encoderIndex, uint8_t value) {
  return MidiMessage(MidiMessage::MIDI_CONTROL_CHANGE,
                     static_cast<uint8_t>(16 + encoderIndex), value);
}

MidiMessage NoteOn(int note, uint8_t velocity, uint8_t midiChannel = 0) {
  return MidiMessage(
      static_cast<uint8_t>(MidiMessage::MIDI_NOTE_ON + midiChannel),
      static_cast<uint8_t>(note), velocity);
}

MidiMessage NoteOff(int note, uint8_t midiChannel = 0) {
  return MidiMessage(
      static_cast<uint8_t>(MidiMessage::MIDI_NOTE_OFF + midiChannel),
      static_cast<uint8_t>(note), 0);
}

} // namespace

// ---------------------------------------------------------------------------
// USB identity
// ---------------------------------------------------------------------------

TEST_CASE("SMC, grid, and generic USB identities are recognized") {
  CHECK(UsbHostMidiIdentity::SurfaceTypeFor(kSmcVid, kSmcPid) ==
        USB_HOST_CONTROL_SURFACE_SMC_MIXER);
  CHECK(UsbHostMidiIdentity::SurfaceTypeFor(kLaunchpadVid, kLaunchpadPid) ==
        USB_HOST_CONTROL_SURFACE_LAUNCHPAD_MINI_MK3);
  CHECK(UsbHostMidiIdentity::SurfaceTypeFor(kApcVid, kApcPid) ==
        USB_HOST_CONTROL_SURFACE_APC_MINI_MK2);
  CHECK(UsbHostMidiIdentity::SurfaceTypeFor(kGenericVid, kGenericPid) ==
        USB_HOST_CONTROL_SURFACE_NONE);
}

// ---------------------------------------------------------------------------
// Packet validation
// ---------------------------------------------------------------------------

TEST_CASE("Complete channel messages decode with CIN/status agreement") {
  uint8_t status = 0;
  uint8_t data1 = 0;
  uint8_t data2 = 0;

  // Note on, 3-byte payload.
  const uint8_t noteOn[4] = {PacketHeader(0x9, 0), 0x91, 60, 100};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(noteOn, status, data1, data2));
  CHECK(status == 0x91);
  CHECK(data1 == 60);
  CHECK(data2 == 100);

  // Control change on channel 1.
  const uint8_t cc[4] = {PacketHeader(0xB, 0), 0xB0, 16, 1};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(cc, status, data1, data2));
  CHECK(status == 0xB0);
  CHECK(data1 == 16);
  CHECK(data2 == 1);

  // Program change, 2-byte payload.
  const uint8_t pc[4] = {PacketHeader(0xC, 0), 0xC3, 7, 0xEE};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(pc, status, data1, data2));
  CHECK(status == 0xC3);
  CHECK(data1 == 7);

  // Pitch bend on fader channel 3 (CIN 0xB, shared with control change).
  const uint8_t bend[4] = {PacketHeader(0xB, 0), 0xE2, 0x40, 0x10};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(bend, status, data1, data2));
  CHECK(status == 0xE2);
  CHECK(data1 == 0x40);
  CHECK(data2 == 0x10);

  // CIN/status disagreement is rejected.
  const uint8_t mismatch[4] = {PacketHeader(0x9, 0), 0x81, 60, 100};
  CHECK_FALSE(
      UsbHostMidiIdentity::DecodePacket(mismatch, status, data1, data2));

  // Device quirk: the SMC-Mixer labels fader pitch bends with CIN 0xE instead
  // of the specified CIN 0xB; channel-voice statuses are accepted there.
  const uint8_t smcBend[4] = {PacketHeader(0xE, 0), 0xE3, 0x00, 0x03};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(smcBend, status, data1, data2));
  CHECK(status == 0xE3);
  CHECK(data1 == 0x00);
  CHECK(data2 == 0x03);
}

TEST_CASE("System real-time and system common pass; SysEx and cables drain") {
  uint8_t status = 0;
  uint8_t data1 = 0;
  uint8_t data2 = 0;

  // System real-time rides CIN 0xF single-byte packets (USB-MIDI 1.0
  // Table 4-2: "Real-time message F8 on cable 3 (CN=0x3; CIN=0xF)").
  const uint8_t clock[4] = {PacketHeader(0xF, 0), 0xF8, 0, 0};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(clock, status, data1, data2));
  CHECK(status == 0xF8);

  // Transport Start/Continue/Stop as sent by the feldd SP-1 firmware.
  const uint8_t start[4] = {PacketHeader(0xF, 0), 0xFA, 0, 0};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(start, status, data1, data2));
  CHECK(status == 0xFA);
  const uint8_t cont[4] = {PacketHeader(0xF, 0), 0xFB, 0, 0};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(cont, status, data1, data2));
  CHECK(status == 0xFB);
  const uint8_t stop[4] = {PacketHeader(0xF, 0), 0xFC, 0, 0};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(stop, status, data1, data2));
  CHECK(status == 0xFC);

  // CIN 0xD is channel pressure only; real-time mislabelled as 0xD is
  // rejected so the CIN/status agreement stays strict.
  const uint8_t pressure[4] = {PacketHeader(0xD, 0), 0xD3, 0x40, 0};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(pressure, status, data1, data2));
  CHECK(status == 0xD3);
  CHECK(data1 == 0x40);
  const uint8_t mislabelled[4] = {PacketHeader(0xD, 0), 0xF8, 0, 0};
  CHECK_FALSE(
      UsbHostMidiIdentity::DecodePacket(mislabelled, status, data1, data2));

  // System common (CIN 0xE).
  const uint8_t spp[4] = {PacketHeader(0xE, 0), 0xF2, 0x00, 0x01};
  REQUIRE(UsbHostMidiIdentity::DecodePacket(spp, status, data1, data2));
  CHECK(status == 0xF2);

  // SysEx start/continue/end/single-byte are all discarded.
  const uint8_t sysexStart[4] = {PacketHeader(0x4, 0), 0xF0, 0x7E, 0x7F};
  CHECK_FALSE(
      UsbHostMidiIdentity::DecodePacket(sysexStart, status, data1, data2));
  const uint8_t sysexSingle[4] = {PacketHeader(0xF, 0), 0xF7, 0, 0};
  CHECK_FALSE(
      UsbHostMidiIdentity::DecodePacket(sysexSingle, status, data1, data2));

  // Cable event commands are discarded.
  const uint8_t cableEvent[4] = {PacketHeader(0xD, 0), 0x01, 0x02};
  CHECK_FALSE(
      UsbHostMidiIdentity::DecodePacket(cableEvent, status, data1, data2));
}

// ---------------------------------------------------------------------------
// Binding policy and routing
// ---------------------------------------------------------------------------

TEST_CASE("Auto binds grid and SMC in either plug order") {
  {
    // LP Mini first, then SMC.
    ControlSurfaceBindings bindings;
    bindings.OnPortMounted(0, 2, kLaunchpadVid, kLaunchpadPid, 1, 1);
    bindings.OnPortMounted(1, 3, kSmcVid, kSmcPid, 2, 2);
    CHECK(bindings.Reconcile(true));
    CHECK(bindings.GridBinding().bound);
    CHECK(bindings.GridBinding().slot == 0);
    CHECK(bindings.SmcBinding().bound);
    CHECK(bindings.SmcBinding().slot == 1);
    // No generic interface: the grid owns ordinary RX for passthrough.
    CHECK(bindings.OrdinaryRxSlot() == 0);
  }
  {
    // SMC first, then LP Mini.
    ControlSurfaceBindings bindings;
    bindings.OnPortMounted(0, 3, kSmcVid, kSmcPid, 2, 2);
    bindings.OnPortMounted(1, 2, kLaunchpadVid, kLaunchpadPid, 1, 1);
    CHECK(bindings.Reconcile(true));
    CHECK(bindings.GridBinding().slot == 1);
    CHECK(bindings.SmcBinding().slot == 0);
    CHECK(bindings.OrdinaryRxSlot() == 1);
  }
}

TEST_CASE("A generic interface takes ordinary RX ahead of the grid") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 2, kLaunchpadVid, kLaunchpadPid, 1, 1);
  bindings.OnPortMounted(1, 3, kGenericVid, kGenericPid, 1, 1);
  CHECK(bindings.Reconcile(true));
  CHECK(bindings.GridBinding().slot == 0);
  CHECK_FALSE(bindings.SmcBinding().bound);
  CHECK(bindings.OrdinaryRxSlot() == 1);

  UsbHostMidiRoute gridRoute = bindings.RouteMessage(0, 0);
  CHECK(gridRoute.target == UsbHostMidiRouteTarget::GridSurface);
  CHECK_FALSE(gridRoute.ordinaryFallback);

  UsbHostMidiRoute ordinaryRoute = bindings.RouteMessage(1, 0);
  CHECK(ordinaryRoute.target == UsbHostMidiRouteTarget::OrdinaryIn);
}

TEST_CASE("Grid fallback follows ordinary RX ownership") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 2, kLaunchpadVid, kLaunchpadPid, 1, 1);
  bindings.Reconcile(true);
  UsbHostMidiRoute route = bindings.RouteMessage(0, 0);
  CHECK(route.target == UsbHostMidiRouteTarget::GridSurface);
  CHECK(route.ordinaryFallback);
}

TEST_CASE("A second grid waits for a binding and never replaces the first") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 2, kLaunchpadVid, kLaunchpadPid, 1, 1);
  bindings.OnPortMounted(1, 2, kApcVid, kApcPid, 1, 1);
  CHECK(bindings.Reconcile(true));
  CHECK(bindings.GridBinding().slot == 0);

  // Routing to the second grid drops while the first stays bound.
  CHECK(bindings.RouteMessage(1, 0).target == UsbHostMidiRouteTarget::Drop);

  // Detaching the first grid promotes the second in mount order.
  bindings.OnPortUmounted(0);
  CHECK(bindings.Reconcile(true));
  CHECK(bindings.GridBinding().slot == 1);
  UsbHostMidiRoute route = bindings.RouteMessage(1, 0);
  CHECK(route.target == UsbHostMidiRouteTarget::GridSurface);
  CHECK(route.ordinaryFallback);
}

TEST_CASE("SMC binds cable 0 only and duplicates on cable 1 drain") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 3, kSmcVid, kSmcPid, 2, 2);
  CHECK(bindings.Reconcile(true));
  CHECK(bindings.SmcBinding().slot == 0);

  UsbHostMidiRoute cable0 = bindings.RouteMessage(0, 0);
  CHECK(cable0.target == UsbHostMidiRouteTarget::SmcMixer);
  CHECK_FALSE(cable0.ordinaryFallback);

  // The duplicated DAW traffic on cable 1 is drained.
  CHECK(bindings.RouteMessage(0, 1).target == UsbHostMidiRouteTarget::Drop);

  // The SMC never owns ordinary RX.
  CHECK(bindings.OrdinaryRxSlot() == ControlSurfaceBindings::kInvalidSlot);
}

TEST_CASE("Stale mount generations are rejected after slot reuse") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 3, kSmcVid, kSmcPid, 2, 2);
  REQUIRE(bindings.Reconcile(true));
  const uint32_t firstGeneration = bindings.SmcBinding().mountGeneration;

  // Unmount and remount the same slot: the old generation is invalid and
  // rebinding picks up the new generation.
  bindings.OnPortUmounted(0);
  CHECK_FALSE(bindings.IsTxTargetMounted(0, firstGeneration));
  CHECK_FALSE(bindings.SmcBinding().bound);

  bindings.OnPortMounted(0, 3, kSmcVid, kSmcPid, 2, 2);
  CHECK(bindings.Reconcile(true));
  CHECK(bindings.SmcBinding().bound);
  CHECK(bindings.SmcBinding().slot == 0);
  CHECK(bindings.SmcBinding().mountGeneration != firstGeneration);
  CHECK(bindings.IsTxTargetMounted(0, bindings.SmcBinding().mountGeneration));
  CHECK_FALSE(bindings.IsTxTargetMounted(0, firstGeneration));
}

TEST_CASE("Auto Off removes surface bindings and admits controllers") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 2, kLaunchpadVid, kLaunchpadPid, 1, 1);
  bindings.OnPortMounted(1, 3, kSmcVid, kSmcPid, 2, 2);
  CHECK(bindings.Reconcile(true));

  CHECK(bindings.Reconcile(false));
  CHECK_FALSE(bindings.GridBinding().bound);
  CHECK_FALSE(bindings.SmcBinding().bound);
  // Ordinary input admits the earliest-mounted controller.
  CHECK(bindings.OrdinaryRxSlot() == 0);
  CHECK(bindings.RouteMessage(0, 0).target ==
        UsbHostMidiRouteTarget::OrdinaryIn);
}

TEST_CASE("Auto Off admits controllers for ordinary TX") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 3, kSmcVid, kSmcPid, 2, 2);

  // With surfaces enabled the SMC is input-only: no ordinary TX target.
  REQUIRE(bindings.Reconcile(true));
  uint8_t slot = 0;
  uint32_t generation = 0;
  uint8_t cable = 0;
  CHECK_FALSE(bindings.ResolveTxTarget(true, slot, generation, cable));

  // With surfaces off the controller is an eligible ordinary TX target.
  CHECK(bindings.Reconcile(false));
  REQUIRE(bindings.ResolveTxTarget(true, slot, generation, cable));
  CHECK(slot == 0);
}

TEST_CASE("Input-only USB interfaces cannot own TX") {
  ControlSurfaceBindings bindings;
  bindings.OnPortMounted(0, 2, kGenericVid, kGenericPid, 1, 0);
  bindings.OnPortMounted(1, 3, kSmcVid, kSmcPid, 1, 0);
  bindings.Reconcile(true);
  uint8_t slot = 0;
  uint32_t generation = 0;
  uint8_t cable = 0;
  CHECK_FALSE(bindings.ResolveTxTarget(true, slot, generation, cable));
  CHECK_FALSE(bindings.ResolveSmcTxTarget(slot, generation, cable));
  bindings.OnPortUmounted(1);
  bindings.OnPortMounted(1, 4, kGenericVid, kGenericPid, 1, 1);
  bindings.Reconcile(true);
  REQUIRE(bindings.ResolveTxTarget(true, slot, generation, cable));
  CHECK(slot == 1);
}

TEST_CASE("TX cable nibbles follow surface and message type") {
  {
    // LP Mini: channel messages use cable 1, SysEx/system use cable 0.
    ControlSurfaceBindings bindings;
    bindings.OnPortMounted(0, 2, kLaunchpadVid, kLaunchpadPid, 1, 2);
    bindings.Reconcile(true);
    uint8_t slot = 0;
    uint32_t generation = 0;
    uint8_t cable = 0;
    REQUIRE(bindings.ResolveTxTarget(true, slot, generation, cable));
    CHECK(cable == 1);
    REQUIRE(bindings.ResolveTxTarget(false, slot, generation, cable));
    CHECK(cable == 0);
  }
  {
    // APC: cable 0 for everything.
    ControlSurfaceBindings bindings;
    bindings.OnPortMounted(0, 2, kApcVid, kApcPid, 1, 1);
    bindings.Reconcile(true);
    uint8_t slot = 0;
    uint32_t generation = 0;
    uint8_t cable = 0;
    REQUIRE(bindings.ResolveTxTarget(true, slot, generation, cable));
    CHECK(cable == 0);
  }
  {
    // Generic single-cable interface: cable 0.
    ControlSurfaceBindings bindings;
    bindings.OnPortMounted(0, 2, kGenericVid, kGenericPid, 1, 1);
    bindings.Reconcile(false);
    uint8_t slot = 0;
    uint32_t generation = 0;
    uint8_t cable = 0;
    REQUIRE(bindings.ResolveTxTarget(true, slot, generation, cable));
    CHECK(cable == 0);
  }
  {
    // The SMC never receives TX feedback.
    ControlSurfaceBindings bindings;
    bindings.OnPortMounted(0, 3, kSmcVid, kSmcPid, 2, 2);
    bindings.Reconcile(true);
    uint8_t slot = 0;
    uint32_t generation = 0;
    uint8_t cable = 0;
    CHECK_FALSE(bindings.ResolveTxTarget(true, slot, generation, cable));
  }
}

// ---------------------------------------------------------------------------
// Fader decoding and pickup
// ---------------------------------------------------------------------------

TEST_CASE("Fader scaling maps raw endpoints and rounds midpoints") {
  CHECK(SmcMixerSurface::ScaleFaderToVolume(0) == 0);
  CHECK(SmcMixerSurface::ScaleFaderToVolume(16256) == 255);
  CHECK(SmcMixerSurface::ScaleFaderToVolume(8128) == 128);
  // Raw values above the observed maximum clamp.
  CHECK(SmcMixerSurface::ScaleFaderToVolume(20000) == 255);

  // Projection round-trips applied levels.
  for (int volume = 0; volume <= 255; volume += 17) {
    const int32_t raw = SmcMixerSurface::ProjectVolumeToFaderRaw(volume);
    CHECK(SmcMixerSurface::ScaleFaderToVolume(raw) == volume);
  }
}

TEST_CASE("Fader pickup ignores far reports and acquires near target") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // Current level is 0 (raw 0). A far first report does not acquire.
  MidiMessage far = PitchBend(0, 8128);
  surface.OnMidiMessage(far);
  CHECK_FALSE(surface.IsFaderAcquired(0));
  CHECK(GetSmcVolumeApplyCount() == 0);

  // A report within one physical step of the target acquires and applies.
  MidiMessage nearTarget = PitchBend(0, 100); // within 128 raw units of 0
  surface.OnMidiMessage(nearTarget);
  CHECK(surface.IsFaderAcquired(0));
  CHECK(GetSmcVolumeApplyCount() == 1);
  CHECK(GetSmcTestChannelVolume(0) == SmcMixerSurface::ScaleFaderToVolume(100));

  // Subsequent movement applies through the project volume.
  MidiMessage moved = PitchBend(0, 8128);
  surface.OnMidiMessage(moved);
  CHECK(GetSmcVolumeApplyCount() == 2);
  CHECK(GetSmcTestChannelVolume(0) == 128);
}

TEST_CASE("Fader pickup crosses target between consecutive reports") {
  ResetSmcPlayerTestState();
  SetSmcTestChannelVolume(0, 200); // raw ~12733
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  const int32_t targetRaw = SmcMixerSurface::ProjectVolumeToFaderRaw(200);

  // Far below the target, then a report crossing it: acquire on the crossing.
  MidiMessage below = PitchBend(0, targetRaw - 5000);
  surface.OnMidiMessage(below);
  CHECK_FALSE(surface.IsFaderAcquired(0));
  CHECK(GetSmcVolumeApplyCount() == 0);

  MidiMessage crossed = PitchBend(0, targetRaw + 10);
  surface.OnMidiMessage(crossed);
  CHECK(surface.IsFaderAcquired(0));
  CHECK(GetSmcVolumeApplyCount() == 1);
}

TEST_CASE("External level change restarts pickup against the new target") {
  ResetSmcPlayerTestState();
  // Start at the top so the first report at full scale is within one
  // physical step of the target.
  SetSmcTestChannelVolume(0, 255);
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // Acquire at the top and apply.
  MidiMessage top = PitchBend(0, 16256);
  surface.OnMidiMessage(top);
  REQUIRE(GetSmcVolumeApplyCount() == 1);
  CHECK(GetSmcTestChannelVolume(0) == 255);

  // A competing change moves the mixer level externally.
  SetSmcTestChannelVolume(0, 32);

  // The next far report restarts pickup instead of jumping the level.
  MidiMessage far = PitchBend(0, 0);
  surface.OnMidiMessage(far);
  CHECK_FALSE(surface.IsFaderAcquired(0));
  CHECK(GetSmcTestChannelVolume(0) == 32);

  // A report near the new target acquires again.
  MidiMessage nearNew =
      PitchBend(0, SmcMixerSurface::ProjectVolumeToFaderRaw(32));
  surface.OnMidiMessage(nearNew);
  CHECK(surface.IsFaderAcquired(0));
}

TEST_CASE("External level change while pickup is pending restarts on it") {
  ResetSmcPlayerTestState();
  SetSmcTestChannelVolume(0, 200);
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // A far report leaves pickup pending against the original level.
  MidiMessage below = PitchBend(0, 0);
  surface.OnMidiMessage(below);
  CHECK_FALSE(surface.IsFaderAcquired(0));

  // An external change happens while pickup is still pending.
  SetSmcTestChannelVolume(0, 32);

  // A report near the new level (and far from the stale one) must acquire
  // against the new target; the stale target would ignore it.
  MidiMessage nearNew =
      PitchBend(0, SmcMixerSurface::ProjectVolumeToFaderRaw(32) + 50);
  surface.OnMidiMessage(nearNew);
  CHECK(surface.IsFaderAcquired(0));
  CHECK(GetSmcVolumeApplyCount() == 1);
}

TEST_CASE("Faders use their own pickup state independent of other channels") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  MidiMessage ch3Near = PitchBend(3, 100);
  surface.OnMidiMessage(ch3Near);
  CHECK(surface.IsFaderAcquired(3));
  CHECK_FALSE(surface.IsFaderAcquired(2));
  CHECK_FALSE(surface.IsFaderAcquired(4));
}

// ---------------------------------------------------------------------------
// Encoders
// ---------------------------------------------------------------------------

TEST_CASE("Relative ticks decode sign and magnitude with zero ignored") {
  CHECK(SmcMixerSurface::DecodeRelativeTick(0x00) == 0);
  CHECK(SmcMixerSurface::DecodeRelativeTick(0x01) == 1);
  CHECK(SmcMixerSurface::DecodeRelativeTick(0x3F) == 1);
  CHECK(SmcMixerSurface::DecodeRelativeTick(0x41) == -1);
  CHECK(SmcMixerSurface::DecodeRelativeTick(0x7F) == -1);
  // Magnitude never scales the step: one tick is one native unit.
  CHECK(SmcMixerSurface::DecodeRelativeTick(0x30) == 1);
}

TEST_CASE("Encoder ticks apply one native unit on the selected channel") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // The first nonzero turn applies immediately (relative pickup).
  MidiMessage cw = EncoderCc(0, 0x01);
  surface.OnMidiMessage(cw);
  CHECK(GetSmcVoiceDeltaCallCount() == 1);
  CHECK(GetSmcLastVoiceDeltaChannel() == 0);
  CHECK(GetSmcLastVoiceDeltaEncoder() == 0);
  CHECK(GetSmcLastVoiceDeltaValue() == 1);

  // Zero magnitude is inert.
  MidiMessage zero = EncoderCc(0, 0x00);
  surface.OnMidiMessage(zero);
  CHECK(GetSmcVoiceDeltaCallCount() == 1);

  // Counter-clockwise is negative.
  MidiMessage ccw = EncoderCc(2, 0x41);
  surface.OnMidiMessage(ccw);
  CHECK(GetSmcVoiceDeltaCallCount() == 2);
  CHECK(GetSmcLastVoiceDeltaEncoder() == 2);
  CHECK(GetSmcLastVoiceDeltaValue() == -1);

  // Back-to-back identical ticks are independent events.
  surface.OnMidiMessage(cw);
  surface.OnMidiMessage(cw);
  CHECK(GetSmcVoiceDeltaCallCount() == 4);
}

TEST_CASE("Select changes the encoder target without moving the cursor") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  CHECK(surface.GetSelectedChannel() == 0);

  // Select 5 (note 28) selects channel index 4.
  MidiMessage select = NoteOn(28, 100);
  surface.OnMidiMessage(select);
  CHECK(surface.GetSelectedChannel() == 4);

  MidiMessage turn = EncoderCc(1, 0x01);
  surface.OnMidiMessage(turn);
  CHECK(GetSmcLastVoiceDeltaChannel() == 4);

  // A repeated press without release fires once; release re-arms.
  MidiMessage again = NoteOn(28, 100);
  surface.OnMidiMessage(again);
  CHECK(surface.GetSelectedChannel() == 4);
  MidiMessage release = NoteOff(28);
  surface.OnMidiMessage(release);
  surface.OnMidiMessage(again);
  CHECK(surface.GetSelectedChannel() == 4);

  // Velocity-zero note on also releases.
  MidiMessage zeroVelocity = NoteOn(28, 0);
  surface.OnMidiMessage(zeroVelocity);
  surface.OnMidiMessage(again);
  CHECK(surface.GetSelectedChannel() == 4);
}

TEST_CASE("Transport buttons fire once per press on MIDI channel 1") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  MidiMessage play = NoteOn(94, 127);
  surface.OnMidiMessage(play);
  CHECK(GetSmcPlayCallCount() == 1);
  // Held state suppresses repeats until release.
  surface.OnMidiMessage(play);
  CHECK(GetSmcPlayCallCount() == 1);
  MidiMessage playZeroVelocity = NoteOn(94, 0);
  surface.OnMidiMessage(playZeroVelocity);
  surface.OnMidiMessage(play);
  CHECK(GetSmcPlayCallCount() == 2);

  MidiMessage stop = NoteOn(93, 127);
  surface.OnMidiMessage(stop);
  CHECK(GetSmcStopCallCount() == 1);
  MidiMessage stopRelease = NoteOff(93);
  surface.OnMidiMessage(stopRelease);
  surface.OnMidiMessage(stop);
  CHECK(GetSmcStopCallCount() == 2);
}

TEST_CASE("Mute buttons toggle their channel on the press edge") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // Mute note 16 toggles channel 0.
  MidiMessage mutePress = NoteOn(16, 127);
  surface.OnMidiMessage(mutePress);
  CHECK(GetSmcTestChannelMute(0));
  // Release is inert; a repeated press toggles back.
  MidiMessage muteRelease = NoteOff(16);
  surface.OnMidiMessage(muteRelease);
  CHECK(GetSmcTestChannelMute(0));
  surface.OnMidiMessage(mutePress);
  CHECK_FALSE(GetSmcTestChannelMute(0));

  // Mute note 23 addresses channel 7.
  MidiMessage lastMute = NoteOn(23, 127);
  surface.OnMidiMessage(lastMute);
  CHECK(GetSmcTestChannelMute(7));
}

TEST_CASE("Solo mutes the other channels and restores them on release") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // Solo channel 0 (note 8) mutes channels 1-7.
  MidiMessage soloPress = NoteOn(8, 127);
  surface.OnMidiMessage(soloPress);
  CHECK_FALSE(GetSmcTestChannelMute(0));
  for (int channel = 1; channel < 8; channel++) {
    CHECK(GetSmcTestChannelMute(channel));
  }

  // A second solo keeps both channels audible.
  MidiMessage secondSolo = NoteOn(9, 127);
  surface.OnMidiMessage(secondSolo);
  CHECK_FALSE(GetSmcTestChannelMute(1));
  CHECK(GetSmcTestChannelMute(2));

  // Un-soloing both restores every channel.
  MidiMessage soloRelease = NoteOff(8);
  surface.OnMidiMessage(soloRelease);
  surface.OnMidiMessage(soloPress);
  MidiMessage secondRelease = NoteOff(9);
  surface.OnMidiMessage(secondRelease);
  surface.OnMidiMessage(secondSolo);
  for (int channel = 0; channel < 8; channel++) {
    CHECK_FALSE(GetSmcTestChannelMute(channel));
  }
}

TEST_CASE("Manual mute during solo survives the solo release") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // Solo channel 0 (note 8) mutes channels 1-7.
  MidiMessage soloPress = NoteOn(8, 127);
  surface.OnMidiMessage(soloPress);
  REQUIRE(GetSmcTestChannelMute(1));

  // Manually unmute channel 1, then re-mute it: the manual state must win.
  MidiMessage mutePress = NoteOn(17, 127); // channel 1
  surface.OnMidiMessage(mutePress);
  CHECK_FALSE(GetSmcTestChannelMute(1));
  surface.OnMidiMessage(mutePress);
  CHECK(GetSmcTestChannelMute(1));

  // Release the solo: channel 1 keeps its manual mute; the rest restore.
  MidiMessage soloRelease = NoteOff(8);
  surface.OnMidiMessage(soloRelease);
  surface.OnMidiMessage(soloPress);
  CHECK(GetSmcTestChannelMute(1));
  for (int channel = 2; channel < 8; channel++) {
    CHECK_FALSE(GetSmcTestChannelMute(channel));
  }
}

TEST_CASE("External mute changes survive solo release and reset") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());
  MidiMessage soloPress = NoteOn(8, 127);
  surface.OnMidiMessage(soloPress);
  REQUIRE(GetSmcTestChannelMute(1));
  SetSmcTestChannelMute(1, false);
  SetSmcTestChannelMute(1, true);
  surface.OnMidiMessage(soloPress);
  CHECK(GetSmcTestChannelMute(1));
  CHECK_FALSE(GetSmcTestChannelMute(2));
  surface.OnMidiMessage(soloPress);
  SetSmcTestChannelMute(2, false);
  SetSmcTestChannelMute(2, true);
  surface.ResetInteractionState();
  CHECK(GetSmcTestChannelMute(2));
  CHECK_FALSE(GetSmcTestChannelMute(3));
}

TEST_CASE("Solo preserves a manual mute and reset releases solo mutes") {
  ResetSmcPlayerTestState();
  SetSmcTestChannelMute(2, true); // User-muted before any solo.
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  MidiMessage soloPress = NoteOn(8, 127);
  surface.OnMidiMessage(soloPress);
  CHECK(GetSmcTestChannelMute(2)); // The user's mute stays untouched.
  CHECK(GetSmcTestChannelMute(1)); // Solo-muted.

  // A second press toggles the solo off; only solo-applied mutes restore.
  surface.OnMidiMessage(soloPress);
  CHECK_FALSE(GetSmcTestChannelMute(1));
  CHECK(GetSmcTestChannelMute(2)); // The user's mute persists.

  // Solo again; the reset releases the solo mutes but not the manual one.
  surface.OnMidiMessage(soloPress);
  CHECK(GetSmcTestChannelMute(1));
  surface.ResetInteractionState();
  CHECK_FALSE(GetSmcTestChannelMute(1));
  CHECK(GetSmcTestChannelMute(2));
}

TEST_CASE("Mute and solo presses echo lamp state to the unit") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // Start syncs every lamp: the sixteen strip lamps clear, and the
  // transport lamps show the stopped state (Stop lit, Play cleared).
  REQUIRE(GetSmcLedSendCount() == 18);
  uint8_t status = 0;
  uint8_t note = 0;
  uint8_t velocity = 0;

  // Mute note 16 lights the channel-0 mute lamp with the new state.
  MidiMessage mutePress = NoteOn(16, 127);
  surface.OnMidiMessage(mutePress);
  REQUIRE(GetSmcLastLedMessage(status, note, velocity));
  CHECK(status == 0x90);
  CHECK(note == 16);
  CHECK(velocity == 127);

  // Toggling mute back clears the lamp.
  surface.OnMidiMessage(mutePress);
  REQUIRE(GetSmcLastLedMessage(status, note, velocity));
  CHECK(note == 16);
  CHECK(velocity == 0);

  // Solo note 8 lights the channel-0 solo lamp; the seven solo-muted
  // channels each light their mute lamp. The refresh walks channels in
  // order, so the final send is the channel-7 mute lamp, lit.
  const int sendsBeforeSolo = GetSmcLedSendCount();
  MidiMessage soloPress = NoteOn(8, 127);
  surface.OnMidiMessage(soloPress);
  REQUIRE(GetSmcLastLedMessage(status, note, velocity));
  CHECK(status == 0x90);
  CHECK(note == 23);
  CHECK(velocity == 127);
  CHECK(GetSmcLedSendCount() == sendsBeforeSolo + 1 + 7);

  // Unchanged state is not resent.
  const int sendsAfterSolo = GetSmcLedSendCount();
  MidiMessage stray = NoteOff(40);
  surface.OnMidiMessage(stray);
  CHECK(GetSmcLedSendCount() == sendsAfterSolo);
}

TEST_CASE("Transport state drives the Play and Stop lamps") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // The start sync ends with the stopped transport lamps: Play cleared,
  // then Stop lit.
  uint8_t status = 0;
  uint8_t note = 0;
  uint8_t velocity = 0;
  REQUIRE(GetSmcLastLedMessage(status, note, velocity));
  CHECK(status == 0x90);
  CHECK(note == 93);
  CHECK(velocity == 127);

  const int sendsAfterStart = GetSmcLedSendCount();
  Player *player = Player::GetInstance();

  // A PET_START event lights Play and clears Stop.
  SetSmcTestIsPlaying(true);
  PlayerEvent startEvent(PET_START);
  surface.Update(*player, &startEvent);
  REQUIRE(GetSmcLastLedMessage(status, note, velocity));
  CHECK(status == 0x90);
  CHECK(note == 93);
  CHECK(velocity == 0);
  CHECK(GetSmcLedSendCount() == sendsAfterStart + 2);

  // A repeated event with no state change resends nothing.
  surface.Update(*player, &startEvent);
  CHECK(GetSmcLedSendCount() == sendsAfterStart + 2);

  // A PET_STOP event restores the stopped lamps.
  SetSmcTestIsPlaying(false);
  PlayerEvent stopEvent(PET_STOP);
  surface.Update(*player, &stopEvent);
  REQUIRE(GetSmcLastLedMessage(status, note, velocity));
  CHECK(note == 93);
  CHECK(velocity == 127);
  CHECK(GetSmcLedSendCount() == sendsAfterStart + 4);
}

TEST_CASE("Unsupported SMC messages are consumed, not passed to instruments") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  // A note outside the supported set is consumed and inert.
  MidiMessage stray = NoteOn(60, 100);
  CHECK(surface.OnMidiMessage(stray));
  CHECK(stray.IsConsumed());

  // Control changes on other MIDI channels never reach the encoders.
  MidiMessage otherChannel =
      MidiMessage(MidiMessage::MIDI_CONTROL_CHANGE + 1, 16, 0x01);
  CHECK(surface.OnMidiMessage(otherChannel));
  CHECK(GetSmcVoiceDeltaCallCount() == 0);
}

TEST_CASE("Binding reset returns select, buttons, and pickup to defaults") {
  ResetSmcPlayerTestState();
  MidiService midiService;
  SmcMixerSurface surface;
  REQUIRE(surface.Init(midiService));
  REQUIRE(surface.Start());

  MidiMessage selectAll = NoteOn(31, 100);
  MidiMessage playPress = NoteOn(94, 127);
  surface.OnMidiMessage(selectAll);
  surface.OnMidiMessage(playPress);
  REQUIRE(surface.GetSelectedChannel() == 7);
  REQUIRE(GetSmcPlayCallCount() == 1);

  surface.ResetInteractionState();
  CHECK(surface.GetSelectedChannel() == 0);
  CHECK_FALSE(surface.IsFaderAcquired(0));
  // The held Play re-fires after the reset.
  surface.OnMidiMessage(playPress);
  CHECK(GetSmcPlayCallCount() == 2);
}