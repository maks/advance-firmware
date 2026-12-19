/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "ControlSurfaceBindings.h"
#include "Externals/etl/include/etl/array.h"
#include "Services/Midi/MidiMessage.h"

namespace {
constexpr uint16_t kAkaiVendorId = 0x09E8;
constexpr uint16_t kApcMiniMk2ProductId = 0x004F;
constexpr uint16_t kNovationVendorId = 0x1235;
constexpr uint16_t kLaunchpadMiniMk3ProductId = 0x0113;
// M-VAVE SMC-Mixer in DAW mode (Mackie Control), observed USB identity.
constexpr uint16_t kSmcMixerVendorId = 0x4353;
constexpr uint16_t kSmcMixerProductId = 0x4B4D;

// The SMC-Mixer duplicates DAW traffic across both MIDI cables. Bind its
// controls to cable 0 and drain cable 1.
constexpr uint8_t kSmcMixerRxCable = 0;
// Prefer the Master port for feedback. Both it and the Private port accept
// button LED messages.
constexpr uint8_t kSmcMixerTxCable = 1;

// USB-MIDI 1.0 cable event messages carry the cable number in the first
// payload byte; system real-time messages use the 0xF8..0xFF range.
constexpr uint8_t kCableEventMaxFirstByte = 0x0F;
constexpr uint8_t kSystemRealTimeMinStatus = 0xF8;
} // namespace

namespace UsbHostMidiIdentity {

UsbHostControlSurfaceType SurfaceTypeFor(uint16_t vendorId,
                                         uint16_t productId) {
  if ((vendorId == kAkaiVendorId) && (productId == kApcMiniMk2ProductId)) {
    return USB_HOST_CONTROL_SURFACE_APC_MINI_MK2;
  }

  if ((vendorId == kNovationVendorId) &&
      (productId == kLaunchpadMiniMk3ProductId)) {
    return USB_HOST_CONTROL_SURFACE_LAUNCHPAD_MINI_MK3;
  }

  if ((vendorId == kSmcMixerVendorId) && (productId == kSmcMixerProductId)) {
    return USB_HOST_CONTROL_SURFACE_SMC_MIXER;
  }

  return USB_HOST_CONTROL_SURFACE_NONE;
}

bool DecodePacket(const uint8_t packet[4], uint8_t &status, uint8_t &data1,
                  uint8_t &data2) {
  const uint8_t cin = packet[0] & 0x0F;
  status = MidiMessage::UNUSED_BYTE;
  data1 = MidiMessage::UNUSED_BYTE;
  data2 = MidiMessage::UNUSED_BYTE;

  switch (cin) {
  case 0x8: // Note off data: [status, note, velocity]
  case 0x9: // Note on data: [status, note, velocity]
  case 0xA: // Poly pressure aftertouch: [status, note, pressure]
    if ((packet[1] >> 4) != cin) {
      return false;
    }
    status = packet[1];
    data1 = packet[2];
    data2 = packet[3];
    return true;

  case 0xB: {
    // Control change and pitch bend share this CIN: [status, data1, data2].
    const uint8_t statusType = packet[1] & 0xF0;
    if ((statusType != 0xB0) && (statusType != MidiMessage::MIDI_PITCH_BEND)) {
      return false;
    }
    status = packet[1];
    data1 = packet[2];
    data2 = packet[3];
    return true;
  }

  case 0xC: { // Program change data: [status, program]
    if ((packet[1] >> 4) != 0xC) {
      return false;
    }
    status = packet[1];
    data1 = packet[2];
    return true;
  }

  case 0xD: { // Channel pressure, cable events, or system real-time.
    const uint8_t first = packet[1];
    if (first >= kSystemRealTimeMinStatus) {
      // System real-time messages carry no data bytes.
      status = first;
      return true;
    }
    if ((first >= 0xD0) && (first <= 0xDF)) {
      // Channel pressure: [status, pressure]
      status = first;
      data1 = packet[2];
      return true;
    }
    if (first <= kCableEventMaxFirstByte) {
      // Cable event command; ordinary input has no consumer.
      return false;
    }
    return false;
  }

  case 0xE: { // System common: [status, data1, data2]
    const uint8_t first = packet[1];
    // Device quirk: the SMC-Mixer labels its fader pitch bends with CIN 0xE
    // instead of the specified CIN 0xB. Accept channel-voice statuses here so
    // its faders (and any similarly mislabelled control changes) survive.
    if ((first >= 0x80) && (first <= 0xEF)) {
      status = first;
      data1 = packet[2];
      data2 = packet[3];
      return true;
    }
    // SysEx terminators and undefined system common statuses are rejected.
    if ((first < 0xF1) || (first > 0xF4) || (first == 0xF7)) {
      return false;
    }
    status = first;
    data1 = packet[2];
    data2 = packet[3];
    return true;
  }

  case 0xF: { // Single byte: system real-time messages.
    // USB-MIDI 1.0 Table 4-1: CIN 0xF carries a single MIDI byte. Only
    // real-time statuses (0xF8..0xFF) are meaningful for ordinary input;
    // anything else, such as a SysEx terminator, is rejected.
    const uint8_t first = packet[1];
    if (first < kSystemRealTimeMinStatus) {
      return false;
    }
    status = first;
    return true;
  }

  default:
    // System common (CIN 0x2..0x3), SysEx fragments (CIN 0x4..0x7), and
    // reserved CINs are dropped: ordinary input has no consumer for them.
    return false;
  }
}

} // namespace UsbHostMidiIdentity

