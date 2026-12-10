/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */
#include "Adapters/adv/system/advUsbRoleManager.h"
#include "Application/Model/UsbHostPowerPolicy.h"
#include "doctest/doctest.h"

using UsbHostPowerPolicy::AppliedState;
using UsbHostPowerPolicy::Session;

TEST_CASE("Host cable role is recognised from the FUSB303 status") {
  AdvUsbTypeCStatus status = {};
  status.cableState = ADV_USB_CABLE_HOST;

  CHECK(advUsbStatusIsHost(&status));
}

TEST_CASE("Non-host cable roles are not host") {
  AdvUsbTypeCStatus status = {};

  status.cableState = ADV_USB_CABLE_DETACHED;
  CHECK_FALSE(advUsbStatusIsHost(&status));

  status.cableState = ADV_USB_CABLE_DEVICE;
  CHECK_FALSE(advUsbStatusIsHost(&status));

  status.cableState = ADV_USB_CABLE_UNRESOLVED;
  CHECK_FALSE(advUsbStatusIsHost(&status));

  CHECK_FALSE(advUsbStatusIsHost(nullptr));
}

TEST_CASE("Boost is requested only for host role with power setting on") {
  // Host with power On requests boost.
  CHECK(UsbHostPowerPolicy::DesiredForRole(true, true));

  // Host with power Off keeps boost off: this is a valid configuration.
  CHECK_FALSE(UsbHostPowerPolicy::DesiredForRole(true, false));

  // Non-host roles always request boost off, regardless of the setting.
  CHECK_FALSE(UsbHostPowerPolicy::DesiredForRole(false, true));
  CHECK_FALSE(UsbHostPowerPolicy::DesiredForRole(false, false));
}

TEST_CASE("Unknown charger state blocks host startup until applied") {
  // Boot from an unknown charger state must not start the host stack or
  // count as matching either policy.
  CHECK_FALSE(UsbHostPowerPolicy::MatchesDesired(AppliedState::Unknown, true));
  CHECK_FALSE(UsbHostPowerPolicy::MatchesDesired(AppliedState::Unknown, false));
  CHECK_FALSE(
      UsbHostPowerPolicy::HostStartupAllowed(AppliedState::Unknown, false));
  CHECK_FALSE(
      UsbHostPowerPolicy::HostStartupAllowed(AppliedState::Unknown, true));
}

TEST_CASE("Applied state must match the desired boost for startup") {
  // Unpowered host mode requires a confirmed boost-off write before the
  // host stack starts.
  CHECK(UsbHostPowerPolicy::HostStartupAllowed(AppliedState::Off, false));
  CHECK_FALSE(UsbHostPowerPolicy::HostStartupAllowed(AppliedState::On, false));
  CHECK_FALSE(UsbHostPowerPolicy::HostStartupAllowed(AppliedState::Off, true));
  CHECK(UsbHostPowerPolicy::HostStartupAllowed(AppliedState::On, true));
}

TEST_CASE("Failed boost-off write never counts as applied") {
  // A failed write leaves the applied state unchanged, so a host that was
  // powered (applied On) stays blocked from unpowered startup, and the
  // startup-failure indication stays tied to the enable attempt only.
  AppliedState applied = AppliedState::On;
  const bool desiredBoost = false;

  // Simulate a failed write: applied must not move.
  const bool writeOk = false;
  if (writeOk) {
    applied = desiredBoost ? AppliedState::On : AppliedState::Off;
  }

  CHECK_FALSE(UsbHostPowerPolicy::MatchesDesired(applied, desiredBoost));
  CHECK_FALSE(UsbHostPowerPolicy::HostStartupAllowed(applied, desiredBoost));

  // A successful later write unblocks startup.
  applied = AppliedState::Off;
  CHECK(UsbHostPowerPolicy::MatchesDesired(applied, desiredBoost));
  CHECK(UsbHostPowerPolicy::HostStartupAllowed(applied, desiredBoost));
}

TEST_CASE(
    "Session latch holds the setting through retries and releases on detach") {
  // Latch On at host session start with the power setting on.
  Session session = {.active = false, .latchedEnabled = false};
  UsbHostPowerPolicy::SessionBegin(
      session, UsbHostPowerPolicy::DesiredForRole(true, true));
  CHECK(session.active);
  CHECK(session.latchedEnabled);
  CHECK(UsbHostPowerPolicy::SessionBoostDesired(session));

  // Retries for the same attachment keep the same latched setting even if
  // the device-wide setting changes underneath.
  UsbHostPowerPolicy::SetRequested(false);
  CHECK(UsbHostPowerPolicy::SessionBoostDesired(session));
  UsbHostPowerPolicy::SetRequested(true);

  // A detach ends the session and releases the latch: boost off.
  UsbHostPowerPolicy::SessionEnd(session);
  CHECK_FALSE(session.active);
  CHECK_FALSE(session.latchedEnabled);
  CHECK_FALSE(UsbHostPowerPolicy::SessionBoostDesired(session));
}

TEST_CASE("Detach during pending startup releases the latched policy") {
  // Latch a powered host session, then detach before the stack transition:
  // the pending host attempt is cancelled and boost is no longer requested.
  Session session = {.active = false, .latchedEnabled = false};
  UsbHostPowerPolicy::SessionBegin(session, true);
  CHECK(UsbHostPowerPolicy::SessionBoostDesired(session));

  UsbHostPowerPolicy::SessionEnd(session);
  CHECK_FALSE(UsbHostPowerPolicy::SessionBoostDesired(session));
  // With no session, the host startup gate stays closed for boost.
  CHECK_FALSE(UsbHostPowerPolicy::MatchesDesired(
      AppliedState::Unknown, UsbHostPowerPolicy::SessionBoostDesired(session)));
}

TEST_CASE("Unpowered host session latches boost off") {
  Session session = {.active = false, .latchedEnabled = false};
  UsbHostPowerPolicy::SessionBegin(
      session, UsbHostPowerPolicy::DesiredForRole(true, false));
  CHECK(session.active);
  CHECK_FALSE(session.latchedEnabled);
  CHECK_FALSE(UsbHostPowerPolicy::SessionBoostDesired(session));

  // Unpowered host startup is allowed once boost-off is confirmed applied.
  CHECK(UsbHostPowerPolicy::HostStartupAllowed(
      AppliedState::Off, UsbHostPowerPolicy::SessionBoostDesired(session)));
  CHECK_FALSE(UsbHostPowerPolicy::HostStartupAllowed(
      AppliedState::Unknown, UsbHostPowerPolicy::SessionBoostDesired(session)));
}