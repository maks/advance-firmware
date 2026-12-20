/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "SmcMixerSurface.h"
#include "Application/Model/Project.h"
#include "Application/Player/Player.h"
#include "Services/Midi/MidiMessage.h"
#include "Services/Midi/MidiService.h"
#include "System/Console/Trace.h"
#include <algorithm>

SmcMixerSurface::SmcMixerSurface()
    : midiService_(nullptr), player_(nullptr), enabled_(true), started_(false),
      selectedChannel_(0), playHeld_(false), stopHeld_(false),
      playerObserverAttached_(false), lastPlayLed_(-1), lastStopLed_(-1) {
  ResetInteractionState();
}

bool SmcMixerSurface::Init(MidiService &midiService) {
  midiService_ = &midiService;
  player_ = Player::GetInstance();
  if ((player_ != nullptr) && !playerObserverAttached_) {
    player_->AddObserver(*this);
    playerObserverAttached_ = true;
  }
  enabled_ = true;
  started_ = false;
  ResetInteractionState();
  return true;
}

bool SmcMixerSurface::Start() {
  if (!enabled_ || started_) {
    return true;
  }
  started_ = true;
  // Sync the mute, solo, and transport lamps with the current state when the
  // surface binds or playback starts.
  RefreshLeds();
  return true;
}

void SmcMixerSurface::Stop() {
  if (!started_) {
    return;
  }
  started_ = false;
  ResetInteractionState();
}

void SmcMixerSurface::SetEnabled(bool enabled) {
  if (enabled_ == enabled) {
    return;
  }
  enabled_ = enabled;
  if (!enabled_) {
    Stop();
    return;
  }
  ResetInteractionState();
}

void SmcMixerSurface::RegisterMidiInput(MidiInDevice &device) {
  // The SMC-Mixer is dispatched directly by MidiService through its port
  // binding; it never observes shared USB input.
  (void)device;
}

void SmcMixerSurface::OnPlayerEvent(PlayerEvent &event) {
  switch (event.GetType()) {
  case PET_START:
  case PET_STOP:
  case PET_STATE_CHANGE:
    // Transport changes move the Play and Stop lamps.
    RefreshLeds();
    break;
  default:
    break;
  }
}

void SmcMixerSurface::Update(Observable &o, I_ObservableData *d) {
  if ((player_ != nullptr) && (&o == player_)) {
    if (d != nullptr) {
      OnPlayerEvent(*static_cast<PlayerEvent *>(d));
    }
  }
}

void SmcMixerSurface::RefreshLeds() {
  if (enabled_ && started_) {
    RefreshMuteSoloLeds();
    RefreshTransportLeds();
  }
}

bool SmcMixerSurface::HasSongWindow() const { return false; }

uint32_t SmcMixerSurface::GetSongWindowOffset() const { return 0; }

uint32_t SmcMixerSurface::GetSongWindowRowCount() const { return 0; }

void SmcMixerSurface::ResetInteractionState() {
  selectedChannel_ = 0;
  playHeld_ = false;
  stopHeld_ = false;
  for (bool &held : selectHeld_) {
    held = false;
  }
  for (FaderState &fader : faders_) {
    fader = FaderState{};
  }
  // Release channels the solo logic muted so a reset never leaves a channel
  // inaudible without a solo state to justify it.
  for (int channel = 0; channel < kFaderCount; channel++) {
    if (soloMuted_[channel]) {
      soloMuted_[channel] = false;
      if (player_ != nullptr && player_->GetChannelMuteRevision(channel) ==
                                    soloMuteRevision_[channel]) {
        player_->SetChannelMute(channel, false);
      }
    }
  }
  for (bool &soloed : soloed_) {
    soloed = false;
  }
  // Force the next lamp refresh to resend every state.
  for (int8_t &led : lastMuteLed_) {
    led = -1;
  }
  for (int8_t &led : lastSoloLed_) {
    led = -1;
  }
  lastPlayLed_ = -1;
  lastStopLed_ = -1;
  RefreshLeds();
}

