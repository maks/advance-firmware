/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */
#include "Application/Views/BaseClasses/VuMeterState.h"
#include "doctest/doctest.h"
#include <limits>

namespace {
constexpr int32_t CanonicalMax = 159;
}

TEST_CASE("VU peaks capture transients and hold before falling") {
  VuMeterPeakState peak;
  UpdateVuMeterPeak(peak, 100, 0, CanonicalMax);
  CHECK(peak.level == 100);
  CHECK(peak.holdFrames == VuPeakHoldFrames);

  UpdateVuMeterPeak(peak, 0, VuPeakHoldFrames - 1, CanonicalMax);
  CHECK(peak.level == 100);
  CHECK(peak.holdFrames == 1);

  UpdateVuMeterPeak(peak, 0, 1, CanonicalMax);
  CHECK(peak.level == 100);
  CHECK(peak.holdFrames == 0);

  UpdateVuMeterPeak(peak, 0, 1, CanonicalMax);
  CHECK(peak.level == 100 - VuPeakFallStep);

  UpdateVuMeterPeak(peak, 0, 10, CanonicalMax);
  CHECK(peak.level == 100 - 11 * VuPeakFallStep);

  // A new raw level takes precedence over the falling peak.
  UpdateVuMeterPeak(peak, 80, 1, CanonicalMax);
  CHECK(peak.level == 80);
  CHECK(peak.holdFrames == VuPeakHoldFrames);
}

TEST_CASE("Silent VU frames do not restart an expired peak") {
  VuMeterPeakState peak;
  UpdateVuMeterPeak(peak, 0, 10, CanonicalMax);
  CHECK(peak.level == 0);
  CHECK(peak.holdFrames == 0);

  UpdateVuMeterPeak(peak, 50, 0, CanonicalMax);
  UpdateVuMeterPeak(peak, 0, VuPeakHoldFrames, CanonicalMax);
  CHECK(peak.level == 50);
  CHECK(peak.holdFrames == 0);

  UpdateVuMeterPeak(peak, 0, 1, CanonicalMax);
  CHECK(peak.level == 50 - VuPeakFallStep);

  // Elapsed time is capped, and the peak never falls below the raw level.
  UpdateVuMeterPeak(peak, 0, 1000, CanonicalMax);
  CHECK(peak.level == 0);
}

TEST_CASE("VU elapsed frames handle counter wrap and long gaps") {
  const uint32_t previous = std::numeric_limits<uint32_t>::max() - 2;
  CHECK(VuMeterElapsedFrames(4, previous) == 7);
  CHECK(VuMeterElapsedFrames(300, 0) == VuPeakMaxElapsedFrames);
}

TEST_CASE("VU marker cells scale across meter heights") {
  VuMeterPeakState peak;
  peak.level = CanonicalMax;
  const int32_t heights[] = {7, 16, 32};
  for (int32_t height : heights) {
    const int32_t stepScale = height == 32 ? 2 : 1;
    const int32_t meterMax = height * VuBarsPerCell - stepScale;
    CHECK(VuMeterMarkerCell(peak, 0, meterMax, CanonicalMax) == height - 1);
  }
}

TEST_CASE("VU marker cells respect bar boundaries and tiny scaling") {
  VuMeterPeakState peak;
  peak.level = 100;
  const int32_t meterMax = 159;
  const int32_t cell = 10;
  CHECK(VuMeterMarkerCell(peak, 100, meterMax, CanonicalMax) == cell);
  CHECK(VuMeterMarkerCell(peak, 101, meterMax, CanonicalMax) == -1);

  peak.level = 1;
  CHECK(VuMeterMarkerCell(peak, 0, 9, CanonicalMax) == -1);
  CHECK(VuMeterMarkerCell(peak, 0, 0, CanonicalMax) == -1);

  peak.level = CanonicalMax + 1;
  CHECK(VuMeterMarkerCell(peak, 0, meterMax, CanonicalMax) == 15);
}

TEST_CASE("VU cell glyphs preserve marker and blank semantics") {
  CHECK(VuMeterCellGlyph(0, -1, 0) == 0);
  CHECK(VuMeterCellGlyph(20, 1, 1) == VuPeakMarkerGlyph);
  CHECK(VuMeterCellGlyph(20, 1, 0) == VuBarsPerCell);
  CHECK(VuMeterCellGlyph(20, 1, 2) == 0);
  CHECK(VuMeterCellGlyph(1, -1, 0) == 1);
  CHECK(VuMeterCellGlyph(20, -1, 1) == VuBarsPerCell);
}

TEST_CASE("VU render state keeps marker coordinates per view") {
  VuMeterViewState first;
  VuMeterViewState second;
  first.drawnLeftCell = 7;
  first.previousLeft = 20;
  CHECK(second.drawnLeftCell == -1);
  CHECK(second.previousLeft == 0);
}