void ControlSurfaceBindings::OnPortMounted(
    uint8_t slot, uint8_t interfaceNumber, uint16_t vendorId,
    uint16_t productId, uint8_t rxCableCount, uint8_t txCableCount) {
  if (slot >= kUsbHostMidiSlotCount) {
    return;
  }

  UsbHostMidiPortRecord &record = ports_[slot];
  record.mounted = true;
  record.mountGeneration++;
  record.mountOrder = nextMountOrder_++;
  record.interfaceNumber = interfaceNumber;
  record.rxCableCount = rxCableCount;
  record.txCableCount = txCableCount;
  record.vendorId = vendorId;
  record.productId = productId;
  record.surfaceType = UsbHostMidiIdentity::SurfaceTypeFor(vendorId, productId);
}

void ControlSurfaceBindings::OnPortUmounted(uint8_t slot) {
  if ((slot >= kUsbHostMidiSlotCount) || !ports_[slot].mounted) {
    return;
  }

  ports_[slot].mounted = false;
  // Invalidate the slot so work tagged with the old generation is rejected.
  ports_[slot].mountGeneration++;
  ports_[slot].interfaceNumber = 0xFF;
  ports_[slot].surfaceType = USB_HOST_CONTROL_SURFACE_NONE;

  // Bindings on this port stop being valid immediately.
  if (gridBinding_.bound && (gridBinding_.slot == slot)) {
    gridBinding_ = ControlSurfacePortBinding{};
  }
  if (smcBinding_.bound && (smcBinding_.slot == slot)) {
    smcBinding_ = ControlSurfacePortBinding{};
  }
  if (ordinaryRxSlot_ == slot) {
    ordinaryRxSlot_ = kInvalidSlot;
  }
}

void ControlSurfaceBindings::OnAllPortsRemoved() {
  for (UsbHostMidiPortRecord &record : ports_) {
    if (record.mounted) {
      record.mountGeneration++;
    }
    record.mounted = false;
    record.interfaceNumber = 0xFF;
    record.surfaceType = USB_HOST_CONTROL_SURFACE_NONE;
  }
  gridBinding_ = ControlSurfacePortBinding{};
  smcBinding_ = ControlSurfacePortBinding{};
  ordinaryRxSlot_ = kInvalidSlot;
  nextMountOrder_ = 1;
}

bool ControlSurfaceBindings::IsBindingValid(
    const ControlSurfacePortBinding &binding) const {
  if (!binding.bound || (binding.slot >= kUsbHostMidiSlotCount)) {
    return false;
  }

  const UsbHostMidiPortRecord &record = ports_[binding.slot];
  return record.mounted && (record.mountGeneration == binding.mountGeneration);
}

etl::array<uint8_t, kUsbHostMidiSlotCount + 1>
ControlSurfaceBindings::OrderedMountedSlots() const {
  // One element beyond the slot count so the terminator below always fits,
  // even when every slot is mounted.
  etl::array<uint8_t, kUsbHostMidiSlotCount + 1> slots{};
  uint8_t count = 0;
  for (uint8_t slot = 0; slot < kUsbHostMidiSlotCount; slot++) {
    if (ports_[slot].mounted) {
      slots[count++] = slot;
    }
  }
  // Insertion sort by mount order; the slot count is tiny.
  for (uint8_t i = 1; i < count; i++) {
    const uint8_t value = slots[i];
    uint8_t j = i;
    while ((j > 0) &&
           (ports_[slots[j - 1]].mountOrder > ports_[value].mountOrder)) {
      slots[j] = slots[j - 1];
      j--;
    }
    slots[j] = value;
  }
  slots[count] = kInvalidSlot;
  return slots;
}

