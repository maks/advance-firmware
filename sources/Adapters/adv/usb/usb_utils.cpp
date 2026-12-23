/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * Inherited BSD-licensed material remains BSD-3-Clause.
 * New original contributions by xiphonics, inc. are GPL-3.0-only.
 * Previously granted BSD permissions are preserved. See LICENSING.md.
 */

#include "usb_utils.h"
#include "Adapters/adv/system/advUsbRoleManager.h"
#include "Adapters/adv/system/charger.h"
#include "Adapters/adv/usb/usb_audio_handoff.h"
#include "Adapters/adv/usb/usb_disk.h"
#include "FreeRTOS.h"
#include "Services/Midi/ControlSurface/ControlSurfaceBindings.h"
#include "Services/Midi/MidiMessage.h"
#include "Services/Midi/MidiService.h"
#include "System/Console/Trace.h"
#include "System/Profiler/DWTProfiler.h"
#include "device/dcd.h"
#include "host/hcd.h"
#include "queue.h"
#include "stm32h7xx.h"
#include "task.h"
#include "tusb.h"

#include <string.h>

namespace {
constexpr uint16_t kProfileOrderUsbMidiQueue = 90;
// Launchpad Mini control-surface RGB LED updates use 13-byte SysEx messages.
constexpr uint8_t kUsbMidiTxMaxMsgLen = 13;
// Live-mode refreshes send a large burst of SysEx updates. Keep enough queued
// items for a full Launchpad Mini 8x8 refresh alongside ordinary MIDI traffic.
constexpr UBaseType_t kUsbMidiTxQueueLen = 128;
constexpr uint32_t kUsbTaskTimeoutMs = 1;
constexpr TickType_t kUsbHostEnumerationTimeoutTicks = pdMS_TO_TICKS(2000u);

// Queued TX items carry the destination port identity captured when the
// message was first queued. Work tagged with a stale mount generation is
// rejected before it starts or continues on a port.
struct UsbMidiTxItem {
  uint8_t len;
  uint8_t slot;
  uint32_t mountGeneration;
  uint8_t cable;
  uint8_t data[kUsbMidiTxMaxMsgLen];
};

StaticQueue_t g_usbMidiTxQueueBuffer;
uint8_t g_usbMidiTxQueueStorage[kUsbMidiTxQueueLen * sizeof(UsbMidiTxItem)];
QueueHandle_t g_usbMidiTxQueue = nullptr;

UsbMidiTxItem g_pendingItem = {};
uint8_t g_pendingOffset = 0;
bool g_pendingValid = false;
uint32_t g_usbMidiTxDroppedItems = 0;
bool g_usbMidiTxDropLogged = false;

bool g_usbHostDeviceAttached = false;
bool g_usbHostDeviceEnumerated = false;
TickType_t g_usbHostAttachTick = 0;
bool g_usbHostEnumerationTimedOut = false;
bool g_usbHostStartupFailed = false;

DWTProfileStats gUsbMidiQueueProfile = {
    .name_ = "usb midi q",
    .printLast_ = true,
    .displayOrder_ = kProfileOrderUsbMidiQueue,
};

MidiService *midiServiceInstance() { return MidiService::GetInstance(); }

void resetUsbHostIndicatorState() {
  g_usbHostDeviceAttached = false;
  g_usbHostDeviceEnumerated = false;
  g_usbHostAttachTick = 0;
  g_usbHostEnumerationTimedOut = false;
  g_usbHostStartupFailed = false;
}

void noteUsbHostAttach(bool inIsr) {
  g_usbHostDeviceAttached = true;
  g_usbHostDeviceEnumerated = false;
  g_usbHostAttachTick =
      inIsr ? xTaskGetTickCountFromISR() : xTaskGetTickCount();
  g_usbHostEnumerationTimedOut = false;
  g_usbHostStartupFailed = false;
  Trace::Log("USBHOST", "attach detected tick=%lu", g_usbHostAttachTick);
}

void noteUsbHostRemove() {
  Trace::Log("USBHOST", "device removed");
  resetUsbHostIndicatorState();
}

void updateUsbHostEnumerationTimeoutState() {
  if (tuh_inited()) {
    const AdvUsbTypeCStatus *status = advUsbRoleManagerGetStatus();
    const bool physicallyAttached = advUsbStatusRequestsHostPower(status) &&
                                    (status != nullptr) && status->attached;

    if (physicallyAttached && !g_usbHostDeviceAttached) {
      noteUsbHostAttach(false);
      Trace::Log("USBHOST", "attach inferred from USB role manager");
    }

    if (!physicallyAttached && g_usbHostDeviceAttached &&
        !g_usbHostDeviceEnumerated) {
      Trace::Log("USBHOST", "detach inferred from USB role manager");
      noteUsbHostRemove();
    }
  }

  if (!tuh_inited() || !g_usbHostDeviceAttached || g_usbHostDeviceEnumerated ||
      g_usbHostEnumerationTimedOut) {
    return;
  }

  const TickType_t elapsed = xTaskGetTickCount() - g_usbHostAttachTick;
  if (elapsed < kUsbHostEnumerationTimeoutTicks) {
    return;
  }

  g_usbHostEnumerationTimedOut = true;
  Trace::Error("USBHOST: enumeration timed out after %lu ms",
               static_cast<unsigned long>(pdTICKS_TO_MS(elapsed)));
  logHostPowerDiagnostics("usb-enum-timeout");
}

void ensureUsbMidiTxQueue() {
  if (g_usbMidiTxQueue != nullptr) {
    return;
  }

  taskENTER_CRITICAL();
  if (g_usbMidiTxQueue == nullptr) {
    g_usbMidiTxQueue =
        xQueueCreateStatic(kUsbMidiTxQueueLen, sizeof(UsbMidiTxItem),
                           g_usbMidiTxQueueStorage, &g_usbMidiTxQueueBuffer);
  }
  taskEXIT_CRITICAL();
}

bool canQueueUsbMidiTx(MidiOutDevice::UsbMidiOutTarget target) {
  if (tuh_inited()) {
    MidiService *midiService = midiServiceInstance();
    if (midiService == nullptr) {
      return false;
    }
    uint8_t slot = 0;
    uint32_t mountGeneration = 0;
    uint8_t cable = 0;
    // The gate must resolve the same destination the send will use: an
    // SMC-only setup has no ordinary TX target, but SMC feedback is valid.
    return (target == MidiOutDevice::UsbMidiOutTarget::SmcMixer)
               ? midiService->ResolveSmcUsbHostTxTarget(slot, mountGeneration,
                                                        cable)
               : midiService->ResolveUsbHostTxTarget(true, slot,
                                                     mountGeneration, cable);
  }

  if (tud_inited()) {
    return tud_midi_n_mounted(0);
  }

  return false;
}

bool pumpNextItemDevice() {
  if (!tud_midi_n_mounted(0)) {
    return false;
  }

  const uint8_t remaining = g_pendingItem.len - g_pendingOffset;
  if (remaining == 0u) {
    g_pendingValid = false;
    return true;
  }

  uint32_t written = 0;
  taskENTER_CRITICAL();
  written = tud_midi_n_stream_write(0, 0, g_pendingItem.data + g_pendingOffset,
                                    remaining);
  taskEXIT_CRITICAL();

  if (written == 0u) {
    return false;
  }

  g_pendingOffset += static_cast<uint8_t>(written);
  if (g_pendingOffset >= g_pendingItem.len) {
    g_pendingValid = false;
    g_pendingOffset = 0;
  }

  return true;
}

bool pumpNextItemHost() {
  MidiService *midiService = midiServiceInstance();
  if ((midiService == nullptr) ||
      !midiService->IsUsbHostTxTargetMounted(g_pendingItem.slot,
                                             g_pendingItem.mountGeneration) ||
      !tuh_midi_mounted(g_pendingItem.slot)) {
    // The mount is gone or was replaced; drop the remainder immediately so a
    // partial SysEx never leaks onto a new mount.
#if ENABLE_USB_MIDI_DEBUG
    Trace::Log("USBHOST", "tx dropped, target unmounted slot=%u",
               g_pendingItem.slot);
#endif
    g_pendingValid = false;
    g_pendingOffset = 0;
    return true;
  }

  const uint8_t remaining = g_pendingItem.len - g_pendingOffset;
  if (remaining == 0u) {
    g_pendingValid = false;
    return true;
  }

  const uint32_t written =
      tuh_midi_stream_write(g_pendingItem.slot, g_pendingItem.cable,
                            g_pendingItem.data + g_pendingOffset, remaining);
  if (written == 0u) {
    return false;
  }

  g_pendingOffset += static_cast<uint8_t>(written);
  if (g_pendingOffset >= g_pendingItem.len) {
    g_pendingValid = false;
    g_pendingOffset = 0;
  }

  return true;
}
} // namespace

