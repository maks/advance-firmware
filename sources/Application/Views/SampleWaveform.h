/*
 * SPDX-License-Identifier: BSD-3-Clause
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef SAMPLE_WAVEFORM_H
#define SAMPLE_WAVEFORM_H

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace SampleWaveform {
constexpr uint32_t SamplesPerColumn = 32;

// Build an approximate RMS overview directly from the loaded sample. Bound
// reads by the display resolution, not the sample length. Small/zoomed windows
// still use every frame. As before, stereo waveforms show the first channel.
inline void Build(const int16_t *samples, uint32_t channels, uint32_t start,
                  uint32_t end, uint8_t *output, uint32_t columns,
                  uint8_t height) {
  if (columns == 0) {
    return;
  }
  std::fill_n(output, columns, uint8_t{0});
  if (!samples || channels == 0 || end <= start) {
    return;
  }

  const uint32_t span = end - start;
  uint32_t first = 0;
  for (uint32_t column = 0; column < columns; ++column) {
    // Ceil boundaries match floor(relativeFrame * columns / span), including
    // empty columns when there are fewer frames than display columns.
    const uint32_t next = static_cast<uint32_t>(
        (static_cast<uint64_t>(column + 1) * span + columns - 1) / columns);
    const uint32_t count = std::min(next - first, SamplesPerColumn);
    if (count != 0) {
      uint32_t sumSquares = 0;
      for (uint32_t i = 0; i < count; ++i) {
        // Include both ends of each column and spread the remaining reads
        // across its full interval rather than only inspecting its beginning.
        const uint32_t offset =
            count == 1
                ? 0
                : static_cast<uint32_t>(static_cast<uint64_t>(i) *
                                        (next - first - 1) / (count - 1));
        const int32_t quant =
            samples[static_cast<size_t>(start + first + offset) * channels] >>
            8;
        sumSquares += quant * quant;
      }
      const float rms = std::sqrt(static_cast<float>(sumSquares) / count);
      output[column] = static_cast<uint8_t>(rms * height / 128.0f);
    }
    first = next;
  }
}

// Find attack onsets using bounded peak windows. A local floor is estimated
// from the quietest preceding window; the global relative threshold rejects
// low level noise while minimum spacing groups adjacent attack windows.
inline uint32_t DetectAttacks(const int16_t *samples, uint32_t channels,
                              uint32_t start, uint32_t end,
                              uint32_t windowFrames, uint32_t minSpacingFrames,
                              uint16_t absoluteThreshold,
                              uint8_t relativePeakPercent, uint32_t *outFrames,
                              uint32_t capacity) {
  if (!samples || channels == 0 || end <= start || windowFrames == 0 ||
      !outFrames || capacity == 0) {
    return 0;
  }

  uint32_t globalPeak = 0;
  for (uint32_t frame = start; frame < end; frame += windowFrames) {
    const uint32_t windowEnd = std::min(end, frame + windowFrames);
    uint32_t windowPeak = 0;
    for (uint32_t i = frame; i < windowEnd; ++i) {
      const int32_t value = samples[static_cast<size_t>(i) * channels];
      windowPeak = std::max(windowPeak,
                            static_cast<uint32_t>(value < 0 ? -value : value));
    }
    globalPeak = std::max(globalPeak, windowPeak);
  }
  if (globalPeak < absoluteThreshold) {
    return 0;
  }

  const uint32_t relativeThreshold =
      globalPeak * std::min<uint32_t>(relativePeakPercent, 100) / 100;
  const uint32_t baseThreshold =
      std::max<uint32_t>(absoluteThreshold, relativeThreshold);
  uint32_t quietest = 0;
  uint32_t previousPeak = 0;
  uint32_t count = 0;
  for (uint32_t frame = start; frame < end; frame += windowFrames) {
    const uint32_t windowEnd = std::min(end, frame + windowFrames);
    uint32_t windowPeak = 0;
    for (uint32_t i = frame; i < windowEnd; ++i) {
      const int32_t value = samples[static_cast<size_t>(i) * channels];
      windowPeak = std::max(windowPeak,
                            static_cast<uint32_t>(value < 0 ? -value : value));
    }

    const uint32_t threshold = std::max(
        baseThreshold, quietest > UINT32_MAX / 4 ? UINT32_MAX : quietest * 4);
    if (windowPeak >= threshold && previousPeak < threshold &&
        (count == 0 || frame - outFrames[count - 1] >= minSpacingFrames)) {
      if (count == capacity) {
        break;
      }
      outFrames[count++] = frame;
    }
    quietest = std::min(quietest, windowPeak);
    previousPeak = windowPeak;
  }
  return count;
}
} // namespace SampleWaveform

#endif
