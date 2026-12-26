/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 */

#include "System/FileSystem/SdAccessPolicy.h"
#include "doctest/doctest.h"

namespace {
SdAccessEnableInput ReadyInput() {
  return SdAccessEnableInput{
      .cardMounted = true,
      .usbEnumerated = true,
      .idle = true,
  };
}
} // namespace

TEST_CASE("USB ownership requires a complete quiesced preparation") {
  SdAccessPolicy policy;
  auto input = ReadyInput();
  REQUIRE(policy.CanEnable(input));
  REQUIRE(policy.RequestEnable(input));
  CHECK(policy.state() == SdAccessState::Preparing);
  CHECK_FALSE(policy.RequestEnable(input));

  input.idle = false;
  CHECK_FALSE(policy.CanEnable(input));
  CHECK(policy.state() == SdAccessState::Preparing);
  CHECK(policy.MarkExporting());
  CHECK(policy.state() == SdAccessState::Exporting);
  CHECK(policy.MarkExported(true));
  CHECK(policy.UsbAdmission());
}

TEST_CASE("USB disk enable requires successful device enumeration") {
  SdAccessPolicy policy;
  auto input = ReadyInput();
  input.usbEnumerated = false;

  CHECK_FALSE(policy.CanEnable(input));
  CHECK_FALSE(policy.RequestEnable(input));
  CHECK(policy.state() == SdAccessState::Local);
}

TEST_CASE("Eject completion is session-bound and return remount is required") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  REQUIRE(policy.MarkExporting());
  REQUIRE(policy.MarkExported(true));
  REQUIRE(policy.MarkPendingEject());
  CHECK(policy.ejectPending());
  CHECK(policy.UsbAdmission());
  CHECK_FALSE(policy.UsbTransferAdmission());
  CHECK_FALSE(policy.CompletePendingEject(policy.usbSession() + 1));
  CHECK(policy.ejectPending());
  CHECK(policy.CompletePendingEject(policy.usbSession()));
  CHECK(policy.state() == SdAccessState::Returning);
  CHECK(policy.MarkReturned(false));
  CHECK(policy.state() == SdAccessState::Recovery);
  CHECK_FALSE(policy.LocalAdmission());
}

TEST_CASE(
    "A failed eject sync can reopen transfers without completing return") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  REQUIRE(policy.MarkExporting());
  REQUIRE(policy.MarkExported(true));
  REQUIRE(policy.MarkPendingEject());
  CHECK_FALSE(policy.UsbTransferAdmission());
  CHECK(policy.CancelPendingEject());
  CHECK(policy.UsbTransferAdmission());
  CHECK(policy.state() == SdAccessState::Exported);
  CHECK_FALSE(policy.CompletePendingEject(policy.usbSession()));

  REQUIRE(policy.MarkPendingEject());
  policy.SetUsbReady(false);
  CHECK_FALSE(policy.CompletePendingEject(policy.usbSession()));
  CHECK(policy.state() == SdAccessState::Exported);
}

TEST_CASE("Card and cable events close admission and recovery can reenter") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  REQUIRE(policy.MarkExporting());
  REQUIRE(policy.MarkExported(true));
  policy.CardRemoved();
  CHECK(policy.state() == SdAccessState::Recovery);
  CHECK_FALSE(policy.UsbAdmission());
  CHECK_FALSE(policy.LocalAdmission());
  policy.CardInserted();
  CHECK(policy.state() == SdAccessState::Recovery);
  CHECK_FALSE(policy.LocalAdmission());
  CHECK(policy.ResetAfterRecovery(true));
  CHECK(policy.state() == SdAccessState::Local);
  CHECK(policy.LocalAdmission());

  REQUIRE(policy.RequestEnable(ReadyInput()));
  policy.CableDetached();
  CHECK(policy.state() == SdAccessState::Preparing);
  CHECK(policy.RollbackPreparation(true));
  CHECK(policy.state() == SdAccessState::Local);
}

