/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#pragma once

#include <atomic>
#include <stdbool.h>
#include <stdint.h>

// Shared deterministic policy for the Advance USB host VBUS boost, which the
// BQ25601 charger controls separately from the FUSB303 cable role. The pure
// helpers below have no hardware dependencies so host tests can exercise the
// transition logic; the USB control path owns all I2C and TinyUSB calls.
namespace UsbHostPowerPolicy {

// Task-safe handoff of the device-wide "USB host power" setting. Updated on
// config load and on Devices screen edits; read by the USB control path when
// a host session starts. Default On keeps the powered-host behaviour for
// older config files, missing values, and invalid values.
inline std::atomic<bool> requestedEnabled{true};

inline void SetRequested(bool enabled) { requestedEnabled.store(enabled); }

inline bool GetRequested() { return requestedEnabled.load(); }

// The boost is requested only when the cable role is host and the setting is
// on. Non-host roles always request boost off.
constexpr bool DesiredForRole(bool isHost, bool settingEnabled) {
  return isHost && settingEnabled;
}

// Last successfully applied charger state. Unknown means the firmware has
// not yet confirmed a successful write; a failed write must never be treated
// as having switched the rail.
enum class AppliedState : uint8_t { Unknown = 0,
                                    Off,
                                    On };

constexpr bool MatchesDesired(AppliedState applied, bool desired) {
  switch (applied) {
  case AppliedState::Unknown:
    return false;
  case AppliedState::On:
    return desired;
  case AppliedState::Off:
  default:
    return !desired;
  }
}

// Host stack startup requires the requested boost state to have been applied
// successfully. Unpowered host mode therefore needs a confirmed boost-off
// write before the host stack starts.
constexpr bool HostStartupAllowed(AppliedState applied, bool desired) {
  return MatchesDesired(applied, desired);
}

// Per-connection latch. The requested policy is latched when a host session
// starts and retained through enumeration and any retry for that attachment;
// it is released on detach. Outside a session the boost is never requested.
struct Session {
  bool active;
  bool latchedEnabled;
};

constexpr void SessionBegin(Session &session, bool settingEnabled) {
  session.active = true;
  session.latchedEnabled = settingEnabled;
}

constexpr void SessionEnd(Session &session) {
  session.active = false;
  session.latchedEnabled = false;
}

constexpr bool SessionBoostDesired(const Session &session) {
  return session.active && session.latchedEnabled;
}

} // namespace UsbHostPowerPolicy