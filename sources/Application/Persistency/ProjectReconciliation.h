/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _PROJECT_RECONCILIATION_H_
#define _PROJECT_RECONCILIATION_H_

#include "System/FileSystem/CheckedFile.h"

namespace ProjectReconciliation {

enum class ProjectAction : uint8_t {
  ReloadActive,
  LoadExplicit,
  ChooseVersion,
  RecoveryRequired,
};

enum class ConfigAction : uint8_t {
  Unchanged,
  ValidateChanged,
  RecoveryRequired,
};

struct ProjectSnapshot {
  CheckedFile::FileFingerprint explicitBefore{};
  CheckedFile::FileFingerprint autosaveBefore{};
  CheckedFile::FileFingerprint explicitAfter{};
  CheckedFile::FileFingerprint autosaveAfter{};
  bool activeAutosave = false;
  CheckedFile::FileFingerprint configBefore{};
  CheckedFile::FileFingerprint configAfter{};
};

// Capture only the before side here. After fingerprints intentionally remain
// unreadable until CaptureAfter succeeds, preventing an incomplete snapshot
// from being classified as unchanged.
inline void CaptureBefore(FileSystem *fs, const char *explicitPath,
                          const char *autosavePath, const char *configPath,
                          ProjectSnapshot &snapshot) {
  snapshot.explicitBefore = CheckedFile::FingerprintFile(fs, explicitPath);
  snapshot.autosaveBefore = CheckedFile::FingerprintFile(fs, autosavePath);
  snapshot.configBefore = CheckedFile::FingerprintFile(fs, configPath);
  snapshot.explicitAfter = CheckedFile::FileFingerprint{};
  snapshot.autosaveAfter = CheckedFile::FileFingerprint{};
  snapshot.configAfter = CheckedFile::FileFingerprint{};
}

inline void CaptureAfter(FileSystem *fs, const char *explicitPath,
                         const char *autosavePath, const char *configPath,
                         ProjectSnapshot &snapshot) {
  snapshot.explicitAfter = CheckedFile::FingerprintFile(fs, explicitPath);
  snapshot.autosaveAfter = CheckedFile::FingerprintFile(fs, autosavePath);
  snapshot.configAfter = CheckedFile::FingerprintFile(fs, configPath);
}

inline ProjectAction DecideProject(const ProjectSnapshot &snapshot) {
  using CheckedFile::FileFingerprintStatus;
  const auto unreadable = [](const CheckedFile::FileFingerprint &file) {
    return file.status == FileFingerprintStatus::Unreadable;
  };
  if (unreadable(snapshot.explicitBefore) ||
      unreadable(snapshot.autosaveBefore) ||
      unreadable(snapshot.explicitAfter) ||
      unreadable(snapshot.autosaveAfter)) {
    return ProjectAction::RecoveryRequired;
  }

  const bool explicitChanged = !CheckedFile::SameFileFingerprint(
      snapshot.explicitBefore, snapshot.explicitAfter);
  const bool autosaveChanged = !CheckedFile::SameFileFingerprint(
      snapshot.autosaveBefore, snapshot.autosaveAfter);
  const bool explicitPresent =
      snapshot.explicitAfter.status == FileFingerprintStatus::Present;
  const bool autosavePresent =
      snapshot.autosaveAfter.status == FileFingerprintStatus::Present;

  if (!explicitChanged && !autosaveChanged) {
    if (snapshot.activeAutosave) {
      return autosavePresent ? ProjectAction::ReloadActive
                             : ProjectAction::RecoveryRequired;
    }
    return explicitPresent ? ProjectAction::ReloadActive
                           : ProjectAction::RecoveryRequired;
  }

  // A lone explicit-file edit is safe to load only when no autosave existed
  // on either side and the explicit file was present before the session.
  if (explicitChanged && !autosaveChanged &&
      snapshot.explicitBefore.status == FileFingerprintStatus::Present &&
      explicitPresent &&
      snapshot.autosaveBefore.status == FileFingerprintStatus::Missing &&
      snapshot.autosaveAfter.status == FileFingerprintStatus::Missing) {
    return ProjectAction::LoadExplicit;
  }

  // Every other change needs a visible choice. In particular, never let the
  // loader's normal autosave precedence decide for the user.
  return ProjectAction::ChooseVersion;
}

inline ConfigAction DecideConfig(const CheckedFile::FileFingerprint &before,
                                 const CheckedFile::FileFingerprint &after) {
  using CheckedFile::FileFingerprintStatus;
  if (before.status == FileFingerprintStatus::Unreadable ||
      after.status == FileFingerprintStatus::Unreadable) {
    return ConfigAction::RecoveryRequired;
  }
  if (CheckedFile::SameFileFingerprint(before, after)) {
    return ConfigAction::Unchanged;
  }
  if (before.status == FileFingerprintStatus::Present &&
      after.status == FileFingerprintStatus::Present) {
    return ConfigAction::ValidateChanged;
  }
  if (before.status == FileFingerprintStatus::Missing &&
      after.status == FileFingerprintStatus::Present) {
    return ConfigAction::ValidateChanged;
  }
  return ConfigAction::RecoveryRequired;
}

} // namespace ProjectReconciliation

#endif // _PROJECT_RECONCILIATION_H_
