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

#include "DeviceView.h"
#if defined(ADV)
#include "Adapters/adv/audio/tlv320aic3204.h"
#include "Adapters/adv/usb/usb_audio_handoff.h"
#include "Adapters/adv/usb/usb_disk.h"
#endif
#include "Application/AppWindow.h"
#include "Application/Model/FirmwareVersion.h"
#include "Application/Model/Scale.h"
#include "Application/Persistency/PersistencyService.h"
#include "Application/Utils/char.h"
#include "Application/Views/ModalDialogs/MessageBox.h"
#include "Application/Views/SampleEditorView.h"
#include "BaseClasses/UIActionField.h"
#include "BaseClasses/UIIntVarField.h"
#include "BaseClasses/UITempoField.h"
#include "Services/Audio/Audio.h"
#include "Services/Audio/AudioRecording.h"
#include "Services/Midi/MidiService.h"
#include "System/System/System.h"
#include "platform.h"
#include <nanoprintf.h>

#define ACTION_BOOTSEL MAKE_FOURCC('B', 'O', 'O', 'T')

#if ENABLE_USB_MIDI_DEBUG
namespace {

// Temporary debug aid for control-surface integration testing. Formats the
// USB host MIDI port table as e.g. "USB MIDI: 0:4353:4b4d SMC" per mounted
// interface, or "USB MIDI: none" when nothing is mounted.
const char *UsbHostSurfaceTag(UsbHostControlSurfaceType surfaceType) {
  switch (surfaceType) {
  case USB_HOST_CONTROL_SURFACE_APC_MINI_MK2:
    return "APC";
  case USB_HOST_CONTROL_SURFACE_LAUNCHPAD_MINI_MK3:
    return "LPMM3";
  case USB_HOST_CONTROL_SURFACE_SMC_MIXER:
    return "SMC";
  default:
    return "GEN";
  }
}

void FormatUsbHostMidiDebug(char *buffer, uint32_t len) {
  const ControlSurfaceBindings &bindings =
      MidiService::GetInstance()->GetControlSurfaceBindings();

  uint32_t used = npf_snprintf(buffer, len, "USB MIDI:");
  if (used >= len) {
    return;
  }

  bool any = false;
  for (uint8_t slot = 0; slot < kUsbHostMidiSlotCount; slot++) {
    UsbHostMidiPortRecord record;
    if (!bindings.GetPortRecord(slot, record) || !record.mounted) {
      continue;
    }
    any = true;
    const int written =
        npf_snprintf(buffer + used, len - used, " %u:%04x:%04x %s", slot,
                     static_cast<unsigned>(record.vendorId),
                     static_cast<unsigned>(record.productId),
                     UsbHostSurfaceTag(record.surfaceType));
    if ((written < 0) || (static_cast<uint32_t>(written) >= len - used)) {
      break;
    }
    used += static_cast<uint32_t>(written);
  }

  if (!any) {
    npf_snprintf(buffer + used, len - used, " none");
  }
}

// Temporary debug aid: formats the most recent raw USB host MIDI packet, e.g.
// "RX#123 DR0 s0c0 0BE02140" (packet count, drop count, slot, cable, packet
// bytes).
void FormatUsbHostMidiRxDebug(char *buffer, uint32_t len) {
  const UsbHostMidiDebugInfo info =
      MidiService::GetInstance()->GetUsbHostMidiDebugInfo();

  uint32_t used = npf_snprintf(buffer, len, "RX#%lu DR%lu s%uc%u ",
                               static_cast<unsigned long>(info.packetCount),
                               static_cast<unsigned long>(info.dropCount),
                               static_cast<unsigned>(info.slot),
                               static_cast<unsigned>(info.cable));
  for (uint32_t i = 0; (i < 4) && (used + 2 < len); i++) {
    used += static_cast<uint32_t>(
        npf_snprintf(buffer + used, len - used, "%02X", info.packet[i]));
  }
  if (!info.decoded && (used + 1 < len)) {
    npf_snprintf(buffer + used, len - used, " DRP");
  }
}

} // namespace
#endif

