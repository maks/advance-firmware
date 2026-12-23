/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 *
 * Inherited BSD-licensed material remains BSD-3-Clause.
 * New original contributions by xiphonics, inc. are GPL-3.0-only.
 * Previously granted BSD permissions are preserved. See LICENSING.md.
 */

#include "advRemoteUI.h"
#include "Adapters/adv/usb/usb_disk.h"
#include "tusb.h"
#include <Adapters/adv/platform/platform.h>
#include <cstdint>

// The Remote UI protocol consists of sending ASCII messages over the USB serial
// connection to a client to render the UI shown by the picotracker and then
// listening for incoming button input events sent by the remote client.
//
// The messages consist of the types in the RemoteUICommand enum below and
// essentially just relay the existing draw, clear and setcolor commands that
// already exist in picTrackerGUIWidowImp.cpp
//
// Remote UI clients should pay careful attention to using the
// REMOTE_UI_CMD_MARKER and also verify the expected byte count length of each
// command received to check for any transmission errors.
void sendToUSBCDC(char data[], uint32_t length) {
  if (!tud_inited() || AdvUsbMscPersonality() != 0 ||
      !tud_cdc_connected()) {
    return;
  }

  uint32_t sent = 0;
  while (sent < length) {
    if (!tud_inited() || AdvUsbMscPersonality() != 0) {
      return;
    }
    // tud_task() is called by its own USBDevice FreeRTOS task which will cause
    // processing of outgoing data, freeing up tinyusb buffer space
    uint32_t available = tud_cdc_write_available();
    if (available > 0) {
      uint32_t to_send = length - sent;
      if (to_send > available) {
        to_send = available; // Only send what fits
      }
      // tud_cdc_write() returns the number of bytes actually written
      uint32_t written = tud_cdc_write(data + sent, to_send);
      sent += written;
    }
    // give back control to RTOS while we wait for tinyusb to free up its tx
    // buffer space
    vTaskDelay(pdMS_TO_TICKS(1));
  }

  // After the entire message is queued, flush it only if the composite
  // personality is still active.
  if (tud_inited() && AdvUsbMscPersonality() == 0) {
    tud_cdc_write_flush();
  }
}