void sendUSBMidiMessage(uint8_t const *midicmd, uint8_t len) {
  sendUSBMidiMessageTargeted(midicmd, len,
                             MidiOutDevice::UsbMidiOutTarget::Auto);
}

bool sendUSBMidiMessageTargeted(uint8_t const *midicmd, uint8_t len,
                                MidiOutDevice::UsbMidiOutTarget target) {
  ScopedDWTProfile usbMidiQueueProfile(&gUsbMidiQueueProfile);
  if ((midicmd == nullptr) || (len == 0u)) {
    return false;
  }

  if (!canQueueUsbMidiTx(target)) {
    return false;
  }

  ensureUsbMidiTxQueue();
  if (g_usbMidiTxQueue == nullptr) {
    return false;
  }

  // Capture the destination port when the message is first queued. The grid
  // binding wins for control-surface traffic; otherwise the earliest-mounted
  // eligible ordinary port is used. Cable selection follows the message type:
  // channel messages prefer a second cable where the port exposes one; SysEx,
  // system common, and real-time messages use cable 0.
  UsbMidiTxItem route{};
  if (tuh_inited()) {
    MidiService *midiService = midiServiceInstance();
    if (midiService == nullptr) {
      return false;
    }
    const bool resolved =
        (target == MidiOutDevice::UsbMidiOutTarget::SmcMixer)
            ? midiService->ResolveSmcUsbHostTxTarget(
                  route.slot, route.mountGeneration, route.cable)
            : midiService->ResolveUsbHostTxTarget(midicmd[0] < 0xF0, route.slot,
                                                  route.mountGeneration,
                                                  route.cable);
    if (!resolved) {
      return false;
    }
  }

  uint8_t offset = 0;
  while (offset < len) {
    UsbMidiTxItem item{.slot = route.slot,
                       .mountGeneration = route.mountGeneration,
                       .cable = route.cable};
    item.len = ((len - offset) > kUsbMidiTxMaxMsgLen)
                   ? kUsbMidiTxMaxMsgLen
                   : static_cast<uint8_t>(len - offset);
    memcpy(item.data, midicmd + offset, item.len);

    if (xQueueSend(g_usbMidiTxQueue, &item, 0) != pdTRUE) {
      g_usbMidiTxDroppedItems++;
      if (!g_usbMidiTxDropLogged) {
        Trace::Error("USBMIDI: TX queue full, dropping MIDI data");
        g_usbMidiTxDropLogged = true;
      }
      break;
    }

    offset += item.len;
  }

  return offset == len;
}