static void BootselCallback(View &v, ModalView &dialog) {
  if (dialog.GetReturnCode() == MBL_YES) {
    System *sys = System::GetInstance();
    sys->SystemBootloader();
  }
};

#if defined(ADV)
static void UsbDiskCallback(View &v, ModalView &dialog) {
  if (dialog.GetReturnCode() != MBL_YES) {
    return;
  }
  AppWindow *app = AppWindow::GetInstance();
  if (app == nullptr || !app->PrepareForUsbDiskAccess() ||
      !AdvSdAccessRequestEnable(true)) {
    if (app != nullptr && !AdvSdAccessReconciliationPending()) {
      app->CancelUsbDiskPreparation();
    }
    MessageBox *mb =
        MessageBox::Create(v, "Could not prepare USB disk", MBBF_OK);
    v.DoModal(mb);
  }
}
#endif

DeviceView::DeviceView(GUIWindow &w, ViewData *data) : FieldView(w, data) {

  GUIPoint position = GetAnchor();

  auto config = Config::GetInstance();

  Variable *v;

  position._y += 1;
  v = config->FindVariable(FourCC::VarMidiDevice);
  intVarField_.emplace_back(position, *v, "Output Device: %s", 0, 3, 1, 1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarMidiControlSurface);
  const int maxControlSurfaceValue =
      (v->GetListSize() > 0) ? v->GetListSize() - 1 : 0;
  intVarField_.emplace_back(position, *v, "Ctrl Surface: %s", 0,
                            maxControlSurfaceValue, 1, 1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarMidiSync);
  // just hardcode max of 1, as only settings are "off" & "send"
  intVarField_.emplace_back(position, *v, "Transport/Sync: %s", 0, 1, 1, 1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarMidiInputDevice);
  intVarField_.emplace_back(position, *v, "Input Device: %s", 0,
                            v->GetListSize() - 1, 1, 1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarRemoteUI);
  intVarField_.emplace_back(position, *v, "Remote UI: %s", 0, 1, 1, 1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarImportResampler);
  intVarField_.emplace_back(position, *v, "Import Resampler: %s", 1,
                            v->GetListSize() - 1, 1, 1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarBacklightLevel);
  // MIN brightness is 0xF (15)
  intVarField_.emplace_back(position, *v, "Display Brightness: %2.2X", 0xF,
                            0xFF, 1, 16);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarOutputVolume);
  intVarField_.emplace_back(position, *v, "Output Volume: %3d", 0, 100, 1, 5);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarAudioOutput);
  intVarField_.emplace_back(position, *v, "Audio Output: %s", 0,
                            v->GetListSize() - 1, 1, 1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 1;
  v = config->FindVariable(FourCC::VarInstrumentAudition);
  intVarField_.emplace_back(position, *v, "Instrument Audition: %s", 0, 1, 1,
                            1);
  fieldList_.insert(fieldList_.end(), &(*intVarField_.rbegin()));
  (*intVarField_.rbegin()).AddObserver(*this);

  position._y += 2;
  actionField_.emplace_back("Theme settings", FourCC::ActionShowTheme,
                            position);
  fieldList_.insert(fieldList_.end(), &(*actionField_.rbegin()));
  (*actionField_.rbegin()).AddObserver(*this);

  position._y += 2;
  actionField_.emplace_back("Update firmware", FourCC::ActionBootSelect,
                            position);
  fieldList_.insert(fieldList_.end(), &(*actionField_.rbegin()));
  (*actionField_.rbegin()).AddObserver(*this);

#if defined(ADV)
  position._y += 2;
  actionField_.emplace_back("USB Disk: Off", FourCC::ActionUsbDiskAccess,
                            position);
  fieldList_.insert(fieldList_.end(), &(*actionField_.rbegin()));
  (*actionField_.rbegin()).AddObserver(*this);
  usbDiskActionIndex_ = actionField_.size() - 1;
#endif

  // Keep Credits at its established row above the lower information strip.
  position._y = 17;
  actionField_.emplace_back("Credits", FourCC::ActionShowCredits, position);
  actionField_.back().SetTextRegion(TEXT_REGION_BODY_LOWER, 4, 17);
  fieldList_.insert(fieldList_.end(), &(*actionField_.rbegin()));
  (*actionField_.rbegin()).AddObserver(*this);

#if ENABLE_USB_MIDI_DEBUG
  FormatUsbHostMidiDebug(usbMidiDebug_, sizeof(usbMidiDebug_));
  FormatUsbHostMidiRxDebug(usbMidiRxDebug_, sizeof(usbMidiRxDebug_));
#endif
}

