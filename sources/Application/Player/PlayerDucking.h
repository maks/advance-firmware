/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2025 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _PLAYER_DUCKING_H_
#define _PLAYER_DUCKING_H_

#include "Application/Instruments/I_Instrument.h"
#include "Application/Model/Project.h"
#include "Song.h"

namespace PlayerDucking {

// Resolves which channels duck for a note started on sourceChannel
// (0-based). Only a successful new note or retrigger triggers ducking;
// tied notes continue the previous note and do not retrigger.
//
// For every target channel whose duck source is sourceChannel, the target
// channel, depth (0-100) and release time (ms) are written to the output
// arrays, which must hold SONG_CHANNEL_COUNT entries each, and the number
// of targets is returned. Project::GetDuckSource() already rejects
// self-routing and invalid source values, so a channel never ducks itself.
inline int ResolveTargets(const Project &project, I_Instrument *instrument,
                          int sourceChannel, InstrumentStartMode mode,
                          int *targetChannels, int *depths, int *releaseMs) {
  if (instrument == nullptr || mode == InstrumentStartMode::TiedNote) {
    return 0;
  }

  // Stored sources are 1-based channel numbers; 0 means off and can never
  // match a real source channel.
  const int source = sourceChannel + 1;
  int count = 0;
  for (int target = 0; target < SONG_CHANNEL_COUNT; ++target) {
    if (project.GetDuckSource(target) != source) {
      continue;
    }
    targetChannels[count] = target;
    depths[count] = project.GetDuckDepth(target);
    // The release variable is stored in 10ms units; the outputs stay in ms.
    releaseMs[count] = project.GetDuckRelease(target) * 10;
    ++count;
  }
  return count;
}

} // namespace PlayerDucking

#endif