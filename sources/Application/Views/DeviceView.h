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

#ifndef _DEVICE_VIEW_H_
#define _DEVICE_VIEW_H_

#include "BaseClasses/UIActionField.h"
#include "BaseClasses/UIBigHexVarField.h"
#include "BaseClasses/UIIntVarField.h"
#include "BaseClasses/UIStaticField.h"
#include "BaseClasses/UISwatchField.h"
#include "FieldView.h"
#include "Foundation/Observable.h"
#include "ViewData.h"

class DeviceView : public FieldView, public I_Observer {
public:
  // The normal body starts below the two small-font information rows.
  GUIPoint GetAnchor() override { return GUIPoint(5, 0); }

  DeviceView(GUIWindow &w, ViewData *data);
  virtual ~DeviceView();

  virtual void ProcessButtonMask(unsigned short mask, bool pressed);
  virtual void DrawView();
  void AnimationUpdate() override;
  virtual void OnPlayerUpdate(PlayerEventType, unsigned int) {};
  virtual void OnFocus();
  void OnFocusLost() override;
  bool SaveConfigForExport();

  // Observer for action callback

  void Update(Observable &, I_ObservableData *);

protected:
private:
  void addSwatchField(ColorDefinition color, GUIPoint position);
  void drawSectionHeaders();

  etl::vector<UIStaticField, 1> staticField_;
  etl::vector<UIIntVarField, 10> intVarField_;
  etl::vector<UIActionField, 4> actionField_;
  etl::vector<UIBigHexVarField, 16> bigHexVarField_;
  etl::vector<UISwatchField, 16> swatchField_;
  bool configDirty_ = false;
  bool usbStreamInactive_ = false;
  char usbDiskActionName_[32] = "USB Disk: Off";
  uint8_t usbDiskActionIndex_ = 2;
  uint32_t usbDiskLastTransferCount_ = 0;
  uint8_t usbDiskActivityFrames_ = 0;
  uint8_t usbDiskAnimPhase_ = 0;
#if ENABLE_USB_MIDI_DEBUG
  // Temporary on-screen debug aids: cached USB host MIDI port table and
  // last-packet text.
  char usbMidiDebug_[64];
  char usbMidiRxDebug_[64];
#endif
};
#endif
