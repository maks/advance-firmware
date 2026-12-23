/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _ADV_USB_DISK_H_
#define _ADV_USB_DISK_H_

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
  ADV_SD_ACCESS_LOCAL = 0,
  ADV_SD_ACCESS_PREPARING = 1,
  ADV_SD_ACCESS_EXPORTING = 2,
  ADV_SD_ACCESS_EXPORTED = 3,
  ADV_SD_ACCESS_RETURNING = 4,
  ADV_SD_ACCESS_RECOVERY = 5,
} AdvSdAccessState;

typedef struct {
  AdvSdAccessState state;
  uint32_t cardGeneration;
  uint32_t usbSession;
  uint32_t transportEpoch;
  uint32_t localOperations;
  uint32_t localHandles;
  uint32_t usbOperations;
  uint32_t usbTransferCount;
  bool cardPresent;
  bool usbReady;
  bool ejectPending;
  bool writable;
  bool reconciliationPending;
} AdvSdAccessSnapshot;

// Request is only a transition request. The USB task performs the actual
// quiesce, unmount, personality switch and remount in AdvSdAccessService().
bool AdvSdAccessRequestEnable(bool idle);
void AdvSdAccessService(void);
void AdvSdAccessCriticalShutdown(void);
void AdvSdAccessGetSnapshot(AdvSdAccessSnapshot *snapshot);

bool AdvSdAccessLocalOperationBegin(bool cleanup);
bool AdvSdAccessLocalOperationBeginForPreparation(void);
bool AdvSdAccessLocalWriteOperationBegin(void);
bool AdvSdAccessLocalWriteOperationBeginForPath(const char *path);
uint32_t AdvSdAccessLocalWritePathGeneration(const char *path);
bool AdvSdAccessLocalOperationBeginForHandle(bool cleanup, bool write,
                                             uint32_t generation);
bool AdvSdAccessAuthorizeReconciliationSave(const char *projectName);
void AdvSdAccessClearReconciliationSave(void);
bool AdvSdAccessLocalAdmission(void);
bool AdvSdAccessLocalWriteAdmission(void);
bool AdvSdAccessReconciliationPending(void);
bool AdvSdAccessAcknowledgeReconciliation(void);
void AdvSdAccessLocalOperationEnd(void);
bool AdvSdAccessLocalIdle(void);
bool AdvSdAccessLocalOperationsIdle(void);
void AdvSdAccessLocalHandlesInvalidated(void);
void AdvSdAccessLocalHandleOpened(void);
void AdvSdAccessLocalHandleClosed(void);

bool AdvSdAccessUsbOperationBegin(void);
bool AdvSdAccessUsbOperationBeginForEject(void);
void AdvSdAccessUsbOperationEnd(void);
bool AdvSdAccessUsbIdle(void);

// Return true when the card event was consumed by the ownership controller.
// The GUI card handler must not unmount or deinitialize the SD peripheral in
// that case.
bool AdvSdAccessCardRemoved(void);
bool AdvSdAccessCardInserted(void);
void AdvSdAccessUsbMounted(void);
void AdvSdAccessUsbUnmounted(void);
void AdvSdAccessTransportReset(void);
void AdvSdAccessTransportUnplugged(void);

// Descriptor/connection queries used by the USB task and Device view.
uint8_t AdvUsbMscPersonality(void);
bool AdvUsbDeviceEnumerated(void);
bool AdvSdCardMounted(void);

#ifdef __cplusplus
}
#endif

#endif // _ADV_USB_DISK_H_
