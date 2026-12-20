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

#ifndef _MIDI_SERVICE_H_
#define _MIDI_SERVICE_H_

#include "ControlSurface/ApcMiniMk2Surface.h"
#include "ControlSurface/ControlSurfaceBindings.h"
#include "ControlSurface/ControlSurfaceTypes.h"
#include "ControlSurface/IControlSurface.h"
#include "ControlSurface/LaunchpadMiniMk3Surface.h"
#include "ControlSurface/SmcMixerSurface.h"
#include "Externals/etl/include/etl/vector.h"
#include "Foundation/Observable.h"
#include "Foundation/T_Factory.h"
#include "Foundation/Variables/WatchedVariable.h"
#include "MidiInDevice.h"
#include "MidiOutDevice.h"
#include "System/Timer/Timer.h"
#include "UsbMidiDebugConfig.h"
#include <string>

#define MIDI_MAX_BUFFERS 20

class Project;

#if ENABLE_USB_MIDI_DEBUG
// Temporary debug aid for control-surface integration testing: a snapshot of
// the most recent USB host MIDI packet, recorded in the USB task and read by
// the GUI task for on-screen display.
struct UsbHostMidiDebugInfo {
  uint32_t packetCount = 0; // Packets seen, including failed validation.
  uint32_t dropCount = 0;   // Packets that failed packet validation.
  uint8_t slot = 0xFF;      // Host MIDI interface slot of the last packet.
  uint8_t cable = 0xFF;     // Cable nibble of the last packet.
  uint8_t packet[4] = {};   // Raw USB-MIDI 1.0 packet bytes.
  bool decoded = false;     // True when the last packet passed validation.
};
#endif

class MidiService : public T_Factory<MidiService>, public I_Observer {

public:
  MidiService();
  virtual ~MidiService();

  bool Init();
  void Close();
  bool Start();
  void Stop();

  //! player notification
  void OnPlayerStart();
  void OnPlayerStop();
  void RegisterActiveChannel(uint8_t channel);

  //! Queues a MidiMessage to the current time chunk
  void QueueMessage(MidiMessage &);
  void SendImmediate(MidiMessage &);
  void SendRawImmediate(const uint8_t *data, uint8_t len);
  void SendControlSurfaceImmediate(MidiMessage &);
  void SendControlSurfaceRawImmediate(const uint8_t *data, uint8_t len);
  //! Immediate send to the port bound to the SMC-Mixer surface (LED
  //! feedback). Dropped when no valid SMC binding exists.
  bool SendSmcMixerRawImmediate(const uint8_t *data, uint8_t len);
  //! Time chunk trigger
  void Trigger();
  void AdvancePlayQueue();

  //! Flush current queue to the output
  void Flush();

  //! Handle MIDI transport messages
  void OnMidiStart();
  void OnMidiStop();
  void OnMidiClock();
  void RefreshControlSurfaceSelection();
  void ReloadControlSurface();
  void LoadProjectSettings(const Project &project);
  // MIDI channel and program values are zero-based at the service boundary.
  void SetInputProgramForChannel(int midiChannel, uint8_t program);
  bool IsInputProgramSelected(int midiChannel, uint8_t program) const;
  bool HasControlSurfaceSongWindow() const;
  uint32_t GetControlSurfaceSongWindowOffset() const;
  uint32_t GetControlSurfaceSongWindowRowCount() const;

  //! USB host port lifecycle, reported by the adapter's TinyUSB callbacks.
  void OnUsbHostMidiPortMounted(uint8_t slot, uint8_t interfaceNumber,
                                uint16_t vendorId, uint16_t productId,
                                uint8_t rxCableCount, uint8_t txCableCount);
  void OnUsbHostMidiPortUmounted(uint8_t slot);
  void OnUsbHostRoleChanged();
  //! Routes one validated complete USB host MIDI message with its port
  //! identity: bound surface first, then the ordinary RX owner.
  void OnUsbHostMidiMessage(uint8_t slot, uint8_t cable, MidiMessage &message);
#if ENABLE_USB_MIDI_DEBUG
  //! Temporary debug: record the most recent raw USB host MIDI packet.
  void OnUsbHostMidiDebugPacket(uint8_t slot, const uint8_t packet[4],
                                bool decoded);
  UsbHostMidiDebugInfo GetUsbHostMidiDebugInfo() const;
#endif
  //! Resolves the ordinary/control-surface TX destination for a message that
  //! is about to be queued. Channel messages prefer a second cable where the
  //! port exposes one.
  bool ResolveUsbHostTxTarget(bool channelMessage, uint8_t &slot,
                              uint32_t &mountGeneration, uint8_t &cable);
  bool IsUsbHostTxTargetMounted(uint8_t slot, uint32_t mountGeneration);
  //! Resolves the TX destination for SMC-Mixer feedback.
  bool ResolveSmcUsbHostTxTarget(uint8_t &slot, uint32_t &mountGeneration,
                                 uint8_t &cable) const {
    return bindings_.ResolveSmcTxTarget(slot, mountGeneration, cable);
  }
  const ControlSurfaceBindings &GetControlSurfaceBindings() const {
    return bindings_;
  }

protected:
  etl::vector<MidiInDevice *, 2> inList_;
  etl::vector<MidiOutDevice *, 2> outList_;
  etl::vector<MidiInDevice *, 2> activeInDevices_;
  MidiOutDevice *usbControlSurfaceOutDevice_;

  virtual void Update(Observable &o, I_ObservableData *d);
  void onAudioTick();
  virtual void registerControlSurfaceInputs(IControlSurface &surface);
  void registerUsbControlSurfaceOutDevice(MidiOutDevice &device);

  // start the selected midi device
  void startDevice();

  // stop the selected midi device
  void stopDevice();

private:
  void flushOutQueue();
  void updateActiveDevicesList(unsigned short config);
  void updateActiveInputDevicesList(unsigned short config);
  void reconcileControlSurfaceSelection();
  void applyControlSurfaceBindings(bool surfacesEnabled);
  void onOrdinaryRxOwnerChanged();
  void feedOrdinaryHostMessage(MidiMessage &message);
  bool isUsbOutReservedForControlSurface(const MidiOutDevice *dev) const;
  bool isMessageAllowedWhileUsbReservedForControlSurface(
      MidiOutDevice *dev, const MidiMessage &message) const;

private:
  uint16_t activeMidiChannelMask_;
  etl::vector<MidiOutDevice *, 2> activeOutDevices_;

  etl::array<etl::vector<MidiMessage, MIDI_MAX_MESG_QUEUE>, MIDI_MAX_BUFFERS>
      queues_;

  int currentPlayQueue_;
  int currentOutQueue_;

  bool started_;
  bool sendSync_;
  ControlSurfaceBindings bindings_;
#if ENABLE_USB_MIDI_DEBUG
  UsbHostMidiDebugInfo usbHostMidiDebug_;
#endif
  // True while the previous reconcile observed a different ordinary RX owner.
  uint8_t lastOrdinaryRxSlot_;
  IControlSurface *gridSurface_;
  ControlSurfacePortBinding activeGridBinding_;
  ControlSurfacePortBinding activeSmcBinding_;
  SmcMixerSurface smcMixerSurface_;
  ApcMiniMk2Surface apcMiniMk2Surface_;
  LaunchpadMiniMk3Surface launchpadMiniMk3Surface_;
};
#endif