void SmcMixerSurface::HandleMutePress(int channel) {
  if ((player_ == nullptr) || (channel < 0) || (channel >= kFaderCount)) {
    return;
  }
  player_->SetChannelMute(channel, !player_->IsChannelMuted(channel));
  // A manual mute toggle takes ownership of the channel's mute state: when
  // the solo ends, only mutes the solo itself applied are released, so a
  // channel the user touched keeps its manual state (as documented).
  soloMuted_[channel] = false;
  RefreshMuteSoloLeds();
}

void SmcMixerSurface::HandleSoloPress(int channel) {
  if ((player_ == nullptr) || (channel < 0) || (channel >= kFaderCount)) {
    return;
  }
  soloed_[channel] = !soloed_[channel];
  ApplySoloState();
  // Soloing changes the mute lamps of every other channel too.
  RefreshMuteSoloLeds();
}

bool SmcMixerSurface::SendButtonLed(uint8_t note, bool lit) {
  if (midiService_ == nullptr) {
    return false;
  }
  const uint8_t message[3] = {
      static_cast<uint8_t>(MidiMessage::MIDI_NOTE_ON + kMidiChannel), note,
      static_cast<uint8_t>(lit ? 127 : 0)};
  return midiService_->SendSmcMixerRawImmediate(message, sizeof(message));
}

void SmcMixerSurface::RefreshMuteSoloLeds(bool force) {
  for (int channel = 0; channel < kFaderCount; channel++) {
    const bool muteLit =
        (player_ != nullptr) && player_->IsChannelMuted(channel);
    const int8_t muteState = muteLit ? 1 : 0;
    if (force || lastMuteLed_[channel] != muteState) {
      if (SendButtonLed(static_cast<uint8_t>(kMuteNoteMin + channel),
                        muteLit)) {
        lastMuteLed_[channel] = muteState;
      }
    }

    const bool soloLit = soloed_[channel];
    const int8_t soloState = soloLit ? 1 : 0;
    if (force || lastSoloLed_[channel] != soloState) {
      if (SendButtonLed(static_cast<uint8_t>(kSoloNoteMin + channel),
                        soloLit)) {
        lastSoloLed_[channel] = soloState;
      }
    }
  }
}

void SmcMixerSurface::RefreshTransportLeds() {
  if (player_ == nullptr) {
    return;
  }
  const bool playing = player_->IsPlaying();
  const int8_t playState = playing ? 1 : 0;
  if (lastPlayLed_ != playState) {
    if (SendButtonLed(kPlayNote, playing)) {
      lastPlayLed_ = playState;
    }
  }
  const int8_t stopState = playing ? 0 : 1;
  if (lastStopLed_ != stopState) {
    if (SendButtonLed(kStopNote, !playing)) {
      lastStopLed_ = stopState;
    }
  }
}

void SmcMixerSurface::ApplySoloState() {
  if (player_ == nullptr) {
    return;
  }

  bool anySolo = false;
  for (bool soloed : soloed_) {
    anySolo = anySolo || soloed;
  }

  for (int channel = 0; channel < kFaderCount; channel++) {
    if (anySolo && !soloed_[channel]) {
      if (!player_->IsChannelMuted(channel)) {
        player_->SetChannelMute(channel, true);
        soloMuted_[channel] = true;
        soloMuteRevision_[channel] = player_->GetChannelMuteRevision(channel);
      }
    } else if (soloMuted_[channel]) {
      // Un-soloing restores the channel; a manual mute in the meantime is
      // left as the user set it because it was already muted.
      if (player_->GetChannelMuteRevision(channel) ==
          soloMuteRevision_[channel]) {
        player_->SetChannelMute(channel, false);
      }
      soloMuted_[channel] = false;
    }
  }
}

int32_t SmcMixerSurface::ScaleFaderToVolume(int32_t raw) {
  raw = std::clamp(raw, static_cast<int32_t>(0), kFaderRawMaximum);
  const int32_t maximum =
      static_cast<int32_t>(Project::MixerVolumeMaximum); // 0..255
  return static_cast<int32_t>((raw * maximum + (kFaderRawMaximum / 2)) /
                              kFaderRawMaximum);
}