void pumpUSBMidiTxQueue() {
  ensureUsbMidiTxQueue();
  if (g_usbMidiTxQueue == nullptr) {
    return;
  }

  const bool hostMode = tuh_inited();
  for (uint32_t i = 0; i < 32u; ++i) {
    if (!g_pendingValid) {
      if (xQueueReceive(g_usbMidiTxQueue, &g_pendingItem, 0) != pdTRUE) {
        break;
      }
      g_pendingOffset = 0;
      g_pendingValid = true;
    }

    const bool progressed =
        hostMode ? pumpNextItemHost() : pumpNextItemDevice();
    if (!progressed) {
      break;
    }
  }

  if ((uxQueueMessagesWaiting(g_usbMidiTxQueue) == 0u) && !g_pendingValid) {
    g_usbMidiTxDropLogged = false;
  }

  if (hostMode) {
    // TinyUSB buffers MIDI packets until the endpoint FIFO fills or this
    // flush is called. Flush every mounted interface, including after the
    // final queued item was consumed and g_pendingValid became false.
    for (uint8_t slot = 0; slot < CFG_TUH_MIDI; ++slot) {
      if (tuh_midi_mounted(slot)) {
        (void)tuh_midi_write_flush(slot);
      }
    }
  }
}

bool usbSetMscPersonality(bool msc) {
  (void)msc; // The controller owns the stable descriptor selection.
  if (tuh_inited()) {
    return false;
  }

  if (tud_inited()) {
    if (!tud_deinit(0)) {
      Trace::Error("USBDisk: failed to deinit device stack");
      return false;
    }
    // Keep D+ detached long enough for the host hub to register a clean
    // disconnect before re-enumerating with the new USB personality.
    vTaskDelay(pdMS_TO_TICKS(50));
  }
  resetUSBMidiSoftwareState();

  const tusb_rhport_init_t deviceInit = {
      .role = TUSB_ROLE_DEVICE,
      .speed = TUSB_SPEED_AUTO,
  };
  if (!tusb_init(0, &deviceInit)) {
    Trace::Error("USBDisk: failed to restart device stack");
    return false;
  }
  return tud_connect();
}

