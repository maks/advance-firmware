/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * The Advance view-state and redraw changes are GPL-3.0-only.
 *
 * This file is part of the picoTracker firmware
 */
#ifndef VU_METER_STATE_H
#define VU_METER_STATE_H

#include "UIFramework/SimpleBaseClasses/EventManager.h"
#include <algorithm>
#include <limits>
#include <stdint.h>

constexpr uint32_t VuPeakHoldFrames = PICO_CLOCK_HZ;
constexpr int32_t VuPeakFallStep = 3;
constexpr uint32_t VuPeakMaxElapsedFrames = 255;
constexpr int32_t VuBarsPerCell = 10;
// Glyph IDs 0-10 are ordinary bar levels; use a separate ID for the thin
// marker.
constexpr int32_t VuPeakMarkerGlyph = VuBarsPerCell + 1;

static_assert(VuBarsPerCell * std::numeric_limits<uint8_t>::max() <=
                  std::numeric_limits<int16_t>::max(),
              "Scaled VU bars must fit in int16_t");
static_assert(VuPeakHoldFrames <= std::numeric_limits<uint16_t>::max(),
              "VU peak hold must fit uint16_t");

// Peaks are kept in the canonical bar domain, independently of the displayed
// meter height. The frame counter is shared because it only measures time.
struct VuMeterPeakState {
  int16_t level = 0;
  uint16_t holdFrames = 0;
};

// Rendering coordinates and previous glyphs belong to one View instance. In
// particular, drawn cells cannot be shared between different meter heights.
struct VuMeterViewState {
  int16_t previousLeft = 0;
  int16_t previousRight = 0;
  int16_t drawnLeftCell = -1;
  int16_t drawnRightCell = -1;
};

inline uint32_t VuMeterElapsedFrames(uint32_t frame, uint32_t previousFrame) {
  // Unsigned subtraction also handles the animation counter wrapping.
  return std::min<uint32_t>(frame - previousFrame, VuPeakMaxElapsedFrames);
}

inline void UpdateVuMeterPeak(VuMeterPeakState &peak, int32_t rawBars,
                              uint32_t elapsedFrames, int32_t canonicalMax) {
  if (canonicalMax <= 0 || canonicalMax > std::numeric_limits<int16_t>::max()) {
    peak.level = 0;
    peak.holdFrames = 0;
    return;
  }

  rawBars = std::clamp<int32_t>(rawBars, 0, canonicalMax);
  elapsedFrames = std::min<uint32_t>(elapsedFrames, VuPeakMaxElapsedFrames);

  // Do not restart the hold timer on every silent frame while there is no
  // peak to hold.
  if (rawBars == 0 && peak.level == 0) {
    return;
  }

  if (rawBars >= peak.level) {
    // Capture the raw level so short transients are not lost to VU inertia.
    peak.level = static_cast<int16_t>(rawBars);
    peak.holdFrames = static_cast<uint16_t>(VuPeakHoldFrames);
    return;
  }

  // Hold first, then fall towards the current level.
  const uint32_t held =
      std::min<uint32_t>(static_cast<uint32_t>(peak.holdFrames), elapsedFrames);
  peak.holdFrames = static_cast<uint16_t>(peak.holdFrames - held);
  const uint32_t fallFrames = elapsedFrames - held;

  if (fallFrames > 0) {
    const int32_t fallen = static_cast<int32_t>(peak.level) -
                           static_cast<int32_t>(fallFrames) * VuPeakFallStep;
    peak.level = static_cast<int16_t>(std::max<int32_t>(fallen, rawBars));
  }
}

inline int32_t VuMeterMarkerCell(const VuMeterPeakState &peak, int32_t bars,
                                 int32_t meterMax, int32_t canonicalMax) {
  if (meterMax <= 0 || canonicalMax <= 0) {
    return -1;
  }
  const int32_t peakLevel = std::clamp<int32_t>(peak.level, 0, canonicalMax);
  if (peakLevel == 0) {
    return -1;
  }

  const int32_t scaledPeak = (peakLevel * meterMax) / canonicalMax;
  if (scaledPeak <= 0) {
    return -1;
  }
  const int32_t cell = scaledPeak / VuBarsPerCell;
  // The current bar wins when it reaches into the peak marker's cell.
  return (bars - VuBarsPerCell * cell > 0) ? -1 : cell;
}

inline int32_t VuMeterCellGlyph(int32_t bars, int32_t markerCell, int32_t row) {
  if (row == markerCell) {
    return VuPeakMarkerGlyph;
  }
  const int32_t level = bars - VuBarsPerCell * row;
  return std::clamp<int32_t>(level, 0, VuBarsPerCell);
}

#endif
