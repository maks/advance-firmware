/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#pragma once

#include "ControlSurfaceTypes.h"
#include "Externals/etl/include/etl/array.h"
#include <stdint.h>

// Number of host USB MIDI interface slots tracked. Matches CFG_TUH_MIDI on
// the Advance adapter (LP Mini plus SMC-Mixer on one hub).
static constexpr uint8_t kUsbHostMidiSlotCount = 2;

// Identity of one mounted USB MIDI host interface, indexed by the TinyUSB
// host MIDI interface slot.
struct UsbHostMidiPortRecord {
  bool mounted = false;
  // Increments on every mount and every invalidation. Work tagged with a stale
  // generation is rejected before it reaches a port.
  uint32_t mountGeneration = 0;
  // Global mount sequence. Lower values mount earlier across slot reuse.
  uint32_t mountOrder = 0;
  uint8_t interfaceNumber = 0xFF;
  uint8_t rxCableCount = 0;
  uint8_t txCableCount = 0;
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  UsbHostControlSurfaceType surfaceType = USB_HOST_CONTROL_SURFACE_NONE;
};

// One surface-to-interface binding. Valid only while the bound port is still
// mounted at the same mount generation.
struct ControlSurfacePortBinding {
  bool operator==(const ControlSurfacePortBinding &) const = default;
  bool bound = false;
  uint8_t slot = 0;
  uint32_t mountGeneration = 0;
  UsbHostControlSurfaceType surfaceType = USB_HOST_CONTROL_SURFACE_NONE;
};

enum class UsbHostMidiRouteTarget : uint8_t {
  Drop,        // Stale, unbound, or drained by a cable rule.
  OrdinaryIn,  // Ordinary RX owner; deliver to the ordinary input path.
  GridSurface, // Grid surface first; ordinary fallback per the route.
  SmcMixer,    // SMC-Mixer surface only; never falls through.
};

struct UsbHostMidiRoute {
  UsbHostMidiRouteTarget target = UsbHostMidiRouteTarget::Drop;
  // True when an unconsumed grid-surface message should continue into the
  // ordinary input path because this slot owns ordinary RX.
  bool ordinaryFallback = false;
};

// Recognizes control surfaces from USB identity and decodes complete USB-MIDI
// 1.0 packets. Pure functions shared by the adapter and the host tests.
namespace UsbHostMidiIdentity {

UsbHostControlSurfaceType SurfaceTypeFor(uint16_t vendorId, uint16_t productId);

// Validates a 4-byte USB-MIDI packet (CIN header plus payload), including
// agreement between the CIN and the status byte. SysEx fragments and cable
// event messages are rejected because ordinary input has no consumer for
// them. Returns the assembled 3-byte MIDI message on success; data2 is set to
// MidiMessage::UNUSED_BYTE for messages with one data byte.
bool DecodePacket(const uint8_t packet[4], uint8_t &status, uint8_t &data1,
                  uint8_t &data2);

} // namespace UsbHostMidiIdentity

// Tracks mounted USB MIDI host ports, binds control surfaces to them, and
// routes received messages. Reconcile after a port mount/unmount or a control
// surface setting change, then route every received message. Intended for
// single-threaded use from the USB task; readers on other tasks must treat the
// published state as a synchronized snapshot.
class ControlSurfaceBindings {
public:
  static constexpr uint8_t kInvalidSlot = 0xFF;

  ControlSurfaceBindings() = default;

  // Port table management.
  void OnPortMounted(uint8_t slot, uint8_t interfaceNumber, uint16_t vendorId,
                     uint16_t productId, uint8_t rxCableCount,
                     uint8_t txCableCount);
  void OnPortUmounted(uint8_t slot);
  // Invalidates every host record, for example on a USB role change.
  void OnAllPortsRemoved();

  // Re-applies the Auto/Off policy to the current port table. Returns true
  // when a surface binding or the ordinary RX owner changed.
  bool Reconcile(bool surfacesEnabled);

  // Routing decision for one received message. The cable number is the packet
  // header cable nibble.
  UsbHostMidiRoute RouteMessage(uint8_t slot, uint8_t cable) const;

  // Ordinary host TX destination for a queued message. Channel messages
  // prefer a second cable where the port exposes one. Returns false when no
  // eligible port is mounted.
  bool ResolveTxTarget(bool channelMessage, uint8_t &slot,
                       uint32_t &mountGeneration, uint8_t &cable) const;
  bool IsTxTargetMounted(uint8_t slot, uint32_t mountGeneration) const;

  // TX destination for SMC-Mixer feedback: its second virtual MIDI cable when
  // available, falling back to cable 0 for one-cable devices.
  // Returns false when no valid SMC binding exists.
  bool ResolveSmcTxTarget(uint8_t &slot, uint32_t &mountGeneration,
                          uint8_t &cable) const;

  const ControlSurfacePortBinding &GridBinding() const { return gridBinding_; }
  const ControlSurfacePortBinding &SmcBinding() const { return smcBinding_; }
  uint8_t OrdinaryRxSlot() const {
    return ordinaryRxSlot_ == kInvalidSlot ? kInvalidSlot : ordinaryRxSlot_;
  }
  bool GetPortRecord(uint8_t slot, UsbHostMidiPortRecord &record) const;
  bool AnyPortMounted() const;

private:
  bool IsBindingValid(const ControlSurfacePortBinding &binding) const;
  // Mounted slots sorted by mount order, terminated by kInvalidSlot.
  etl::array<uint8_t, kUsbHostMidiSlotCount + 1> OrderedMountedSlots() const;
  uint8_t FirstMountedSlotByOrder(UsbHostControlSurfaceType wantedType,
                                  bool excludeSurfaces, uint32_t &mountOrder,
                                  bool requireTx = false) const;
  static uint8_t TxCableFor(const UsbHostMidiPortRecord &record,
                            bool channelMessage,
                            UsbHostControlSurfaceType surfaceType);

  UsbHostMidiPortRecord ports_[kUsbHostMidiSlotCount];
  ControlSurfacePortBinding gridBinding_;
  ControlSurfacePortBinding smcBinding_;
  uint8_t ordinaryRxSlot_ = kInvalidSlot;
  uint32_t nextMountOrder_ = 1;
  // Last value passed to Reconcile: with surfaces off, recognized
  // controllers are eligible for ordinary RX and TX like any interface.
  bool surfacesEnabled_ = true;
};
