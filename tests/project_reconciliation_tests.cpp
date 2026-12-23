/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 */

#include "Application/Persistency/ProjectReconciliation.h"
#include "System/FileSystem/FakeFileSystem.h"
#include "doctest/doctest.h"

namespace {
CheckedFile::FileFingerprint File(CheckedFile::FileFingerprintStatus status,
                                  uint64_t size = 0, uint64_t hash = 0) {
  return CheckedFile::FileFingerprint{
      .status = status, .size = size, .hash = hash};
}

constexpr auto Missing = CheckedFile::FileFingerprintStatus::Missing;
constexpr auto Present = CheckedFile::FileFingerprintStatus::Present;
constexpr auto Unreadable = CheckedFile::FileFingerprintStatus::Unreadable;
} // namespace

TEST_CASE("Unchanged project state reloads only the recorded active version") {
  const auto explicitFile = File(Present, 10, 1);
  const auto autosave = File(Present, 20, 2);
  ProjectReconciliation::ProjectSnapshot snapshot{
      .explicitBefore = explicitFile,
      .autosaveBefore = autosave,
      .explicitAfter = explicitFile,
      .autosaveAfter = autosave,
      .activeAutosave = false,
  };
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::ReloadActive);

  snapshot.activeAutosave = true;
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::ReloadActive);
}

TEST_CASE("Only an explicit project edit can load without a version choice") {
  ProjectReconciliation::ProjectSnapshot snapshot{
      .explicitBefore = File(Present, 10, 1),
      .autosaveBefore = File(Missing),
      .explicitAfter = File(Present, 10, 2),
      .autosaveAfter = File(Missing),
      .activeAutosave = false,
  };
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::LoadExplicit);

  snapshot.explicitBefore = File(Missing);
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::ChooseVersion);
}

TEST_CASE("Autosave edits and conflicting project changes require a choice") {
  ProjectReconciliation::ProjectSnapshot snapshot{
      .explicitBefore = File(Present, 10, 1),
      .autosaveBefore = File(Missing),
      .explicitAfter = File(Present, 10, 1),
      .autosaveAfter = File(Present, 20, 2),
      .activeAutosave = false,
  };
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::ChooseVersion);

  snapshot.explicitAfter = File(Present, 10, 3);
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::ChooseVersion);

  snapshot.explicitBefore = File(Present, 10, 1);
  snapshot.explicitAfter = File(Missing);
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::ChooseVersion);

  snapshot.explicitBefore = File(Present, 10, 1);
  snapshot.explicitAfter = File(Present, 10, 1);
  snapshot.autosaveBefore = File(Present, 20, 2);
  snapshot.autosaveAfter = File(Missing);
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::ChooseVersion);
}

TEST_CASE("Unreadable or absent project state stays in recovery") {
  ProjectReconciliation::ProjectSnapshot snapshot{
      .explicitBefore = File(Unreadable),
      .autosaveBefore = File(Missing),
      .explicitAfter = File(Present, 10, 1),
      .autosaveAfter = File(Missing),
      .activeAutosave = false,
  };
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::RecoveryRequired);

  snapshot.explicitBefore = File(Missing);
  snapshot.explicitAfter = File(Missing);
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::RecoveryRequired);
}

TEST_CASE("Snapshot capture drives the explicit and config decisions") {
  FakeFileSystem fs;
  fs.AddDirectory("/projects");
  fs.AddDirectory("/projects/demo");
  fs.AddFile("/projects/demo/ptsav.dat", "old");
  fs.AddFile("/.config.xml", "one");
  ProjectReconciliation::ProjectSnapshot snapshot{};
  ProjectReconciliation::CaptureBefore(&fs, "/projects/demo/ptsav.dat",
                                       "/projects/demo/autosave.dat",
                                       "/.config.xml", snapshot);

  fs.AddFile("/projects/demo/ptsav.dat", "new");
  fs.AddFile("/.config.xml", "two");
  ProjectReconciliation::CaptureAfter(&fs, "/projects/demo/ptsav.dat",
                                      "/projects/demo/autosave.dat",
                                      "/.config.xml", snapshot);
  CHECK(ProjectReconciliation::DecideProject(snapshot) ==
        ProjectReconciliation::ProjectAction::LoadExplicit);
  CHECK(ProjectReconciliation::DecideConfig(snapshot.configBefore,
                                            snapshot.configAfter) ==
        ProjectReconciliation::ConfigAction::ValidateChanged);
}

TEST_CASE("Config changes require validation and deletion stays in recovery") {
  using ProjectReconciliation::ConfigAction;
  const auto before = File(Present, 10, 1);
  CHECK(ProjectReconciliation::DecideConfig(before, before) ==
        ConfigAction::Unchanged);
  CHECK(ProjectReconciliation::DecideConfig(before, File(Present, 10, 2)) ==
        ConfigAction::ValidateChanged);
  CHECK(ProjectReconciliation::DecideConfig(File(Missing),
                                            File(Present, 10, 2)) ==
        ConfigAction::ValidateChanged);
  CHECK(ProjectReconciliation::DecideConfig(before, File(Missing)) ==
        ConfigAction::RecoveryRequired);
  CHECK(ProjectReconciliation::DecideConfig(before, File(Unreadable)) ==
        ConfigAction::RecoveryRequired);
}