TEST_CASE("Local card removal requires validated reinsertion") {
  SdAccessPolicy policy;
  CHECK(policy.LocalAdmission());
  policy.CardRemoved();
  CHECK_FALSE(policy.LocalAdmission());
  CHECK(policy.state() == SdAccessState::Recovery);
  policy.CardInserted();
  CHECK_FALSE(policy.LocalAdmission());
  CHECK(policy.state() == SdAccessState::Recovery);
  REQUIRE(policy.ResetAfterRecovery(true));
  CHECK(policy.LocalAdmission());
}

TEST_CASE("Bus reset during preparation does not roll back ownership") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  const uint32_t session = policy.usbSession();

  policy.TransportReset();
  CHECK(policy.state() == SdAccessState::Preparing);
  CHECK(policy.usbSession() != session);
  CHECK_FALSE(policy.UsbAdmission());
  CHECK(policy.MarkExporting());
  CHECK(policy.MarkExported(true));
  CHECK(policy.UsbAdmission());
}

TEST_CASE("Bus reset preserves enumeration and waits for reconfiguration") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  REQUIRE(policy.MarkExporting());

  const uint32_t firstSession = policy.usbSession();
  policy.TransportReset();
  CHECK(policy.state() == SdAccessState::Exporting);
  CHECK(policy.usbSession() != firstSession);
  CHECK_FALSE(policy.UsbAdmission());
  CHECK(policy.MarkExported(true));
  CHECK(policy.UsbAdmission());

  const uint32_t secondSession = policy.usbSession();
  policy.TransportReset();
  CHECK(policy.state() == SdAccessState::Exported);
  CHECK(policy.usbSession() != secondSession);
  CHECK_FALSE(policy.UsbAdmission());
  CHECK(policy.SetUsbReady(true));
  CHECK(policy.UsbAdmission());
}

TEST_CASE("Reset invalidates eject completion without forcing recovery") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  REQUIRE(policy.MarkExporting());
  REQUIRE(policy.MarkExported(true));
  REQUIRE(policy.MarkPendingEject());
  const uint32_t session = policy.usbSession();

  policy.TransportReset();
  CHECK(policy.state() == SdAccessState::Exported);
  CHECK_FALSE(policy.ejectPending());
  CHECK_FALSE(policy.CompletePendingEject(session));
  CHECK(policy.state() == SdAccessState::Exported);
  CHECK(policy.SetUsbReady(true));
  CHECK(policy.UsbAdmission());
}

TEST_CASE("Reset during return does not prevent a checked remount") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  REQUIRE(policy.MarkExporting());
  REQUIRE(policy.MarkExported(true));
  REQUIRE(policy.MarkPendingEject());
  REQUIRE(policy.CompletePendingEject(policy.usbSession()));
  REQUIRE(policy.state() == SdAccessState::Returning);

  policy.TransportReset();
  CHECK(policy.state() == SdAccessState::Returning);
  CHECK(policy.MarkReturned(true));
  CHECK(policy.state() == SdAccessState::Local);
  CHECK(policy.LocalAdmission());
}

TEST_CASE("Duplicate and stale USB events cannot advance ownership") {
  SdAccessPolicy policy;
  REQUIRE(policy.RequestEnable(ReadyInput()));
  REQUIRE(policy.MarkExporting());
  CHECK_FALSE(policy.MarkExporting());
  REQUIRE(policy.MarkExported(true));
  CHECK_FALSE(policy.MarkExported(true));
  REQUIRE(policy.MarkPendingEject());
  CHECK_FALSE(policy.MarkPendingEject());
  const uint32_t session = policy.usbSession();
  CHECK_FALSE(policy.CompletePendingEject(session + 1));
  CHECK(policy.state() == SdAccessState::Exported);
  REQUIRE(policy.CompletePendingEject(session));
  CHECK(policy.state() == SdAccessState::Returning);
  CHECK_FALSE(policy.CompletePendingEject(session));
  CHECK(policy.MarkReturned(true));
  CHECK(policy.state() == SdAccessState::Local);
  CHECK(policy.LocalAdmission());
}
