/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#ifndef PICOTRACKER_SAMPLE_STREAM_SERVICE_H
#define PICOTRACKER_SAMPLE_STREAM_SERVICE_H

#include <atomic>
#include <cstdint>

class SampleStreamService {
public:
  static bool Start();
  // Pause new reads, drain queued work, and close all cached stream handles.
  static bool Flush();
  // Re-enable reads after the ownership session has been reconciled.
  static void Resume();
  static bool Read(const char *path, uint32_t offset, void *destination,
                   uint32_t bytes, std::atomic<uint8_t> &state,
                   std::atomic<uint16_t> &pending);
  static void Wait(std::atomic<uint16_t> &pending);
  // Called from lifecycle/UI code only, after stopping new requests.
  static void Release(std::atomic<uint16_t> &pending,
                      const char *path = nullptr);
};

#endif
