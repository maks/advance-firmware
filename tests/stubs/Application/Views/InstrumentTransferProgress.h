#pragma once

#include "Application/Utils/DrawUtils.h"
#include <algorithm>
#include <cstdint>

class InstrumentTransferProgress {
public:
  static void Update(uint32_t, uint32_t) {}
  static bool IsCancellable() { return false; }
  static void RequestCancel() {}
  static bool IsCancelRequested() { return false; }
};
