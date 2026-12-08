/*
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef PICOTRACKER_STREAM_SAMPLE_PAGES_H
#define PICOTRACKER_STREAM_SAMPLE_PAGES_H

#include "SampleStreamService.h"
#include "WavHeader.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>

// Two rolling pages for one renderer. The caller owns the PCM storage and
// keeps it alive until Drain() has completed on the control side.
class StreamSamplePages {
public:
  static constexpr uint32_t PageBytes = 32u * 1024u;
  static constexpr size_t PageCount = 2;

  struct Span {
    const int16_t *data = nullptr;
    uint32_t begin = 0;
    uint32_t end = 0;
  };

  void SetStorage(int16_t *storage) {
    for (size_t i = 0; i < PageCount; ++i) {
      pages_[i].data =
          storage ? storage + i * PageBytes / sizeof(int16_t) : nullptr;
    }
  }

  void Invalidate() {
    for (auto &page : pages_) {
      page.current = false;
    }
  }

  void Drain() {
    SampleStreamService::Wait(pending_);
    Invalidate();
  }

  bool Failed(uint32_t frame) const {
    for (const auto &page : pages_) {
      if (page.current && contains(page, frame) &&
          page.state.load(std::memory_order_acquire) == FailedState) {
        return true;
      }
    }
    return false;
  }

  Span Find(uint32_t frame) const {
    for (const auto &page : pages_) {
      if (page.current && page.state.load(std::memory_order_acquire) == Ready &&
          contains(page, frame)) {
        return {.data = page.data, .begin = page.begin, .end = page.end};
      }
    }
    return {};
  }

  // Submitting the current tap first gives it priority over lookahead.
  // protectedFrame is another tap in use by the caller.
  bool Request(const char *path, const StreamWavDescriptor &asset,
               uint32_t frame, uint32_t protectedFrame) {
    if (frame >= asset.frameCount || asset.channels == 0) {
      return false;
    }
    Page *available = nullptr;
    for (auto &page : pages_) {
      const uint8_t state = page.state.load(std::memory_order_acquire);
      if (page.current && contains(page, frame) &&
          (state == Loading || state == Ready)) {
        return true;
      }
      if (page.data && state != Loading &&
          (!page.current || state != Ready ||
           !contains(page, protectedFrame))) {
        if (!available || !page.current || state != Ready) {
          available = &page;
        }
      }
    }
    if (!available) {
      return false;
    }
    const uint32_t pageFrames = PageBytes / (asset.channels * sizeof(int16_t));
    const uint32_t begin = frame / pageFrames * pageFrames;
    const uint32_t frames = std::min(pageFrames, asset.frameCount - begin);
    uint32_t offset = 0;
    uint32_t bytes = 0;
    if (!asset.GetReadRange(begin, frames, offset, bytes)) {
      return false;
    }
    available->begin = begin;
    available->end = begin + frames;
    available->current = false;
    available->state.store(0, std::memory_order_relaxed);
    const bool submitted = SampleStreamService::Read(
        path, offset, available->data, bytes, available->state, pending_);
    available->current =
        submitted ||
        available->state.load(std::memory_order_acquire) == FailedState;
    return submitted;
  }

private:
  static constexpr uint8_t Loading = 1;
  static constexpr uint8_t Ready = 2;
  static constexpr uint8_t FailedState = 3;
  struct Page {
    int16_t *data = nullptr;
    uint32_t begin = 0;
    uint32_t end = 0;
    bool current = false;
    std::atomic<uint8_t> state{0};
  };

  static bool contains(const Page &page, uint32_t frame) {
    return frame >= page.begin && frame < page.end;
  }

  std::array<Page, PageCount> pages_{};
  std::atomic<uint16_t> pending_{0};
};

#endif