int32_t SmcMixerSurface::ProjectVolumeToFaderRaw(int32_t volume) {
  volume = std::clamp(volume, static_cast<int32_t>(0),
                      static_cast<int32_t>(Project::MixerVolumeMaximum));
  return static_cast<int32_t>((volume * kFaderRawMaximum + 127) / 255);
}

int SmcMixerSurface::DecodeRelativeTick(uint8_t value) {
  // Bits 0-5 give the magnitude (zero is inert); bit 6 is the direction:
  // set means counter-clockwise (negative), clear means clockwise.
  const int magnitude = value & 0x3F;
  if (magnitude == 0) {
    return 0;
  }
  return (value & 0x40) ? -1 : 1;
}

void SmcMixerSurface::HandleFader(int fader, int32_t raw) {
  if ((player_ == nullptr) || (fader < 0) || (fader >= kFaderCount)) {
    return;
  }

  FaderState &state = faders_[fader];
  const int32_t volume = ScaleFaderToVolume(raw);
  const int32_t currentVolume =
      player_->GetControlSurfaceChannelVolume(static_cast<uint8_t>(fader));

  // A level change from elsewhere restarts pickup against the new target.
  // Once the fader has applied a volume, detection is against the last
  // applied mixer value so fader quantization cannot cause a false reset;
  // while pickup is pending the fader never changes the mixer, so any
  // difference from the volume the current target was derived from is an
  // external change.
  const int32_t baselineVolume =
      state.hasApplied_ ? state.lastAppliedVolume_ : state.targetVolume_;
  if (!state.seen_ || (currentVolume != baselineVolume)) {
#if ENABLE_USB_MIDI_DEBUG
    // Temporary debug: log fader activity so the on-device message flow and
    // pickup decisions are observable over the debug UART.
    Trace::Log("SMC", "fader %d %s raw=%d cur=%d target=%d", fader,
               state.seen_ ? "pickup-reset" : "first", raw, currentVolume,
               ProjectVolumeToFaderRaw(currentVolume));
#endif
    state.seen_ = true;
    state.acquired_ = false;
    state.hasApplied_ = false;
    state.previousRaw_ = raw;
    state.targetVolume_ = currentVolume;
    state.targetRaw_ = ProjectVolumeToFaderRaw(currentVolume);
  }

  if (!state.acquired_) {
    const bool nearTarget = (raw >= state.targetRaw_ - kFaderAcquireStep) &&
                            (raw <= state.targetRaw_ + kFaderAcquireStep);
    const bool crossedTarget =
        (state.previousRaw_ <= state.targetRaw_ && raw >= state.targetRaw_) ||
        (state.previousRaw_ >= state.targetRaw_ && raw <= state.targetRaw_);
    state.previousRaw_ = raw;
    if (!nearTarget && !crossedTarget) {
      return;
    }
    state.acquired_ = true;
#if ENABLE_USB_MIDI_DEBUG
    Trace::Log("SMC", "fader %d acquired raw=%d target=%d", fader, raw,
               state.targetRaw_);
#endif
  }

  if (!state.hasApplied_ || (volume != state.lastAppliedVolume_)) {
    state.lastAppliedVolume_ = volume;
    state.hasApplied_ = true;
    player_->ApplyControlSurfaceChannelVolume(static_cast<uint8_t>(fader),
                                              volume);
  }
}

void SmcMixerSurface::HandleEncoder(int encoderIndex, uint8_t ccValue) {
  if ((player_ == nullptr) || (encoderIndex < 0) ||
      (encoderIndex >= kEncoderCount)) {
    return;
  }

  const int delta = DecodeRelativeTick(ccValue);
  if (delta == 0) {
    return;
  }

  // The encoder target channel never moves the tracker cursor; Player
  // resolves the current instrument on every turn.
  player_->ApplyControlSurfaceVoiceDelta(
      selectedChannel_, static_cast<uint8_t>(encoderIndex), delta);
}

