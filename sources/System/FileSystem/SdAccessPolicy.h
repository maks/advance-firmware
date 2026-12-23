/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _SD_ACCESS_POLICY_H_
#define _SD_ACCESS_POLICY_H_

#include <cstdint>

// The policy is deliberately independent of FreeRTOS, TinyUSB and FatFs. The
// Advance adapter owns the actual transitions and calls these methods while
// holding its serialization lock.
enum class SdAccessState : uint8_t {
  Local = 0,
  Preparing,
  Exporting,
  Exported,
  Returning,
  Recovery,
};

struct SdAccessEnableInput {
  bool cardMounted;
  bool usbEnumerated;
  bool idle;
};

class SdAccessPolicy {
public:
  SdAccessState state() const { return state_; }
  uint32_t cardGeneration() const { return cardGeneration_; }
  uint32_t usbSession() const { return usbSession_; }
  uint32_t transportEpoch() const { return transportEpoch_; }
  bool cardPresent() const { return cardPresent_; }
  bool usbReady() const { return usbReady_; }
  bool ejectPending() const { return ejectPending_; }

  bool CanEnable(const SdAccessEnableInput &input) const {
    return state_ == SdAccessState::Local && input.cardMounted &&
           input.usbEnumerated && input.idle && cardPresent_;
  }

  bool RequestEnable(const SdAccessEnableInput &input) {
    if (!CanEnable(input)) {
      return false;
    }
    state_ = SdAccessState::Preparing;
    usbReady_ = false;
    ejectPending_ = false;
    return true;
  }

  bool MarkExporting() {
    if (state_ != SdAccessState::Preparing || !cardPresent_) {
      return false;
    }
    state_ = SdAccessState::Exporting;
    usbReady_ = false;
    ++usbSession_;
    return true;
  }

  bool MarkExported(bool enumerated) {
    if (state_ != SdAccessState::Exporting || !cardPresent_ || !enumerated) {
      return false;
    }
    state_ = SdAccessState::Exported;
    usbReady_ = true;
    return true;
  }

  bool SetUsbReady(bool ready) {
    if (state_ != SdAccessState::Exported) {
      return false;
    }
    usbReady_ = ready;
    return true;
  }

  bool RequestReturn() {
    if (state_ != SdAccessState::Exported) {
      return false;
    }
    state_ = SdAccessState::Returning;
    usbReady_ = false;
    return true;
  }

  bool MarkPendingEject() {
    if (state_ != SdAccessState::Exported || !usbReady_ || ejectPending_) {
      return false;
    }
    ejectPending_ = true;
    return true;
  }

  bool CancelPendingEject() {
    if (state_ != SdAccessState::Exported || !usbReady_ || !ejectPending_) {
      return false;
    }
    // A failed sync must not leave the volume permanently read-only to USB.
    // The adapter clears its pending-session marker with this operation.
    ejectPending_ = false;
    return true;
  }

  bool CompletePendingEject(uint32_t session) {
    if (state_ != SdAccessState::Exported || !usbReady_ || !cardPresent_ ||
        !ejectPending_ || session != usbSession_) {
      return false;
    }
    ejectPending_ = false;
    return RequestReturn();
  }

  bool MarkReturned(bool remounted) {
    if (state_ != SdAccessState::Returning) {
      return false;
    }
    state_ = remounted && cardPresent_ ? SdAccessState::Local
                                       : SdAccessState::Recovery;
    usbReady_ = false;
    ejectPending_ = false;
    return true;
  }

  bool RollbackPreparation(bool remounted) {
    if (state_ != SdAccessState::Preparing &&
        state_ != SdAccessState::Exporting) {
      return false;
    }
    // Exporting is safe to roll back only before the MSC personality has
    // enumerated. The adapter checks that condition before calling this.
    state_ = remounted ? SdAccessState::Local : SdAccessState::Recovery;
    usbReady_ = false;
    ejectPending_ = false;
    return true;
  }

  void CardRemoved() {
    ++cardGeneration_;
    SetCardPresent(false);
  }

  void CardInserted() {
    ++cardGeneration_;
    // Presence is not proof of a valid mount. Recovery remains closed until
    // the adapter validates the root directory and calls ResetAfterRecovery.
    SetCardPresent(true);
  }

  void SetCardPresent(bool present) {
    cardPresent_ = present;
    if (!present) {
      usbReady_ = false;
      ejectPending_ = false;
      // Even a local removal invalidates the mounted volume. Reinsertion must
      // pass root validation through ResetAfterRecovery before admission.
      state_ = SdAccessState::Recovery;
    }
  }

  void CableDetached() {
    usbReady_ = false;
    ejectPending_ = false;
    if (state_ == SdAccessState::Exporting ||
        state_ == SdAccessState::Exported ||
        state_ == SdAccessState::Returning) {
      state_ = SdAccessState::Recovery;
    }
  }

  void TransportReset() {
    ++transportEpoch_;
    // Retire transfers from the old enumeration as well as closing admission.
    // A later mount must start with a fresh session before MSC I/O resumes.
    ++usbSession_;
    usbReady_ = false;
    ejectPending_ = false;
    // A reset is not proof of detach. Keep the ownership state closed until
    // the adapter has retired old transfers and revalidated enumeration.
  }

  void Fail() {
    state_ = SdAccessState::Recovery;
    usbReady_ = false;
    ejectPending_ = false;
  }

  bool ResetAfterRecovery(bool mounted) {
    if (state_ != SdAccessState::Recovery) {
      return false;
    }
    state_ = mounted ? SdAccessState::Local : SdAccessState::Recovery;
    cardPresent_ = mounted;
    usbReady_ = false;
    ejectPending_ = false;
    return mounted;
  }

  bool LocalAdmission() const {
    return state_ == SdAccessState::Local && cardPresent_;
  }

  bool CleanupAdmission() const {
    return state_ == SdAccessState::Preparing ||
           state_ == SdAccessState::Returning;
  }

  bool UsbAdmission() const {
    return state_ == SdAccessState::Exported && usbReady_ && cardPresent_;
  }

  bool UsbTransferAdmission() const { return UsbAdmission() && !ejectPending_; }

private:
  SdAccessState state_ = SdAccessState::Local;
  uint32_t cardGeneration_ = 1;
  uint32_t usbSession_ = 0;
  uint32_t transportEpoch_ = 0;
  bool cardPresent_ = true;
  bool usbReady_ = false;
  bool ejectPending_ = false;
};

#endif // _SD_ACCESS_POLICY_H_
