/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#include "usb_disk.h"
#include "Adapters/adv/filesystem/advFileSystem.h"
#include "Adapters/adv/sdcard/sd_diskio.h"
#include "Adapters/adv/usb/usb_utils.h"
#include "FreeRTOS.h"
#include "System/FileSystem/FileSystemMath.h"
#include "System/FileSystem/PathUtils.h"
#include "System/FileSystem/SdAccessPolicy.h"
#include "class/msc/msc_device.h"
#include "task.h"
#include "tusb.h"

#include <algorithm>
#include <cstring>
#include <limits>

void appwindow_set_sdcard_present(bool present);

namespace {

constexpr uint32_t kPrepareTimeoutMs = 2500;
constexpr uint32_t kEnumerationTimeoutMs = 5000;
constexpr uint32_t kMscSectorSize = 512;
constexpr uint32_t kMscMaxSectorsPerTransfer = 128;
constexpr uint8_t kScsiSynchronizeCache = 0x35;

// Host writes are allowed only during an active USB-owned session. The
// transfer path checks capacity and handles partial sectors with
// read/modify/write. Controlled read-only test builds can override this
// compile-time option.
#ifndef ADV_USB_MSC_WRITE_ENABLED
#define ADV_USB_MSC_WRITE_ENABLED 1
#endif

SdAccessPolicy policy;
bool mscPersonality = false;
bool mscHostSeen = false;
volatile bool transportResetRequested = false;
volatile bool criticalShutdownRequested = false;
volatile bool criticalShutdownComplete = false;
bool criticalShutdownLocal = false;
uint32_t localOperations = 0;
uint32_t localHandles = 0;
bool localInvalidationPending = false;
uint32_t usbOperations = 0;
uint32_t usbTransferCount = 0;
uint32_t transitionStartedTick = 0;
uint32_t lastError = 0;
uint32_t mscBlockCount = 0;
uint16_t mscBlockSize = kMscSectorSize;
bool mscWritable = false;
bool mscRemovalProhibited = false;
bool pendingEjectValid = false;
bool recoveryInsertPending = false;
bool reconciliationPending = false;
bool hostWriteObserved = false;
bool reconciliationSaveActive = false;
uint32_t reconciliationSaveGeneration = 0;
FileSystemPath::PathString reconciliationSavePrefix
    __attribute__((section(".RAM_D2")));
uint32_t pendingEjectSession = 0;
volatile bool usbHostDetached = false;
volatile bool transportUnplugged = false;

// RAM_D2 is not accepted by the SD driver's direct-DMA address check. The
// driver therefore uses its existing DMA-safe staging buffer for this scratch
// sector, keeping partial-sector read/modify-write operations safe without
// consuming scarce AXI RAM.
uint8_t mscSectorBuffer[kMscSectorSize]
    __attribute__((section(".RAM_D2"), aligned(32)));

void Lock() { taskENTER_CRITICAL(); }
void Unlock() { taskEXIT_CRITICAL(); }

bool DeviceConnected() { return tud_inited() && tud_connected(); }

bool CableDetached() { return transportUnplugged && !AdvUsbDeviceEnumerated(); }

bool WriteAdmissionLocked() {
  return policy.LocalAdmission() && !reconciliationPending;
}

bool StrictWriteAdmissionLocked() {
  return policy.LocalAdmission() && !reconciliationPending;
}

bool IsStateReplacementPath(const FileSystemPath::PathString &path) {
  constexpr char statePath[] = "/.current";
  constexpr size_t stateLength = sizeof(statePath) - 1;
  if (path == statePath) {
    return true;
  }
  if (path.size() <= stateLength ||
      std::strncmp(path.c_str(), statePath, stateLength) != 0) {
    return false;
  }

  const char *suffix = path.c_str() + stateLength;
  size_t suffixLength = 0;
  if (std::strncmp(suffix, ".tmp", 4) == 0) {
    suffixLength = 4;
  } else if (std::strncmp(suffix, ".bak", 4) == 0) {
    suffixLength = 4;
  } else {
    return false;
  }
  const char *cursor = suffix + suffixLength;
  while (*cursor == '_') {
    ++cursor;
  }
  return *cursor == '\0';
}

bool ReconciliationPathAllowedLocked(const FileSystemPath::PathString &path) {
  if (!reconciliationSaveActive) {
    return false;
  }
  if (IsStateReplacementPath(path)) {
    return true;
  }
  if (path == reconciliationSavePrefix) {
    return true;
  }
  return path.size() > reconciliationSavePrefix.size() &&
         path.c_str()[reconciliationSavePrefix.size()] == '/' &&
         std::strncmp(path.c_str(), reconciliationSavePrefix.c_str(),
                      reconciliationSavePrefix.size()) == 0;
}

void SetError(uint32_t error) {
  Lock();
  lastError = error;
  Unlock();
}

bool RestartUsbPersonality(bool msc) {
  Lock();
  const bool previous = mscPersonality;
  mscPersonality = msc;
  // A personality restart can produce a deliberate unplug event. Start with a
  // clean transport flag; events after this point are still recorded.
  transportUnplugged = false;
  Unlock();

  const bool restarted = usbSetMscPersonality(msc);
  if (restarted && msc) {
    Lock();
    // No MSC host has been admitted during the initial restart. If the cable
    // was removed during this deliberate deinit/reinit, the enumeration
    // timeout will roll back safely before any host media access.
    transportUnplugged = false;
    Unlock();
  }
  if (!restarted) {
    Lock();
    mscPersonality = previous;
    Unlock();
  }
  return restarted;
}

bool RollbackBeforeHostAccess() {
  if (mscHostSeen || hostWriteObserved) {
    Lock();
    recoveryInsertPending = policy.cardPresent();
    policy.Fail();
    Unlock();
    SetError(4);
    return false;
  }

  // No MSC enumeration was observed, so it is safe to restore the normal
  // personality and the local volume. If either step fails, leave recovery
  // closed rather than risking dual ownership.
  const bool personalityRestored =
      !mscPersonality || RestartUsbPersonality(false);
  const bool mounted =
      personalityRestored && (IsSdCardMounted() || MountSdCard());
  Lock();
  if (personalityRestored) {
    mscPersonality = false;
  }
  const bool rolledBack = policy.RollbackPreparation(mounted);
  if (rolledBack && !hostWriteObserved) {
    // No MSC enumeration or write was observed, so no host media changes can
    // require reconciliation.
    reconciliationPending = false;
  }
  Unlock();
  appwindow_set_sdcard_present(mounted);
  if (!rolledBack) {
    SetError(5);
  }
  return rolledBack;
}

class UsbOperationScope {
public:
  explicit UsbOperationScope(bool allowEject = false)
      : active_(allowEject ? AdvSdAccessUsbOperationBeginForEject()
                           : AdvSdAccessUsbOperationBegin()) {}
  ~UsbOperationScope() {
    if (active_) {
      AdvSdAccessUsbOperationEnd();
    }
  }
  bool active() const { return active_; }

private:
  bool active_;
};

int32_t MscError(uint8_t lun, uint8_t key, uint8_t code, uint8_t qualifier) {
  (void)tud_msc_set_sense(lun, key, code, qualifier);
  return TUD_MSC_RET_ERROR;
}

bool MscCapacityValid() {
  return mscBlockSize == kMscSectorSize && mscBlockCount != 0;
}

bool MscSessionValid(uint32_t session) {
  Lock();
  const bool valid = policy.usbSession() == session &&
                     policy.UsbTransferAdmission() && mscPersonality;
  Unlock();
  return valid;
}

int32_t MscTransfer(uint8_t lun, uint32_t lba, uint32_t offset, void *buffer,
                    uint32_t bufferSize, bool write) {
  UsbOperationScope operation;
  if (!operation.active() || lun != 0) {
    return MscError(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
  }
  Lock();
  const bool writable = mscWritable;
  Unlock();
  if (write && !writable) {
    return MscError(lun, SCSI_SENSE_DATA_PROTECT, 0x27, 0x00);
  }
  if (!MscCapacityValid() || (buffer == nullptr && bufferSize != 0)) {
    return MscError(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
  }
  Lock();
  const uint32_t session = policy.usbSession();
  Unlock();
  if (!MscSessionValid(session)) {
    return MscError(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
  }
  if (bufferSize == 0) {
    return 0;
  }

  uint64_t capacity = 0;
  uint64_t start = 0;
  if (!FileSystemMath::ResolveBlockRange(lba, offset, bufferSize, mscBlockCount,
                                         kMscSectorSize, start, capacity)) {
    return MscError(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x21, 0x00);
  }

  uint8_t *bytes = static_cast<uint8_t *>(buffer);
  uint32_t completed = 0;
  while (completed < bufferSize) {
    if (!MscSessionValid(session)) {
      return MscError(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
    }
    const uint64_t absolute = start + completed;
    const LBA_t sector = static_cast<LBA_t>(absolute / kMscSectorSize);
    const uint32_t sectorOffset =
        static_cast<uint32_t>(absolute % kMscSectorSize);
    const uint32_t remaining = bufferSize - completed;

    if (sectorOffset == 0 && remaining >= kMscSectorSize) {
      const uint32_t sectors = static_cast<uint32_t>(std::min<uint64_t>(
          remaining / kMscSectorSize, kMscMaxSectorsPerTransfer));
      if (write) {
        Lock();
        hostWriteObserved = true;
        ++usbTransferCount;
        Unlock();
      } else {
        Lock();
        ++usbTransferCount;
        Unlock();
      }
      const DRESULT result =
          write ? SD_RawWrite(bytes + completed, sector, sectors)
                : SD_RawRead(bytes + completed, sector, sectors);
      if (result != RES_OK) {
        return MscError(lun,
                        result == RES_NOTRDY ? SCSI_SENSE_NOT_READY
                                             : SCSI_SENSE_MEDIUM_ERROR,
                        result == RES_NOTRDY ? 0x3A : 0x03, 0x00);
      }
      completed += sectors * kMscSectorSize;
      continue;
    }

    const uint32_t chunk = std::min(remaining, kMscSectorSize - sectorOffset);
    if (SD_RawRead(mscSectorBuffer, sector, 1) != RES_OK) {
      return MscError(lun, SCSI_SENSE_MEDIUM_ERROR, 0x03, 0x00);
    }
    if (write) {
      std::memcpy(mscSectorBuffer + sectorOffset, bytes + completed, chunk);
      Lock();
      hostWriteObserved = true;
      Unlock();
      if (SD_RawWrite(mscSectorBuffer, sector, 1) != RES_OK) {
        return MscError(lun, SCSI_SENSE_MEDIUM_ERROR, 0x03, 0x00);
      }
    } else {
      std::memcpy(bytes + completed, mscSectorBuffer + sectorOffset, chunk);
    }
    completed += chunk;
  }
  if (!MscSessionValid(session)) {
    return MscError(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
  }
  return static_cast<int32_t>(completed);
}

} // namespace

bool AdvSdAccessRequestEnable(bool idle) {
  if (!AdvUsbDeviceEnumerated() || !IsSdCardMounted()) {
    return false;
  }

  Lock();
  const SdAccessEnableInput input{
      .cardMounted = IsSdCardMounted(),
      .usbEnumerated = AdvUsbDeviceEnumerated(),
      .idle = idle,
  };
  const bool requested = policy.RequestEnable(input);
  if (requested) {
    reconciliationPending = true;
    reconciliationSaveActive = false;
    reconciliationSavePrefix.clear();
    hostWriteObserved = false;
    mscHostSeen = false;
    usbHostDetached = false;
    transportUnplugged = false;
    pendingEjectValid = false;
    lastError = 0;
    transitionStartedTick = xTaskGetTickCount();
  }
  Unlock();
  return requested;
}

bool AdvSdAccessAuthorizeReconciliationSave(const char *projectName) {
  if (projectName == nullptr || projectName[0] == '\0' ||
      std::strcmp(projectName, ".") == 0 ||
      std::strcmp(projectName, "..") == 0 ||
      std::strpbrk(projectName, "/\\:") != nullptr) {
    return false;
  }

  FileSystemPath::PathString prefix;
  if (!FileSystemPath::JoinPath("/projects", projectName, prefix)) {
    return false;
  }

  Lock();
  if (!reconciliationPending || policy.state() != SdAccessState::Local) {
    Unlock();
    return false;
  }
  reconciliationSavePrefix = prefix;
  ++reconciliationSaveGeneration;
  if (reconciliationSaveGeneration == 0) {
    ++reconciliationSaveGeneration;
  }
  reconciliationSaveActive = true;
  Unlock();
  return true;
}

void AdvSdAccessClearReconciliationSave(void) {
  Lock();
  reconciliationSaveActive = false;
  ++reconciliationSaveGeneration;
  if (reconciliationSaveGeneration == 0) {
    ++reconciliationSaveGeneration;
  }
  reconciliationSavePrefix.clear();
  Unlock();
}

void AdvSdAccessService(void) {
  Lock();
  const bool criticalRequested = criticalShutdownRequested;
  bool syncLocal = false;
  if (criticalRequested) {
    criticalShutdownRequested = false;
    syncLocal = criticalShutdownLocal;
  }
  Unlock();
  if (criticalRequested) {
    if (syncLocal && AdvSdAccessLocalIdle() && AdvSdAccessUsbIdle()) {
      (void)SD_RawSync();
    }
    if (tud_inited()) {
      (void)tud_disconnect();
      (void)tud_deinit(0);
    }
    Lock();
    mscPersonality = false;
    criticalShutdownComplete = true;
    Unlock();
    return;
  }

  bool resetRequested = false;
  Lock();
  if (transportResetRequested) {
    transportResetRequested = false;
    resetRequested = true;
  }
  if (resetRequested) {
    // A bus reset retires the old transport but does not prove a detach, an
    // eject, or that the host flushed its caches. Keep the ownership state
    // closed and wait for a fresh mount before admitting more MSC requests.
    // In particular, the first reset of a new MSC enumeration must not roll
    // back to the normal composite personality.
    policy.TransportReset();
    pendingEjectValid = false;
    pendingEjectSession = 0;
    transitionStartedTick = xTaskGetTickCount();
  }
  const SdAccessState state = policy.state();
  Unlock();

  if (CableDetached() && state != SdAccessState::Local &&
      state != SdAccessState::Recovery) {
    if (state == SdAccessState::Preparing ||
        (state == SdAccessState::Exporting && !mscHostSeen)) {
      // No host has accessed the media yet, so restoring the normal personality
      // is safe. The normal restart clears any deliberate unplug event.
      (void)RollbackBeforeHostAccess();
    } else {
      Lock();
      policy.CableDetached();
      recoveryInsertPending =
          policy.state() == SdAccessState::Recovery && policy.cardPresent();
      pendingEjectValid = false;
      Unlock();
      SetError(6);
    }
    return;
  }

  Lock();
  const bool invalidateLocal =
      state == SdAccessState::Local && localInvalidationPending;
  Unlock();
  if (invalidateLocal) {
    if (!AdvSdAccessLocalOperationsIdle() || !AdvSdAccessUsbIdle()) {
      return;
    }
    UnmountSdCard();
    InvalidateLocalFiles();
    Lock();
    localInvalidationPending = false;
    recoveryInsertPending = false;
    Unlock();
    appwindow_set_sdcard_present(false);
    return;
  }

  switch (state) {
  case SdAccessState::Preparing: {
    if (!AdvUsbDeviceEnumerated() || !IsSdCardMounted()) {
      (void)RollbackBeforeHostAccess();
      return;
    }
    if (!AdvSdAccessLocalIdle()) {
      const TickType_t elapsed = xTaskGetTickCount() - transitionStartedTick;
      if (elapsed >= pdMS_TO_TICKS(kPrepareTimeoutMs)) {
        // No unmount or personality change has happened yet, so the existing
        // handles can remain valid and local operation may resume.
        Lock();
        const bool restored = policy.RollbackPreparation(true);
        if (restored) {
          reconciliationPending = false;
        }
        lastError = restored ? 1 : 5;
        Unlock();
      }
      return;
    }

    DWORD sectorCount = 0;
    WORD sectorSize = 0;
    if (SD_RawGeometry(&sectorCount, &sectorSize) != RES_OK ||
        sectorSize != kMscSectorSize || sectorCount == 0) {
      SetError(2);
      (void)RollbackBeforeHostAccess();
      return;
    }

    // Close local admission and verify quiescence in one critical section.
    // Until this point existing checked saves may finish; afterwards no new
    // local operation can slip between the idle check and unmount.
    Lock();
    const bool exporting =
        localOperations == 0 && localHandles == 0 && policy.MarkExporting();
    if (exporting) {
      mscBlockCount = sectorCount;
      mscBlockSize = sectorSize;
      mscWritable = ADV_USB_MSC_WRITE_ENABLED != 0;
      mscRemovalProhibited = false;
      mscPersonality = true;
    }
    Unlock();
    if (!exporting) {
      SetError(3);
      (void)RollbackBeforeHostAccess();
      return;
    }

    UnmountSdCard();
    if (!RestartUsbPersonality(true)) {
      SetError(7);
      (void)RollbackBeforeHostAccess();
    }
    return;
  }
  case SdAccessState::Exporting: {
    const TickType_t elapsed = xTaskGetTickCount() - transitionStartedTick;
    if (elapsed >= pdMS_TO_TICKS(kEnumerationTimeoutMs) && !mscHostSeen) {
      SetError(8);
      (void)RollbackBeforeHostAccess();
    }
    return;
  }
  case SdAccessState::Exported:
    // Host unmount without eject deliberately leaves ownership with USB. Only
    // a confirmed eject, a safe detach recovery, or a card event can return.
    return;
  case SdAccessState::Returning: {
    if (!AdvSdAccessUsbIdle()) {
      return;
    }
    const bool personalityRestored = RestartUsbPersonality(false);
    const bool mounted = personalityRestored && MountSdCard();
    Lock();
    mscHostSeen = false;
    pendingEjectValid = false;
    const bool returned = policy.MarkReturned(mounted);
    // Reconciliation remains pending until the application has fingerprinted
    // both project versions and config, even for a read-only host session.
    if (!returned) {
      lastError = 9;
    }
    Unlock();
    appwindow_set_sdcard_present(mounted);
    return;
  }
  case SdAccessState::Recovery: {
    Lock();
    if (policy.cardPresent()) {
      recoveryInsertPending = true;
    }
    Unlock();
    if (!AdvSdAccessLocalOperationsIdle() || !AdvSdAccessUsbIdle()) {
      return;
    }

    if (mscPersonality && !tud_inited()) {
      // The device stack is no longer available. Recovery can restore the
      // normal personality without waiting for a stale role-manager state.
      Lock();
      mscPersonality = false;
      Unlock();
    }

    Lock();
    const bool hostMayOwnMedia = mscHostSeen || hostWriteObserved;
    const bool hostDetached = usbHostDetached;
    Unlock();
    if (hostMayOwnMedia && DeviceConnected() && !hostDetached) {
      // Do not remount FatFs while a connected host may still have the old
      // MSC session or its caches. Disconnect and wait for the real unmount
      // callback before restoring local ownership.
      if (tud_inited()) {
        (void)tud_disconnect();
      }
      return;
    }

    if (mscPersonality) {
      if (!RestartUsbPersonality(false)) {
        SetError(12);
        return;
      }
      Lock();
      pendingEjectValid = false;
      Unlock();
    }

    // A recovery can follow a failed close or a physically removed card.
    // Abandon any remaining FIL objects only after all users have drained.
    UnmountSdCard();
    InvalidateLocalFiles();
    Lock();
    localInvalidationPending = false;
    Unlock();

    if (recoveryInsertPending) {
      const bool mounted = ReinitializeSdCard();
      bool reconnectNormal = false;
      Lock();
      recoveryInsertPending = false;
      const bool recovered = policy.ResetAfterRecovery(mounted);
      if (recovered && mounted) {
        // A recovered mount is not reconciliation: the application must still
        // compare the saved fingerprints before any automatic write or load.
        mscHostSeen = false;
      }
      reconnectNormal = recovered && mounted && !mscPersonality;
      Unlock();
      appwindow_set_sdcard_present(mounted);
      SetError(recovered ? 0 : 13);
      if (reconnectNormal && tud_inited()) {
        (void)tud_connect();
      }
    }
    return;
  }
  case SdAccessState::Local:
  default:
    return;
  }
}

void AdvSdAccessCriticalShutdown(void) {
  Lock();
  criticalShutdownLocal =
      policy.LocalAdmission() && !mscHostSeen && !hostWriteObserved;
  policy.Fail();
  reconciliationPending = true;
  reconciliationSaveActive = false;
  reconciliationSavePrefix.clear();
  pendingEjectValid = false;
  criticalShutdownComplete = false;
  criticalShutdownRequested = true;
  Unlock();

  // The USB task performs the actual sync and detach. Bound the wait so a
  // stuck USB task cannot extend the emergency power-off budget.
  const TickType_t started = xTaskGetTickCount();
  while (!criticalShutdownComplete &&
         xTaskGetTickCount() - started < pdMS_TO_TICKS(100)) {
    vTaskDelay(1);
  }
}

void AdvSdAccessGetSnapshot(AdvSdAccessSnapshot *snapshot) {
  if (snapshot == nullptr) {
    return;
  }
  Lock();
  snapshot->state = static_cast<AdvSdAccessState>(policy.state());
  snapshot->cardGeneration = policy.cardGeneration();
  snapshot->usbSession = policy.usbSession();
  snapshot->transportEpoch = policy.transportEpoch();
  snapshot->localOperations = localOperations;
  snapshot->localHandles = localHandles;
  snapshot->usbOperations = usbOperations;
  snapshot->usbTransferCount = usbTransferCount;
  snapshot->cardPresent = policy.cardPresent();
  snapshot->usbReady = policy.usbReady();
  snapshot->ejectPending = policy.ejectPending();
  snapshot->writable = mscWritable;
  snapshot->reconciliationPending = reconciliationPending;
  Unlock();
}

bool AdvSdAccessLocalOperationBegin(bool cleanup) {
  Lock();
  // Read-only cleanup remains useful during reconciliation. Writable handle
  // cleanup is handled by AdvSdAccessLocalOperationBeginForHandle(), which
  // receives the handle's write property.
  const bool allowed =
      cleanup ? (policy.LocalAdmission() || policy.CleanupAdmission())
              : StrictWriteAdmissionLocked();
  if (allowed && localOperations != std::numeric_limits<uint32_t>::max()) {
    ++localOperations;
  } else if (allowed) {
    Unlock();
    return false;
  }
  Unlock();
  return allowed;
}

bool AdvSdAccessLocalWriteOperationBegin(void) {
  Lock();
  const bool allowed = WriteAdmissionLocked();
  if (allowed && localOperations != std::numeric_limits<uint32_t>::max()) {
    ++localOperations;
  } else if (allowed) {
    Unlock();
    return false;
  }
  Unlock();
  return allowed;
}

bool AdvSdAccessLocalWriteOperationBeginForPath(const char *path) {
  FileSystemPath::PathString normalized;
  const bool normalizedOk = FileSystemPath::NormalizePath(path, normalized);

  Lock();
  bool allowed = WriteAdmissionLocked();
  if (!allowed && reconciliationPending && policy.LocalAdmission() &&
      normalizedOk) {
    allowed = ReconciliationPathAllowedLocked(normalized);
  }
  if (allowed && localOperations != std::numeric_limits<uint32_t>::max()) {
    ++localOperations;
  } else if (allowed) {
    Unlock();
    return false;
  }
  Unlock();
  return allowed;
}

uint32_t AdvSdAccessLocalWritePathGeneration(const char *path) {
  FileSystemPath::PathString normalized;
  if (!FileSystemPath::NormalizePath(path, normalized)) {
    return 0;
  }
  Lock();
  const bool allowed = reconciliationPending && policy.LocalAdmission() &&
                       ReconciliationPathAllowedLocked(normalized);
  const uint32_t generation = allowed ? reconciliationSaveGeneration : 0;
  Unlock();
  return generation;
}

bool AdvSdAccessLocalOperationBeginForHandle(bool cleanup, bool write,
                                             uint32_t generation) {
  Lock();
  const bool permitted = reconciliationSaveActive &&
                         reconciliationSaveGeneration == generation &&
                         generation != 0 && policy.LocalAdmission();
  bool allowed = permitted;
  if (cleanup && !write) {
    // Closing or syncing a read-only object does not modify the volume and
    // must remain possible while the user inspects host changes.
    allowed = allowed || policy.LocalAdmission() || policy.CleanupAdmission();
  } else if (cleanup && write) {
    // Preparation may drain writable objects before the host owns the card.
    // After return, a writable close/sync is a write and needs the normal
    // local gate or the explicit Save As permit above.
    allowed = allowed || policy.state() == SdAccessState::Preparing ||
              (policy.LocalAdmission() && !reconciliationPending);
  } else {
    allowed =
        allowed || (write ? WriteAdmissionLocked() : policy.LocalAdmission());
  }
  if (allowed && localOperations != std::numeric_limits<uint32_t>::max()) {
    ++localOperations;
  } else if (allowed) {
    Unlock();
    return false;
  }
  Unlock();
  return allowed;
}

bool AdvSdAccessLocalOperationBeginForPreparation(void) {
  Lock();
  // This is the read-side filesystem admission path. Preparing is a draining
  // state, not permission for new application I/O; only cleanup operations
  // and operations already admitted before the transition may continue.
  const bool allowed = policy.LocalAdmission();
  if (allowed && localOperations != std::numeric_limits<uint32_t>::max()) {
    ++localOperations;
  } else if (allowed) {
    Unlock();
    return false;
  }
  Unlock();
  return allowed;
}

bool AdvSdAccessLocalAdmission(void) {
  Lock();
  const bool allowed = policy.LocalAdmission();
  Unlock();
  return allowed;
}

bool AdvSdAccessLocalWriteAdmission(void) {
  Lock();
  const bool allowed = StrictWriteAdmissionLocked();
  Unlock();
  return allowed;
}

bool AdvSdAccessReconciliationPending(void) {
  Lock();
  const bool pending = reconciliationPending;
  Unlock();
  return pending;
}

bool AdvSdAccessAcknowledgeReconciliation(void) {
  Lock();
  if (!policy.LocalAdmission() || !IsSdCardMounted()) {
    Unlock();
    return false;
  }
  reconciliationPending = false;
  reconciliationSaveActive = false;
  reconciliationSavePrefix.clear();
  mscHostSeen = false;
  hostWriteObserved = false;
  usbHostDetached = false;
  transportUnplugged = false;
  Unlock();
  return true;
}

void AdvSdAccessLocalOperationEnd(void) {
  Lock();
  if (localOperations != 0) {
    --localOperations;
  }
  Unlock();
}

bool AdvSdAccessLocalIdle(void) {
  Lock();
  const bool idle = localOperations == 0 && localHandles == 0;
  Unlock();
  return idle;
}

bool AdvSdAccessLocalOperationsIdle(void) {
  Lock();
  const bool idle = localOperations == 0;
  Unlock();
  return idle;
}

void AdvSdAccessLocalHandlesInvalidated(void) {
  Lock();
  localHandles = 0;
  Unlock();
}

void AdvSdAccessLocalHandleOpened(void) {
  Lock();
  if (localHandles != std::numeric_limits<uint32_t>::max()) {
    ++localHandles;
  }
  Unlock();
}

void AdvSdAccessLocalHandleClosed(void) {
  Lock();
  if (localHandles != 0) {
    --localHandles;
  }
  Unlock();
}

bool AdvSdAccessUsbOperationBegin(void) {
  Lock();
  const bool allowed = policy.UsbTransferAdmission() && mscPersonality;
  if (allowed && usbOperations != std::numeric_limits<uint32_t>::max()) {
    ++usbOperations;
  } else if (allowed) {
    Unlock();
    return false;
  }
  Unlock();
  return allowed;
}

bool AdvSdAccessUsbOperationBeginForEject(void) {
  Lock();
  const bool allowed = policy.UsbAdmission() && mscPersonality;
  if (allowed && usbOperations != std::numeric_limits<uint32_t>::max()) {
    ++usbOperations;
  } else if (allowed) {
    Unlock();
    return false;
  }
  Unlock();
  return allowed;
}

void AdvSdAccessUsbOperationEnd(void) {
  Lock();
  if (usbOperations != 0) {
    --usbOperations;
  }
  Unlock();
}

bool AdvSdAccessUsbIdle(void) {
  Lock();
  const bool callbacksIdle = usbOperations == 0;
  const bool mscActive = mscPersonality && tud_inited();
  Unlock();
  // A callback can return while TinyUSB still owns the data/status transfer.
  // Wait for the BOT command lifecycle as well as our callback count before
  // restarting USB or remounting the card.
  return callbacksIdle && (!mscActive || !tud_msc_is_busy());
}

bool AdvSdAccessCardRemoved(void) {
  Lock();
  const bool wasLocal = policy.state() == SdAccessState::Local;
  policy.CardRemoved();
  localInvalidationPending = true;
  pendingEjectValid = false;
  recoveryInsertPending = false;
  Unlock();
  SetError(wasLocal ? 0 : 10);
  // The controller now owns unmount and stale-handle invalidation for both
  // local and exported sessions.
  return true;
}

bool AdvSdAccessCardInserted(void) {
  Lock();
  const auto state = policy.state();
  if (state == SdAccessState::Local && !localInvalidationPending &&
      localOperations == 0 && localHandles == 0) {
    policy.CardInserted();
    Unlock();
    return false;
  }

  // Never let the GUI mount underneath an active MSC personality. The USB
  // task performs teardown first, then validates this insertion in Recovery.
  policy.CardInserted();
  if (state != SdAccessState::Recovery) {
    policy.Fail();
  }
  recoveryInsertPending = true;
  pendingEjectValid = false;
  Unlock();
  SetError(11);
  return true;
}

void AdvSdAccessUsbMounted(void) {
  Lock();
  usbHostDetached = false;
  transportUnplugged = false;
  if (mscPersonality) {
    mscHostSeen = true;
    if (policy.state() == SdAccessState::Exporting) {
      (void)policy.MarkExported(true);
    } else if (policy.state() == SdAccessState::Exported) {
      (void)policy.SetUsbReady(true);
    }
  }
  Unlock();
}

void AdvSdAccessUsbUnmounted(void) {
  bool unconfirmedEject = false;
  Lock();
  usbHostDetached = true;
  if (policy.state() == SdAccessState::Exported ||
      policy.state() == SdAccessState::Exporting) {
    if (policy.state() == SdAccessState::Exported && policy.ejectPending()) {
      // A lost eject status is not proof that the host flushed or ejected the
      // medium. Keep automatic writes closed and require card recovery.
      policy.Fail();
      recoveryInsertPending = policy.cardPresent();
      pendingEjectValid = false;
      unconfirmedEject = true;
    } else {
      (void)policy.SetUsbReady(false);
    }
  }
  Unlock();
  if (unconfirmedEject) {
    SetError(14);
  }
}

void AdvSdAccessTransportReset(void) {
  // Event hooks may run in interrupt context. Defer the policy transition and
  // all SD/USB teardown to the USB task.
  transportResetRequested = true;
}

void AdvSdAccessTransportUnplugged(void) {
  // DCD_EVENT_UNPLUGGED is the physical transport-loss signal used by the
  // ownership controller. Ordinary host unmount only sets usbHostDetached.
  transportUnplugged = true;
  usbHostDetached = true;
  AdvSdAccessTransportReset();
}

uint8_t AdvUsbMscPersonality(void) { return mscPersonality ? 1u : 0u; }

bool AdvUsbDeviceEnumerated(void) {
  return tud_inited() && tud_mounted() && !tud_suspended();
}

bool AdvSdCardMounted(void) { return IsSdCardMounted(); }

extern "C" void tud_msc_inquiry_cb(uint8_t lun, uint8_t vendor_id[8],
                                   uint8_t product_id[16],
                                   uint8_t product_rev[4]) {
  (void)lun;
  std::memset(vendor_id, ' ', 8);
  std::memset(product_id, ' ', 16);
  std::memset(product_rev, ' ', 4);
  std::memcpy(vendor_id, "XIPHONIC", 8);
  std::memcpy(product_id, "Advance SD", 10);
  std::memcpy(product_rev, "1.00", 4);
}

extern "C" bool tud_msc_test_unit_ready_cb(uint8_t lun) {
  UsbOperationScope operation;
  return operation.active() && lun == 0 && MscCapacityValid() &&
         SD_RawStatus() == 0;
}

extern "C" void tud_msc_capacity_cb(uint8_t lun, uint32_t *block_count,
                                    uint16_t *block_size) {
  if (block_count == nullptr || block_size == nullptr) {
    return;
  }
  Lock();
  const bool ready =
      lun == 0 && policy.UsbTransferAdmission() && MscCapacityValid();
  *block_count = ready ? mscBlockCount : 0;
  *block_size = ready ? mscBlockSize : 0;
  Unlock();
}

extern "C" int32_t tud_msc_read10_cb(uint8_t lun, uint32_t lba, uint32_t offset,
                                     void *buffer, uint32_t bufsize) {
  return MscTransfer(lun, lba, offset, buffer, bufsize, false);
}

extern "C" int32_t tud_msc_write10_cb(uint8_t lun, uint32_t lba,
                                      uint32_t offset, uint8_t *buffer,
                                      uint32_t bufsize) {
  return MscTransfer(lun, lba, offset, buffer, bufsize, true);
}

extern "C" bool tud_msc_is_writable_cb(uint8_t lun) {
  UsbOperationScope operation;
  Lock();
  const bool writable = operation.active() && lun == 0 && mscWritable &&
                        policy.UsbTransferAdmission();
  Unlock();
  return writable;
}

extern "C" bool tud_msc_start_stop_cb(uint8_t lun, uint8_t power_condition,
                                      bool start, bool load_eject) {
  (void)power_condition;
  UsbOperationScope operation(true);
  if (!operation.active() || lun != 0) {
    (void)tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
    return false;
  }
  Lock();
  const bool ejectInProgress = policy.ejectPending();
  Unlock();
  // Ordinary start/stop power commands do not relinquish media ownership, but
  // no new command is admitted after an eject has been requested.
  if (ejectInProgress && (!load_eject || start)) {
    (void)tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
    return false;
  }
  if (!load_eject || start) {
    if (load_eject && start) {
      Lock();
      const bool admission = policy.UsbTransferAdmission();
      Unlock();
      if (!admission || !MscCapacityValid() || SD_RawStatus() != 0) {
        (void)tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
        return false;
      }
    }
    return true;
  }
  Lock();
  const bool removalProhibited = mscRemovalProhibited;
  Unlock();
  if (removalProhibited) {
    (void)tud_msc_set_sense(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
    return false;
  }
  Lock();
  const bool duplicateEject = policy.state() == SdAccessState::Exported &&
                              policy.ejectPending() && policy.usbReady() &&
                              pendingEjectValid &&
                              pendingEjectSession == policy.usbSession();
  Unlock();
  if (duplicateEject) {
    // Repeating the same eject command is harmless while the first return is
    // still pending. A stale session cannot take this branch.
    return true;
  }

  Lock();
  const bool pending = policy.MarkPendingEject();
  const uint32_t ejectSession = policy.usbSession();
  Unlock();
  if (!pending) {
    (void)tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
    return false;
  }

  // Close new read/write admission before syncing. An in-flight transfer may
  // finish, but no new transfer can slip in while the medium is being flushed.
  // The pending-success marker is recorded only after the sync succeeds.
  if (SD_RawSync() != RES_OK) {
    Lock();
    (void)policy.CancelPendingEject();
    pendingEjectValid = false;
    pendingEjectSession = 0;
    Unlock();
    (void)tud_msc_set_sense(lun, SCSI_SENSE_HARDWARE_ERROR, 0x04, 0x00);
    return false;
  }

  Lock();
  const bool accepted = policy.state() == SdAccessState::Exported &&
                        policy.ejectPending() && policy.usbReady() &&
                        policy.usbSession() == ejectSession;
  if (accepted) {
    pendingEjectSession = ejectSession;
    pendingEjectValid = true;
  } else {
    (void)policy.CancelPendingEject();
    pendingEjectValid = false;
    pendingEjectSession = 0;
  }
  Unlock();
  if (!accepted) {
    (void)tud_msc_set_sense(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
    return false;
  }
  return true;
}

extern "C" bool
tud_msc_prevent_allow_medium_removal_cb(uint8_t lun, uint8_t prohibit_removal,
                                        uint8_t control) {
  (void)control;
  UsbOperationScope operation;
  if (!operation.active() || lun != 0) {
    return false;
  }
  Lock();
  mscRemovalProhibited = prohibit_removal != 0;
  Unlock();
  return true;
}

extern "C" int32_t tud_msc_scsi_cb(uint8_t lun, uint8_t const scsi_cmd[16],
                                   void *buffer, uint16_t bufsize) {
  (void)buffer;
  (void)bufsize;
  if (scsi_cmd == nullptr || scsi_cmd[0] != kScsiSynchronizeCache) {
    return MscError(lun, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0x00);
  }
  UsbOperationScope operation;
  if (!operation.active() || lun != 0) {
    return MscError(lun, SCSI_SENSE_NOT_READY, 0x3A, 0x00);
  }
  if (SD_RawSync() != RES_OK) {
    return MscError(lun, SCSI_SENSE_HARDWARE_ERROR, 0x04, 0x00);
  }
  return 0;
}

extern "C" void tud_msc_scsi_complete_cb(uint8_t lun,
                                         uint8_t const scsi_cmd[16]) {
  UsbOperationScope operation(true);
  if (!operation.active()) {
    return;
  }
  if (lun != 0 || scsi_cmd == nullptr ||
      scsi_cmd[0] != SCSI_CMD_START_STOP_UNIT) {
    return;
  }
  Lock();
  if (pendingEjectValid && pendingEjectSession == policy.usbSession()) {
    if (policy.CompletePendingEject(pendingEjectSession)) {
      pendingEjectValid = false;
    }
  }
  Unlock();
}

extern "C" uint8_t tud_msc_get_maxlun_cb(void) { return 1; }

extern "C" void tud_msc_read10_complete_cb(uint8_t lun) {
  UsbOperationScope operation(true);
  (void)lun;
}
extern "C" void tud_msc_write10_complete_cb(uint8_t lun) {
  UsbOperationScope operation(true);
  (void)lun;
}