DeviceView::~DeviceView() {}

void DeviceView::ProcessButtonMask(unsigned short mask, bool pressed) {

  if (!pressed)
    return;

#if defined(ADV)
  AdvSdAccessSnapshot sdSnapshot;
  AdvSdAccessGetSnapshot(&sdSnapshot);
  if (sdSnapshot.state != ADV_SD_ACCESS_LOCAL &&
      (mask & (EPBM_PLAY | EPBM_NAV | EPBM_EDIT)) != 0) {
    return;
  }
  if (sdSnapshot.reconciliationPending &&
      (mask & (EPBM_PLAY | EPBM_EDIT)) != 0) {
    return;
  }
#endif

  FieldView::ProcessButtonMask(mask, pressed);

  if (mask & EPBM_EDIT) {
    if (mask & EPBM_PLAY) {
      // recording screen
      if (!Player::GetInstance()->IsRunning()) {
        switchToRecordView();
      }
    }
  } else if (mask & EPBM_NAV) {
    if (mask & EPBM_DOWN) {
      ViewType vt = VT_PROJECT;
      ViewEvent ve(VET_SWITCH_VIEW, &vt);
      SetChanged();
      NotifyObservers(&ve);
    }
  } else if (mask & EPBM_PLAY) {
    Player *player = Player::GetInstance();
    player->OnStartButton(PM_SONG, viewData_->songX_, false, viewData_->songX_);
  };
};

