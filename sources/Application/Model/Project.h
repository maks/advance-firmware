/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2018 Discodirt
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 *
 * Inherited BSD-licensed material remains BSD-3-Clause.
 * New original contributions by xiphonics, inc. are GPL-3.0-only.
 * Previously granted BSD permissions are preserved. See LICENSING.md.
 */

#ifndef _PROJECT_H_
#define _PROJECT_H_

#include "Application/Effects/ChorusFlangerOutputEffect.h"
#include "Application/Effects/CompressorOutputEffect.h"
#include "Application/Effects/DattorroReverbOutputEffect.h"
#include "Application/Effects/DelayOutputEffect.h"
#include "Application/Effects/OutputEffectConstants.h"
#include "Application/Instruments/InstrumentBank.h"
#include "Application/Model/TempoConstants.h"
#include "Application/Persistency/PersistencyService.h"
#include "Application/Persistency/Persistent.h"
#include "Foundation/Observable.h"
#include "Foundation/Types/Types.h"
#include "Foundation/Variables/StringVariable.h"
#include "Foundation/Variables/VariableContainer.h"
#include "Foundation/Variables/WatchedVariable.h"
#include "Song.h"

#define MAX_TAP 3

class Project : public Persistent, public VariableContainer, I_Observer {
public:
  static constexpr uint8_t MixerVolumeMaximum = 0xFF;

  Project(const char *name);
  ~Project();
  void Load(const char *name);
  void Purge();
  void PurgeInstruments();
  void PurgeSamples();

  Song song_;

  int GetMasterVolume();
  int GetLineInMixLevel();
  int GetChannelVolume(int channel);
  void SetChannelVolume(int channel, int volume);

  // Note-triggered ducking settings. Channels are 0-based. Sources are
  // stored 1-based (0 = off); GetDuckSource() rejects self-routing and
  // out-of-range values by returning 0. Depth is a percentage of gain
  // removed (0-100) and release is the time back to unity in 10ms units
  // (0-100, i.e. 0-1000ms).
  static constexpr int DuckDepthMaximum = 100;
  static constexpr int DuckReleaseMaximum = 100;
  int GetDuckSource(int channel) const;
  int GetDuckDepth(int channel) const;
  int GetDuckRelease(int channel) const;
  int GetChannelFXSend(int channel, int fx);
  int GetFXReturnVolume(int fx);
  int GetFXSend(int sourceFx, int destinationFx);
  OutputEffect *GetOutputEffect(int fx);
  const OutputEffect *GetOutputEffect(int fx) const;
  OutputEffect *GetCompressorEffect() { return &compressorEffect_; }
  bool IsMixRoutingDirty() const;
  void ClearMixRoutingDirty();
  bool Wrap();
  void OnTempoTap();
  void NudgeTempo(int value);
  int GetScale();
  uint8_t GetScaleRoot();
  int GetTempo(); // Takes nudging into account
  int GetTranspose();
  void GetProjectName(char *name);
  void SetProjectName(char *name);
  int32_t SampleInUse(etl::string<MAX_INSTRUMENT_FILENAME_LENGTH> filename);
  bool CanChangeInstrumentTypeWhilePlaying(uint8_t instrumentId) const;

  void Trigger();

  // I_Observer
  virtual void Update(Observable &o, I_ObservableData *d);

  InstrumentBank *GetInstrumentBank();

  // Persistent
  virtual void SaveContent(tinyxml2::XMLPrinter *printer);
  virtual void RestoreContent(PersistencyDocument *doc);

private:
  // Capacity note: 80 project/effect variables exist today; the 24
  // note-triggered ducking variables (8 channels x source/depth/release)
  // bring the total to 104. 128 leaves headroom for future additions.
  etl::vector<Variable *, 128> variables_;

  InstrumentBank instrumentBank_;
  NoneOutputEffect fx1Effect_;
  ChorusFlangerOutputEffect chorusFlangerEffect_;
  DelayOutputEffect delayEffect_;
  DattorroReverbOutputEffect reverbEffect_;
  CompressorOutputEffect compressorEffect_;
  OutputEffect *outputEffects_[OUTPUT_EFFECT_COUNT];
  int tempoNudge_;
  unsigned long lastTap_[MAX_TAP];
  unsigned int tempoTapCount_;
  char *name[MAX_PROJECT_NAME_LENGTH];