uint8_t ControlSurfaceBindings::FirstMountedSlotByOrder(
    UsbHostControlSurfaceType wantedType, bool excludeSurfaces,
    uint32_t &mountOrder) const {
  uint8_t bestSlot = kInvalidSlot;
  mountOrder = 0;
  for (uint8_t slot = 0; slot < kUsbHostMidiSlotCount; slot++) {
    const UsbHostMidiPortRecord &record = ports_[slot];
    if (!record.mounted) {
      continue;
    }
    if (excludeSurfaces &&
        (record.surfaceType != USB_HOST_CONTROL_SURFACE_NONE)) {
      continue;
    }
    if (wantedType != USB_HOST_CONTROL_SURFACE_NONE &&
        record.surfaceType != wantedType) {
      continue;
    }
    if ((bestSlot == kInvalidSlot) || (record.mountOrder < mountOrder)) {
      bestSlot = slot;
      mountOrder = record.mountOrder;
    }
  }
  return bestSlot;
}

bool ControlSurfaceBindings::Reconcile(bool surfacesEnabled) {
  bool changed = false;

  if (!IsBindingValid(gridBinding_)) {
    if (gridBinding_.bound) {
      changed = true;
    }
    gridBinding_ = ControlSurfacePortBinding{};
  }
  if (!IsBindingValid(smcBinding_)) {
    if (smcBinding_.bound) {
      changed = true;
    }
    smcBinding_ = ControlSurfacePortBinding{};
  }

  if (surfacesEnabled) {
    if (!gridBinding_.bound) {
      // Bind the earliest-mounted recognized grid. A second grid never
      // replaces the first and waits for a binding instead.
      for (uint8_t candidate : OrderedMountedSlots()) {
        if (candidate == kInvalidSlot) {
          break;
        }
        const UsbHostMidiPortRecord &record = ports_[candidate];
        if ((record.surfaceType ==
             USB_HOST_CONTROL_SURFACE_LAUNCHPAD_MINI_MK3) ||
            (record.surfaceType == USB_HOST_CONTROL_SURFACE_APC_MINI_MK2)) {
          gridBinding_.bound = true;
          gridBinding_.slot = candidate;
          gridBinding_.mountGeneration = record.mountGeneration;
          gridBinding_.surfaceType = record.surfaceType;
          changed = true;
          break;
        }
      }
    }

    if (!smcBinding_.bound) {
      uint32_t order = 0;
      const uint8_t slot = FirstMountedSlotByOrder(
          USB_HOST_CONTROL_SURFACE_SMC_MIXER, false, order);
      if (slot != kInvalidSlot) {
        smcBinding_.bound = true;
        smcBinding_.slot = slot;
        smcBinding_.mountGeneration = ports_[slot].mountGeneration;
        smcBinding_.surfaceType = USB_HOST_CONTROL_SURFACE_SMC_MIXER;
        changed = true;
      }
    }
  } else {
    if (gridBinding_.bound || smcBinding_.bound) {
      gridBinding_ = ControlSurfacePortBinding{};
      smcBinding_ = ControlSurfacePortBinding{};
      changed = true;
    }
  }

  // Ordinary RX owner: the earliest-mounted generic interface; with surfaces
  // enabled the bound grid is the fallback so its unconsumed messages keep
  // passing through. With surfaces off, any mounted interface is eligible.
  uint8_t rxSlot = kInvalidSlot;
  if (surfacesEnabled) {
    uint32_t order = 0;
    rxSlot =
        FirstMountedSlotByOrder(USB_HOST_CONTROL_SURFACE_NONE, true, order);
    if ((rxSlot == kInvalidSlot) && IsBindingValid(gridBinding_)) {
      rxSlot = gridBinding_.slot;
    }
  } else {
    uint32_t order = 0;
    rxSlot =
        FirstMountedSlotByOrder(USB_HOST_CONTROL_SURFACE_NONE, false, order);
  }

  if (rxSlot != ordinaryRxSlot_) {
    ordinaryRxSlot_ = rxSlot;
    changed = true;
  }

  return changed;
}