void handleUSBInterrupts() {
  AdvSdAccessService();
  updateUsbHostEnumerationTimeoutState();
  if (tuh_inited()) {
    tuh_task_ext(kUsbTaskTimeoutMs, false);
    return;
  }

  if (tud_inited() && AdvUsbMscPersonality() != 0) {
    // MSC is a separate single-interface personality. Do not service audio,
    // MIDI or CDC interfaces which are absent from this descriptor set.
    tud_task_ext(kUsbTaskTimeoutMs, false);
    return;
  }

  if (tud_inited()) {
    // Wait on TinyUSB's event queue, which wakes immediately from the USB
    // interrupt. A separate tick delay can miss a one-ms isochronous deadline.
    // The event budget still bounds each pass for MIDI and role maintenance.
    tud_task_ext(kUsbTaskTimeoutMs, false);
    usbMasterAudioService();
    return;
  }

  vTaskDelay(pdMS_TO_TICKS(kUsbTaskTimeoutMs));
}

void resetUSBMidiSoftwareState() {
  usbMasterAudioSetConfigured(0);
  usbMasterAudioSetStreaming(0);
  usbMasterAudioReset();
  taskENTER_CRITICAL();
  if (g_usbMidiTxQueue != nullptr) {
    xQueueReset(g_usbMidiTxQueue);
  }

  // A USB role change invalidates every host MIDI record; bound surfaces are
  // released and no port accepts traffic until a new mount reconciles.
  if (MidiService *midiService = midiServiceInstance()) {
    midiService->OnUsbHostRoleChanged();
  }

  resetUsbHostIndicatorState();
  g_pendingItem = {};
  g_pendingOffset = 0;
  g_pendingValid = false;
  g_usbMidiTxDroppedItems = 0;
  g_usbMidiTxDropLogged = false;
  taskEXIT_CRITICAL();
}

extern "C" void tud_event_hook_cb(uint8_t rhport, uint32_t eventId,
                                  bool inIsr) {
  (void)rhport;
  (void)inIsr;
  // This hook may run in the interrupt. These operations only change atomic
  // state; FIFO and queue resets remain owned by the USB task.
  if (eventId == DCD_EVENT_BUS_RESET) {
    AdvSdAccessTransportReset();
    usbMasterAudioSetConfigured(0);
    usbMasterAudioSetStreaming(0);
    usbMasterAudioSetSuspended(0);
    usbMasterAudioReset();
  } else if (eventId == DCD_EVENT_UNPLUGGED) {
    AdvSdAccessTransportUnplugged();
    usbMasterAudioSetConfigured(0);
    usbMasterAudioSetStreaming(0);
    usbMasterAudioSetSuspended(0);
    usbMasterAudioReset();
  } else if (eventId == DCD_EVENT_SUSPEND) {
    usbMasterAudioSetSuspended(1);
  } else if (eventId == DCD_EVENT_RESUME) {
    // TinyUSB can skip the task callback while a connection is settling.
    usbMasterAudioSetSuspended(0);
  }
}