void DeviceView::AnimationUpdate() {
  ScreenView::AnimationUpdate();

#if ENABLE_USB_MIDI_DEBUG
  // Temporary debug aid: refresh the USB host MIDI port table line when the
  // mount state changes.
  char next[64];
  FormatUsbHostMidiDebug(next, sizeof(next));
  if (strcmp(next, usbMidiDebug_) != 0) {
    memcpy(usbMidiDebug_, next, sizeof(usbMidiDebug_));
    SetDirty(true);
  }
  FormatUsbHostMidiRxDebug(next, sizeof(next));
  if (strcmp(next, usbMidiRxDebug_) != 0) {
    memcpy(usbMidiRxDebug_, next, sizeof(usbMidiRxDebug_));
    SetDirty(true);
  }
#endif

#if defined(ADV)
  AdvSdAccessSnapshot sdSnapshot;
  AdvSdAccessGetSnapshot(&sdSnapshot);
  if (sdSnapshot.usbTransferCount != usbDiskLastTransferCount_) {
    usbDiskLastTransferCount_ = sdSnapshot.usbTransferCount;
    usbDiskActivityFrames_ = 15;
  } else if (usbDiskActivityFrames_ > 0) {
    --usbDiskActivityFrames_;
  }
  ++usbDiskAnimPhase_;
  static constexpr const char *kDots[4] = {"", ".", "..", "..."};
  const char *dots = kDots[(usbDiskAnimPhase_ >> 3) & 0x3];
  char diskNameBuf[32];
  const char *diskName = "USB Disk: Off";
  switch (sdSnapshot.state) {
  case ADV_SD_ACCESS_PREPARING:
    usbDiskActivityFrames_ = 0;
    diskName = "USB Disk: Preparing";
    break;
  case ADV_SD_ACCESS_EXPORTING:
    usbDiskActivityFrames_ = 0;
    npf_snprintf(diskNameBuf, sizeof(diskNameBuf), "USB Disk: Connecting%s",
                 dots);
    diskName = diskNameBuf;
    break;
  case ADV_SD_ACCESS_EXPORTED:
    if (sdSnapshot.ejectPending) {
      usbDiskActivityFrames_ = 0;
      diskName = "Eject on computer";
    } else if (usbDiskActivityFrames_ > 0) {
      npf_snprintf(diskNameBuf, sizeof(diskNameBuf), "USB Disk: Accessing%s",
                   dots);
      diskName = diskNameBuf;
    } else {
      diskName =
          sdSnapshot.writable ? "USB Disk: On - eject" : "USB Disk: Read-only";
    }
    break;
  case ADV_SD_ACCESS_RETURNING:
    usbDiskActivityFrames_ = 0;
    diskName = "USB Disk: Restoring";
    break;
  case ADV_SD_ACCESS_RECOVERY:
    usbDiskActivityFrames_ = 0;
    diskName = "USB Disk: Check card";
    break;
  case ADV_SD_ACCESS_LOCAL:
  default:
    usbDiskActivityFrames_ = 0;
    if (sdSnapshot.reconciliationPending) {
      diskName = "USB Disk: Reloading";
    } else if (!AdvUsbDeviceEnumerated() || !AdvSdCardMounted()) {
      diskName = "USB Disk: No host";
    } else if (Player::GetInstance()->IsRunning() || IsRecordingActive()) {
      diskName = "USB Disk: Busy";
    }
    break;
  }
  if (std::strcmp(diskName, usbDiskActionName_) != 0) {
    std::strncpy(usbDiskActionName_, diskName, sizeof(usbDiskActionName_) - 1);
    usbDiskActionName_[sizeof(usbDiskActionName_) - 1] = '\0';
    actionField_[usbDiskActionIndex_].SetName(usbDiskActionName_);
    SetDirty(true);
  }

  // Poll atomic USB state from the GUI task, including when playback is
  // stopped. USB callbacks must never draw or access view state directly.
  const bool inactive =
      usbMasterAudioOutputSelected() && !usbMasterAudioIsStreaming();
  if (inactive != usbStreamInactive_) {
    SetDirty(true);
  }
#endif
}

void DeviceView::DrawView() {

  Clear();

  GUITextProperties props;
  GUIPoint pos = GetTitlePosition();

  drawSectionHeaders();
  FieldView::Redraw();

  // Draw battery health
  pos._x = 1;
  pos._y = 1;
  SetColor(CD_NORMAL);
  DrawRegionString(TEXT_REGION_BODY_LOWER, pos._x, pos._y,
                   "Battery health:", props);

  pos._x += strlen("Battery health") + 1;
  int16_t soh = battery_health();
  char sohText[5];
  (soh < 0) ? npf_snprintf(sohText, sizeof(sohText), "%s", "NA")
            : npf_snprintf(sohText, sizeof(sohText), "%i%%", soh);
  SetColor(CD_NORMAL);
  DrawRegionString(TEXT_REGION_BODY_LOWER, pos._x, pos._y, sohText, props);

#if ENABLE_USB_MIDI_DEBUG
  // Temporary debug aids: USB host MIDI connection state and the most recent
  // raw packet. The info strip below the title is the only room left: the
  // BODY_LOWER strip holds just four normal-font rows and is fully used.
  SetColor(CD_INFO);
  DrawRegionString(TEXT_REGION_INFO, 0, 0, usbMidiRxDebug_, props);
  DrawRegionString(TEXT_REGION_INFO, 0, 1, usbMidiDebug_, props);
#endif

#if defined(ADV)
  usbStreamInactive_ =
      usbMasterAudioOutputSelected() && !usbMasterAudioIsStreaming();
  if (usbStreamInactive_) {
    pos._x = SCREEN_MAP_WIDTH + 1;
    pos._y = 19;
    DrawRegionString(TEXT_REGION_BODY_LOWER, pos._x, pos._y,
                     "USB stream inactive", props);
  }
#endif

  SetColor(CD_NORMAL);
  drawMap();

  pos._x = 1;
  pos._y = 3;

  const FirmwareVersionString buildString = FormatFirmwareRelease();
  SetColor(CD_NORMAL);
  DrawRegionString(TEXT_REGION_BODY_LOWER, pos._x, pos._y, buildString.c_str(),
                   props);
  pos._x += static_cast<int16_t>(buildString.size()) + 1;
  DrawRegionString(TEXT_REGION_BODY_LOWER, pos._x, pos._y, "EXP", props);
};

