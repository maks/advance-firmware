/*
 * SPDX-License-Identifier: GPL-3.0-only
 */

#pragma once
#include "Application/Instruments/I_Instrument.h"

class SDSamplerInstrument : public I_Instrument {
public:
  bool ImportAsset(const char *, const char *, bool) { return false; }
  const char *GetAssetPath() const { return ""; }
};