void SmcMixerSurface::HandleNoteOn(int note, uint8_t velocity) {
  const bool pressed = velocity != 0;

  if (note == kPlayNote) {
    if (pressed) {
      if (!playHeld_ && (player_ != nullptr)) {
        playHeld_ = true;
        player_->ControlSurfacePlay();
      }
    } else {
      // A velocity-zero note on clears the held state.
      playHeld_ = false;
    }
    return;
  }

  if (note == kStopNote) {
    if (pressed) {
      if (!stopHeld_ && (player_ != nullptr)) {
        stopHeld_ = true;
        player_->ControlSurfaceStop();
      }
    } else {
      stopHeld_ = false;
    }
    return;
  }

  if ((note >= kSelectNoteMin) && (note <= kSelectNoteMax)) {
    const int selectIndex = note - kSelectNoteMin;
    if (pressed) {
      if (!selectHeld_[selectIndex]) {
        selectHeld_[selectIndex] = true;
        // Select changes the encoder target without moving the tracker cursor.
        selectedChannel_ = static_cast<uint8_t>(selectIndex);
      }
    } else {
      selectHeld_[selectIndex] = false;
    }
    return;
  }

  if ((note >= kSoloNoteMin) && (note <= kSoloNoteMax)) {
    // Solo toggles on the press edge; the release only clears the button.
    if (pressed) {
      HandleSoloPress(note - kSoloNoteMin);
    }
    return;
  }

  if ((note >= kMuteNoteMin) && (note <= kMuteNoteMax)) {
    // Mute toggles on the press edge, matching the grid surfaces.
    if (pressed) {
      HandleMutePress(note - kMuteNoteMin);
    }
    return;
  }
}

void SmcMixerSurface::HandleNoteRelease(int note) {
  if (note == kPlayNote) {
    playHeld_ = false;
    return;
  }
  if (note == kStopNote) {
    stopHeld_ = false;
    return;
  }
  if ((note >= kSelectNoteMin) && (note <= kSelectNoteMax)) {
    selectHeld_[note - kSelectNoteMin] = false;
  }
}

bool SmcMixerSurface::OnMidiMessage(MidiMessage &message) {
  if (!enabled_ || !started_) {
    return false;
  }

  const uint8_t status = message.status_;
  const bool hasData1 = (message.data1_ != MidiMessage::UNUSED_BYTE);
  const bool hasData2 = (message.data2_ != MidiMessage::UNUSED_BYTE);

  switch (status & 0xF0) {
  case MidiMessage::MIDI_PITCH_BEND: {
    const int fader = status & 0x0F;
    if ((status & 0xF8) != MidiMessage::MIDI_PITCH_BEND) {
      return false;
    }
    if (!hasData1 || !hasData2) {
      return false;
    }
    if (fader >= kFaderCount) {
      // Faders 9-15 are not assigned.
      message.Consume();
      return true;
    }
    int32_t raw = static_cast<int32_t>(message.data1_) |
                  (static_cast<int32_t>(message.data2_) << 7);
    raw = std::min(raw, kFaderRawMaximum);
    HandleFader(fader, raw);
    message.Consume();
    return true;
  }

  case MidiMessage::MIDI_CONTROL_CHANGE: {
    if ((status & 0x0F) != kMidiChannel) {
      // Unsupported messages from the bound SMC never reach instruments.
      message.Consume();
      return true;
    }
    if (!hasData1 || !hasData2) {
      return false;
    }
    const int cc = message.data1_;
    if ((cc >= kEncoderCcMin) && (cc <= kEncoderCcMax)) {
      HandleEncoder(cc - kEncoderCcMin, message.data2_);
    }
    message.Consume();
    return true;
  }

  case MidiMessage::MIDI_NOTE_ON: {
    if ((status & 0x0F) != kMidiChannel) {
      message.Consume();
      return true;
    }
    if (!hasData1 || !hasData2) {
      return false;
    }
    HandleNoteOn(message.data1_, message.data2_);
    message.Consume();
    return true;
  }

  case MidiMessage::MIDI_NOTE_OFF: {
    if ((status & 0x0F) != kMidiChannel) {
      message.Consume();
      return true;
    }
    if (!hasData1) {
      return false;
    }
    HandleNoteRelease(message.data1_);
    message.Consume();
    return true;
  }

  default:
    // Ignore unsupported messages from a bound SMC so button notes and other
    // traffic cannot trigger instruments.
    message.Consume();
    return true;
  }
}