UsbHostMidiRoute ControlSurfaceBindings::RouteMessage(uint8_t slot,
                                                      uint8_t cable) const {
  UsbHostMidiRoute route;
  if ((slot >= kUsbHostMidiSlotCount) || !ports_[slot].mounted) {
    return route;
  }

  if (IsBindingValid(smcBinding_) && (smcBinding_.slot == slot)) {
    // The SMC-Mixer duplicates its DAW traffic on cable 1; drain it.
    if (cable != kSmcMixerRxCable) {
      return route;
    }
    route.target = UsbHostMidiRouteTarget::SmcMixer;
    return route;
  }

  if (IsBindingValid(gridBinding_) && (gridBinding_.slot == slot)) {
    route.target = UsbHostMidiRouteTarget::GridSurface;
    route.ordinaryFallback = (ordinaryRxSlot_ == slot);
    return route;
  }

  if (ordinaryRxSlot_ == slot) {
    route.target = UsbHostMidiRouteTarget::OrdinaryIn;
    return route;
  }

  return route;
}

uint8_t
ControlSurfaceBindings::TxCableFor(const UsbHostMidiPortRecord &record,
                                   bool channelMessage,
                                   UsbHostControlSurfaceType surfaceType) {
  if (surfaceType == USB_HOST_CONTROL_SURFACE_APC_MINI_MK2) {
    return 0;
  }
  if (channelMessage && (record.txCableCount > 1u)) {
    return 1;
  }
  return 0;
}

bool ControlSurfaceBindings::ResolveTxTarget(bool channelMessage, uint8_t &slot,
                                             uint32_t &mountGeneration,
                                             uint8_t &cable) const {
  // Grid feedback traffic is bound to the grid port. The SMC-Mixer is
  // input-only and never receives feedback in the first release.
  if (IsBindingValid(gridBinding_)) {
    const UsbHostMidiPortRecord &record = ports_[gridBinding_.slot];
    slot = gridBinding_.slot;
    mountGeneration = gridBinding_.mountGeneration;
    cable = TxCableFor(record, channelMessage, gridBinding_.surfaceType);
    return true;
  }

  uint32_t order = 0;
  // Ordinary TX: earliest-mounted non-SMC interface. Recognized-but-unbound
  // controllers wait for a binding when surfaces are enabled; this table
  // cannot know the setting, so surface-typed ports are skipped here and the
  // caller falls back through the grid path when a binding exists.
  const uint8_t candidate =
      FirstMountedSlotByOrder(USB_HOST_CONTROL_SURFACE_NONE, true, order);
  if (candidate == kInvalidSlot) {
    return false;
  }

  const UsbHostMidiPortRecord &record = ports_[candidate];
  slot = candidate;
  mountGeneration = record.mountGeneration;
  cable = TxCableFor(record, channelMessage, USB_HOST_CONTROL_SURFACE_NONE);
  return true;
}

bool ControlSurfaceBindings::ResolveSmcTxTarget(uint8_t &slot,
                                                uint32_t &mountGeneration,
                                                uint8_t &cable) const {
  if (!IsBindingValid(smcBinding_)) {
    return false;
  }
  slot = smcBinding_.slot;
  mountGeneration = smcBinding_.mountGeneration;
  const UsbHostMidiPortRecord &record = ports_[slot];
  cable = (record.txCableCount > kSmcMixerTxCable) ? kSmcMixerTxCable
                                                   : kSmcMixerRxCable;
  return true;
}

bool ControlSurfaceBindings::IsTxTargetMounted(uint8_t slot,
                                               uint32_t mountGeneration) const {
  if (slot >= kUsbHostMidiSlotCount) {
    return false;
  }
  const UsbHostMidiPortRecord &record = ports_[slot];
  return record.mounted && (record.mountGeneration == mountGeneration);
}

bool ControlSurfaceBindings::GetPortRecord(
    uint8_t slot, UsbHostMidiPortRecord &record) const {
  if (slot >= kUsbHostMidiSlotCount) {
    return false;
  }
  record = ports_[slot];
  return true;
}

bool ControlSurfaceBindings::AnyPortMounted() const {
  for (const UsbHostMidiPortRecord &record : ports_) {
    if (record.mounted) {
      return true;
    }
  }
  return false;
}