  // variables
  WatchedVariable tempo_;
  WatchedVariable masterVolume_;
  // Level of the live line input mixed into the master output. Zero mutes it
  // and releases the converter.
  WatchedVariable lineInMixLevel_;
  // Individual channel volume variables instead of using an array
  // as initialization of such a large array causes in constructors causes stack
  // overflow issues
  WatchedVariable channelVolume1_;
  WatchedVariable channelVolume2_;
  WatchedVariable channelVolume3_;
  WatchedVariable channelVolume4_;
  WatchedVariable channelVolume5_;
  WatchedVariable channelVolume6_;
  WatchedVariable channelVolume7_;
  WatchedVariable channelVolume8_;
  WatchedVariable channel1FX1Send_;
  WatchedVariable channel2FX1Send_;
  WatchedVariable channel3FX1Send_;
  WatchedVariable channel4FX1Send_;
  WatchedVariable channel5FX1Send_;
  WatchedVariable channel6FX1Send_;
  WatchedVariable channel7FX1Send_;
  WatchedVariable channel8FX1Send_;
  WatchedVariable channel1FX2Send_;
  WatchedVariable channel2FX2Send_;
  WatchedVariable channel3FX2Send_;
  WatchedVariable channel4FX2Send_;
  WatchedVariable channel5FX2Send_;
  WatchedVariable channel6FX2Send_;
  WatchedVariable channel7FX2Send_;
  WatchedVariable channel8FX2Send_;
  WatchedVariable channel1FX3Send_;
  WatchedVariable channel2FX3Send_;
  WatchedVariable channel3FX3Send_;
  WatchedVariable channel4FX3Send_;
  WatchedVariable channel5FX3Send_;
  WatchedVariable channel6FX3Send_;
  WatchedVariable channel7FX3Send_;
  WatchedVariable channel8FX3Send_;
  WatchedVariable channel1FX4Send_;
  WatchedVariable channel2FX4Send_;
  WatchedVariable channel3FX4Send_;
  WatchedVariable channel4FX4Send_;
  WatchedVariable channel5FX4Send_;
  WatchedVariable channel6FX4Send_;
  WatchedVariable channel7FX4Send_;
  WatchedVariable channel8FX4Send_;
  WatchedVariable fx1Volume_;
  WatchedVariable fx2Volume_;
  WatchedVariable fx3Volume_;
  WatchedVariable fx4Volume_;
  WatchedVariable fx1ToFX2Send_;
  WatchedVariable fx1ToFX3Send_;
  WatchedVariable fx1ToFX4Send_;
  WatchedVariable fx2ToFX3Send_;
  WatchedVariable fx2ToFX4Send_;
  WatchedVariable fx3ToFX4Send_;
  // Note-triggered ducking settings, one source/depth/release triple per
  // channel. Individual variables follow the channel volume pattern above:
  // initialising an array of these in a constructor causes stack overflow
  // issues on this target.
  WatchedVariable channelDuckSource1_;
  WatchedVariable channelDuckSource2_;
  WatchedVariable channelDuckSource3_;
  WatchedVariable channelDuckSource4_;
  WatchedVariable channelDuckSource5_;
  WatchedVariable channelDuckSource6_;
  WatchedVariable channelDuckSource7_;
  WatchedVariable channelDuckSource8_;
  WatchedVariable channelDuckDepth1_;
  WatchedVariable channelDuckDepth2_;
  WatchedVariable channelDuckDepth3_;
  WatchedVariable channelDuckDepth4_;
  WatchedVariable channelDuckDepth5_;
  WatchedVariable channelDuckDepth6_;
  WatchedVariable channelDuckDepth7_;
  WatchedVariable channelDuckDepth8_;
  WatchedVariable channelDuckRelease1_;
  WatchedVariable channelDuckRelease2_;
  WatchedVariable channelDuckRelease3_;
  WatchedVariable channelDuckRelease4_;
  WatchedVariable channelDuckRelease5_;
  WatchedVariable channelDuckRelease6_;
  WatchedVariable channelDuckRelease7_;
  WatchedVariable channelDuckRelease8_;
  Variable wrap_;
  Variable transpose_;
  Variable scale_;
  Variable scaleRoot_;
  StringWatchedVariable<MAX_PROJECT_NAME_LENGTH> projectName_;
  Variable previewVolume_;
  bool mixRoutingDirty_;
};

#endif