void DeviceView::Update(Observable &, I_ObservableData *data) {
  if (!hasFocus_) {
    return;
  }

  uintptr_t fourcc = (uintptr_t)data;

  UIField *focus = GetFocus();
  focus->ClearFocus();
  focus->Draw(w_);
  w_.Flush();
  focus->SetFocus();

  // Handle brightness changes directly
  if (fourcc == FourCC::VarBacklightLevel) {
    Config *config = Config::GetInstance();
    Variable *v = config->FindVariable(FourCC::VarBacklightLevel);
    if (v) {
      unsigned char brightness = (unsigned char)v->GetInt();
      System::GetInstance()->SetDisplayBrightness(brightness);
    }
    configDirty_ = true;
  }

  Player *player = Player::GetInstance();

  switch (fourcc) {
#if defined(ADV)
  case FourCC::ActionUsbDiskAccess: {
    AdvSdAccessSnapshot sdSnapshot;
    AdvSdAccessGetSnapshot(&sdSnapshot);
    if (sdSnapshot.reconciliationPending) {
      // The normal path reloads automatically; selecting the action retries a
      // failed reload without offering a RAM-preservation choice.
      if (AppWindow *app = AppWindow::GetInstance()) {
        app->RetryUsbDiskReload();
      }
      return;
    }
    if (sdSnapshot.state == ADV_SD_ACCESS_EXPORTED &&
        AdvUsbDeviceEnumerated()) {
      MessageBox *mb =
          MessageBox::Create(*this, "eject on computer \n when done", MBBF_OK);
      DoModal(mb);
      return;
    }
    if (sdSnapshot.state != ADV_SD_ACCESS_LOCAL) {
      MessageBox *mb =
          MessageBox::Create(*this,
                             sdSnapshot.state == ADV_SD_ACCESS_EXPORTED
                                 ? "Eject USB disk on computer first"
                                 : "USB disk session is not ready",
                             MBBF_OK);
      DoModal(mb);
      return;
    }
    if (Player::GetInstance()->IsRunning() || IsRecordingActive() ||
        IsSavingRecording()) {
      MessageBox *mb =
          MessageBox::Create(*this, "Stop playback/recording first", MBBF_OK);
      DoModal(mb);
      return;
    }
    if (!AdvUsbDeviceEnumerated() || !AdvSdCardMounted()) {
      MessageBox *mb = MessageBox::Create(
          *this, "Connect USB host and insert SD card", MBBF_OK);
      DoModal(mb);
      return;
    }
    MessageBox *mb =
        MessageBox::Create(*this, "USB disk pauses tracker use.",
                           "Eject on computer when done?", MBBF_YES | MBBF_NO);
    DoModal(mb, ModalViewCallback::create<&UsbDiskCallback>());
    return;
  }
#endif
  case FourCC::ActionBootSelect: {
    if (!player->IsRunning()) {
      MessageBox *mb = MessageBox::Create(*this, "Reboot and lose changes?",
                                          MBBF_YES | MBBF_NO);
      DoModal(mb, ModalViewCallback::create<&BootselCallback>());
    } else {
      MessageBox *mb = MessageBox::Create(*this, "Not while playing", MBBF_OK);
      DoModal(mb);
    }
    return;
  }
  case FourCC::ActionShowTheme: {
    ViewType vt = VT_THEME;
    ViewEvent ve(VET_SWITCH_VIEW, &vt);
    SetChanged();
    NotifyObservers(&ve);
    return;
  }
  case FourCC::ActionShowCredits: {
    ViewType vt = VT_CREDITS;
    ViewEvent ve(VET_SWITCH_VIEW, &vt);
    SetChanged();
    NotifyObservers(&ve);
    return;
  }
  case FourCC::VarLineOut: {
    MessageBox *mb =
        MessageBox::Create(*this, "Reboot for new Audio Level!", MBBF_OK);
    DoModal(mb);
    Config *config = Config::GetInstance();
    if (!config->Save()) {
      Trace::Error("DEVICEVIEW",
                   "Failed to save device config after line out change");
      configDirty_ = true;
    } else {
      Trace::Log("DEVICEVIEW", "Saved device config after line out change");
      configDirty_ = false;
    }
    break;
  }
  case FourCC::VarMidiDevice:
  case FourCC::VarMidiInputDevice:
  case FourCC::VarMidiControlSurface:
  case FourCC::VarMidiSync:
  case FourCC::VarRemoteUI:
  case FourCC::VarInstrumentAudition:
  case FourCC::VarImportResampler: {
    configDirty_ = true;
    break;
  }
  case FourCC::VarOutputVolume: {
    Config *config = Config::GetInstance();
    Variable *v = config->FindVariable(FourCC::VarOutputVolume);
    if (v) {
      Audio *audio = Audio::GetInstance();
      if (audio) {
        // This unfortunate name may get confused with the actual audio pipeline
        // mixer. It's not, this sets the driver output volume
        audio->SetMixerVolume(v->GetInt());
      }
    }
    configDirty_ = true;
    break;
  }
  case FourCC::VarAudioOutput: {
#if defined(ADV)
    Variable *output =
        Config::GetInstance()->FindVariable(FourCC::VarAudioOutput);
    const int mode = output != nullptr
                         ? output->GetInt()
                         : static_cast<int>(AudioOutputMode::Analog);
    const bool usbSelected = mode != static_cast<int>(AudioOutputMode::Analog);
    const bool analogEnabled = mode != static_cast<int>(AudioOutputMode::Usb);
    usbMasterAudioSetOutputSelected(usbSelected);
    tlv320_set_analog_output_enabled(analogEnabled);
#endif
    configDirty_ = true;
    break;
  }
  default:
    NInvalid;
    break;
  };
  focus->Draw(w_);
  isDirty_ = true;
};

