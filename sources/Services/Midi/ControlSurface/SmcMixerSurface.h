/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#pragma once

#include "Foundation/Observable.h"
#include "IControlSurface.h"
#include <stdint.h>

class MidiInDevice;
class MidiService;
class Player;
struct MidiMessage;

// M-VAVE SMC-Mixer in DAW mode. The unit presents itself as a Mackie Control
// surface: eight faders as pitch bend on MIDI channels 1-8, eight relative
// encoders as CC 16-23 on MIDI channel 1, transport on notes 94/93, channel
// select on notes 24-31, mute on notes 16-23, and solo on notes 8-15, all on
// MIDI channel 1. Mute and solo apply in both Song and Live mode.
//
// The surface has no song grid, so it keeps its own input state without grid
// viewport machinery. It sends mute and solo lamp state back to the unit by
// echoing the button notes with velocity 127 (lit) or 0 (clear).
class SmcMixerSurface : public IControlSurface, public I_Observer {
public:
  static constexpr int kFaderCount = 8;
  static constexpr int kEncoderCount = 8;

  SmcMixerSurface();
  ~SmcMixerSurface() override = default;

  bool Init(MidiService &midiService) override;
  bool Start() override;
  void Stop() override;
  void SetEnabled(bool enabled) override;
  void RegisterMidiInput(MidiInDevice &device) override;

  bool OnMidiMessage(MidiMessage &message) override;
  void OnPlayerEvent(PlayerEvent &event) override;
  // I_Observer: player transport events drive the lamp refresh.
  void Update(Observable &o, I_ObservableData *d) override;
  void RefreshLeds() override;
  bool HasSongWindow() const override;
  uint32_t GetSongWindowOffset() const override;
  uint32_t GetSongWindowRowCount() const override;

  // Clears fader pickup, select channel, and button edges. Called on project
  // bind, binding change, and stop.
  void ResetInteractionState();

  // Fader conversion helpers, shared with tests. Raw fader units are the
  // 14-bit pitch bend value clamped to the observed device maximum.
  static int32_t ScaleFaderToVolume(int32_t raw);
  static int32_t ProjectVolumeToFaderRaw(int32_t volume);
  // Decodes one relative CC tick: bits 0-5 magnitude (zero ignored), bit 6
  // direction (1 clockwise, positive). Returns 0 when the tick is inert.
  static int DecodeRelativeTick(uint8_t value);

  inline uint8_t GetSelectedChannel() const { return selectedChannel_; }
  inline bool IsFaderAcquired(int fader) const {
    return (fader >= 0) && (fader < kFaderCount) && faders_[fader].acquired_;
  }

private:
  struct FaderState {
    bool seen_ = false;
    bool acquired_ = false;
    bool hasApplied_ = false;
    int32_t previousRaw_ = 0;
    int32_t targetRaw_ = 0;
    int32_t lastAppliedVolume_ = -1;
    // Mixer volume the current targetRaw_ was derived from. While pickup
    // is pending the fader never changes the mixer, so this is the
    // baseline an external level change is detected against.
    int32_t targetVolume_ = 0;
  };

  void HandleFader(int fader, int32_t raw);
  void HandleEncoder(int encoderIndex, uint8_t ccValue);
  void HandleNoteOn(int note, uint8_t velocity);
  void HandleNoteRelease(int note);
  void HandleMutePress(int channel);
  void HandleSoloPress(int channel);
  // Echoes one button note to the unit: velocity 127 lights the lamp, 0
  // clears it. LED state is sent only when it changes.
  bool SendButtonLed(uint8_t note, bool lit);
  // Refreshes every mute and solo lamp against the current state. With
  // force, every lamp is re-sent regardless of the cached state.
  void RefreshMuteSoloLeds(bool force = false);
  // Reflects the sequencer state on the transport lamps: Play lights while
  // playing, Stop/Pause lights while stopped.
  void RefreshTransportLeds();
  // Applies the solo set: with any solo active, channels outside the set are
  // muted; releasing a solo restores only the mutes the solo logic applied.
  void ApplySoloState();

  static constexpr uint8_t kMidiChannel = 0; // MIDI channel 1
  static constexpr uint8_t kPlayNote = 94;
  static constexpr uint8_t kStopNote = 93;
  static constexpr uint8_t kSelectNoteMin = 24;
  static constexpr uint8_t kSelectNoteMax = 31;
  static constexpr uint8_t kSoloNoteMin = 8;
  static constexpr uint8_t kSoloNoteMax = 15;
  static constexpr uint8_t kMuteNoteMin = 16;
  static constexpr uint8_t kMuteNoteMax = 23;
  static constexpr uint8_t kEncoderCcMin = 16;
  static constexpr uint8_t kEncoderCcMax = 23;
  // Observed SMC-Mixer pitch bend maximum.
  static constexpr int32_t kFaderRawMaximum = 16256;
  // One physical fader step in raw units for pickup acquisition.
  static constexpr int32_t kFaderAcquireStep = 128;

  MidiService *midiService_;
  Player *player_;
  bool enabled_;
  bool started_;
  uint8_t selectedChannel_;
  bool playHeld_;
  bool stopHeld_;
  bool playerObserverAttached_;
  bool selectHeld_[kFaderCount];
  // Solo toggle state and whether the solo logic currently mutes the channel.
  bool soloed_[kFaderCount];
  bool soloMuted_[kFaderCount]{};
  uint32_t soloMuteRevision_[kFaderCount]{};
  // Last lamp state sent per channel: -1 unknown (force), 0 clear, 1 lit.
  int8_t lastMuteLed_[kFaderCount];
  int8_t lastSoloLed_[kFaderCount];
  // Last transport lamp state sent: -1 unknown (force), 0 clear, 1 lit.
  int8_t lastPlayLed_;
  int8_t lastStopLed_;
  FaderState faders_[kFaderCount];
};