extern "C" void tud_mount_cb(void) {
  if (AdvUsbMscPersonality() == 0) {
    usbMasterAudioSetSuspended(0);
    usbMasterAudioSetConfigured(1);
  }
  AdvSdAccessUsbMounted();
}

extern "C" void tud_umount_cb(void) {
  usbMasterAudioSetConfigured(0);
  usbMasterAudioSetStreaming(0);
  usbMasterAudioReset();
  AdvSdAccessUsbUnmounted();
}

extern "C" void tud_suspend_cb(bool remoteWakeupEnabled) {
  (void)remoteWakeupEnabled;
  if (AdvUsbMscPersonality() == 0) {
    usbMasterAudioSetSuspended(1);
  }
}

extern "C" void tud_resume_cb(void) {
  if (AdvUsbMscPersonality() == 0) {
    usbMasterAudioSetSuspended(0);
  }
}

extern "C" void tuh_midi_mount_cb(uint8_t idx,
                                  const tuh_midi_mount_cb_t *mount_cb_data) {
  uint16_t vendorId = 0;
  uint16_t productId = 0;
  uint8_t interfaceNumber = 0xFF;
  uint8_t rxCableCount = 0;
  uint8_t txCableCount = 0;
  if (mount_cb_data != nullptr) {
    interfaceNumber = mount_cb_data->bInterfaceNumber;
    rxCableCount = mount_cb_data->rx_cable_count;
    txCableCount = mount_cb_data->tx_cable_count;
    (void)tuh_vid_pid_get(mount_cb_data->daddr, &vendorId, &productId);
  }

  if (UsbHostMidiIdentity::SurfaceTypeFor(vendorId, productId) ==
      USB_HOST_CONTROL_SURFACE_SMC_MIXER) {
    // End each transfer with a short packet. A full 64-byte lamp snapshot
    // otherwise causes TinyUSB to send a separate zero-length OUT packet.
    constexpr uint16_t smcTxTransferLimit = 60;
    (void)tuh_midi_set_tx_transfer_limit(idx, smcTxTransferLimit);
  }

#if ENABLE_USB_MIDI_DEBUG
  Trace::Log("USBHOST",
             "midi mount idx=%u itf=%u vid=%04x pid=%04x rx_cables=%u "
             "tx_cables=%u",
             static_cast<unsigned>(idx), static_cast<unsigned>(interfaceNumber),
             vendorId, productId, static_cast<unsigned>(rxCableCount),
             static_cast<unsigned>(txCableCount));
#endif

  // Record the interface in the port table and reconcile surface bindings
  // before packets from this generation are handled.
  if (MidiService *midiService = midiServiceInstance()) {
    midiService->OnUsbHostMidiPortMounted(
        idx, interfaceNumber, vendorId, productId, rxCableCount, txCableCount);
  }
}

extern "C" void tuh_mount_cb(uint8_t daddr) {
  Trace::Log("USBHOST", "tuh_mount_cb daddr=%u", static_cast<unsigned>(daddr));
  g_usbHostDeviceAttached = true;
  g_usbHostDeviceEnumerated = true;
  g_usbHostEnumerationTimedOut = false;
  g_usbHostStartupFailed = false;
  Trace::Log("USBHOST", "device enumerated successfully");
}

extern "C" void tuh_midi_umount_cb(uint8_t idx) {
  // Invalidate this slot's record and generation. Any queued or pending work
  // tagged with the old generation is rejected before it starts; a partially
  // sent message on this mount is dropped so it cannot leave an unterminated
  // SysEx behind. Other mounted surfaces stay active.
  if (MidiService *midiService = midiServiceInstance()) {
    midiService->OnUsbHostMidiPortUmounted(idx);
  }
}