void DeviceView::drawSectionHeaders() {
  GUITextProperties props;
  const GUIPoint anchor = GetAnchor();

  SetColor(CD_HILITE2);
  DrawRegionString(TEXT_REGION_BODY, anchor._x, anchor._y, "MIDI", props);
}

void DeviceView::addSwatchField(ColorDefinition color, GUIPoint position) {
  position._x -= 5;
  swatchField_.emplace_back(position, color);
  fieldList_.insert(fieldList_.end(), &(*swatchField_.rbegin()));
}

void DeviceView::OnFocus() { setTitle(etl::string<23>("Device")); }

bool DeviceView::SaveConfigForExport() {
#if defined(ADV)
  if (AdvSdAccessReconciliationPending()) {
    return false;
  }
#endif
  if (IsSavingRecording()) {
    Trace::Log("DEVICEVIEW",
               "Skipping device config save while recording is being saved");
    return false;
  }

  if (configDirty_) {
    Config *config = Config::GetInstance();
    if (!config->Save()) {
      Trace::Error("DEVICEVIEW", "Failed to save device config on focus lost");
      return false;
    }
    Trace::Log("DEVICEVIEW", "Saved device config on focus lost");
    configDirty_ = false;
  }
  return true;
}

void DeviceView::OnFocusLost() { (void)SaveConfigForExport(); }