extern "C" void tuh_umount_cb(uint8_t daddr) {
  Trace::Log("USBHOST", "tuh_umount_cb daddr=%u", static_cast<unsigned>(daddr));
  noteUsbHostRemove();
}

extern "C" void tuh_event_hook_cb(uint8_t rhport, uint32_t eventid,
                                  bool in_isr) {
  if (eventid == HCD_EVENT_DEVICE_ATTACH) {
    noteUsbHostAttach(in_isr);
  } else if (eventid == HCD_EVENT_DEVICE_REMOVE) {
    noteUsbHostRemove();
  }
}

void suppressDwc2OtgInt() {
  USB_OTG_GlobalTypeDef *const global = USB_OTG_FS;
  global->GOTGINT = 0xFFFFFFFFu;
  global->GINTSTS = USB_OTG_GINTSTS_OTGINT | USB_OTG_GINTSTS_CIDSCHG;
  global->GINTMSK &= ~(USB_OTG_GINTMSK_OTGINT | USB_OTG_GINTMSK_CIDSCHGM);
}

extern "C" void tuh_midi_rx_cb(uint8_t idx, uint32_t xferred_bytes) {
  (void)xferred_bytes;
  if (!tuh_midi_mounted(idx)) {
    return;
  }

  MidiService *midiService = midiServiceInstance();
  if (midiService == nullptr) {
    return;
  }

  // USB host packets bypass the shared byte parser: each packet is validated
  // (CIN, status agreement, payload) and handed off as a complete message
  // with its port identity. SysEx fragments are discarded because ordinary
  // input has no SysEx consumer.
  uint8_t packet[4];
  while (tuh_midi_packet_read(idx, packet)) {
    uint8_t status = 0;
    uint8_t data1 = MidiMessage::UNUSED_BYTE;
    uint8_t data2 = MidiMessage::UNUSED_BYTE;
    const bool decoded =
        UsbHostMidiIdentity::DecodePacket(packet, status, data1, data2);
#if ENABLE_USB_MIDI_DEBUG
    // Temporary debug: keep the most recent raw packet for the Device screen.
    midiService->OnUsbHostMidiDebugPacket(idx, packet, decoded);
    if (!decoded) {
      // Temporary debug: report validation drops, throttled so a misbehaving
      // device cannot flood the debug UART.
      static uint32_t dropCount = 0;
      dropCount++;
      if ((dropCount <= 16) || ((dropCount % 256) == 0)) {
        Trace::Log(
            "USBHOST",
            "midi packet drop #%lu slot=%u cable=%u: %02x %02x %02x %02x",
            static_cast<unsigned long>(dropCount), static_cast<unsigned>(idx),
            static_cast<unsigned>(packet[0] >> 4), packet[0], packet[1],
            packet[2], packet[3]);
      }
      continue;
    }
#else
    if (!decoded) {
      continue;
    }
#endif

    MidiMessage message(status, data1, data2);
    midiService->OnUsbHostMidiMessage(idx, packet[0] >> 4, message);
  }
}

bool usbHostMidiMounted() {
  return canQueueUsbMidiTx(MidiOutDevice::UsbMidiOutTarget::Auto) &&
         tuh_inited();
}

bool usbHostModeActive() { return tuh_inited(); }

bool usbHostDeviceEnumerated() {
  return tuh_inited() && g_usbHostDeviceEnumerated;
}

bool usbHostEnumerationTimedOut() {
  updateUsbHostEnumerationTimeoutState();
  return tuh_inited() && g_usbHostEnumerationTimedOut &&
         !g_usbHostDeviceEnumerated;
}

bool usbHostStartupFailed() { return g_usbHostStartupFailed; }

void usbHostSetStartupFailed(bool failed) { g_usbHostStartupFailed = failed; }

uint32_t usbHostMidiDroppedTxCount() { return g_usbMidiTxDroppedItems; }
