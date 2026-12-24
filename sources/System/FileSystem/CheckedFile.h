/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 */

#ifndef _CHECKED_FILE_H_
#define _CHECKED_FILE_H_

#include "System/FileSystem/FileSystem.h"
#include "System/FileSystem/PathUtils.h"
#include <algorithm>
#include <cctype>
#include <cstdint>
#include <cstring>

namespace CheckedFile {

using PathString = FileSystemPath::PathString;

namespace detail {

inline bool HasSuffix(const PathString &path, const char *suffix) {
  const size_t suffixLength = std::strlen(suffix);
  return path.size() >= suffixLength &&
         std::strcmp(path.c_str() + path.size() - suffixLength, suffix) == 0;
}

inline bool VerifyFile(FileSystem *fs, const char *path,
                       uint64_t expectedSize) {
  if (fs == nullptr || path == nullptr) {
    return false;
  }

  FileHandle file = fs->Open(path, "r");
  if (!file) {
    return false;
  }

  uint8_t buffer[512];
  uint64_t remaining = expectedSize;
  bool valid = true;
  while (remaining != 0) {
    const size_t request =
        static_cast<size_t>(std::min<uint64_t>(remaining, sizeof(buffer)));
    const int32_t count = file->Read(buffer, static_cast<int32_t>(request));
    if (count <= 0 || static_cast<uint64_t>(count) > remaining) {
      valid = false;
      break;
    }
    remaining -= static_cast<uint64_t>(count);
  }

  if (valid) {
    uint8_t extra = 0;
    valid = file->Read(&extra, 1) == 0 && file->Error() == 0;
  }
  const bool finalized = file.Finalize();
  return valid && finalized;
}

inline bool SyncInstalledFile(FileSystem *fs, const char *path) {
  if (fs == nullptr || path == nullptr) {
    return false;
  }
  FileHandle file = fs->Open(path, "r+");
  if (!file) {
    return false;
  }
  // Do not short-circuit cleanup: a failed sync must still close the handle.
  const bool synced = file->Sync();
  const bool finalized = file.Finalize();
  return synced && finalized;
}

inline void PreserveRejectedInstallation(FileSystem *fs,
                                         const PathString &temporary,
                                         const PathString &destination,
                                         const PathString &backup,
                                         bool hadDestination) {
  // If there was no old destination, use the backup name for the rejected
  // new file so a restart still sees a recovery candidate.
  const char *rejected = hadDestination ? temporary.c_str() : backup.c_str();
  if (!fs->MoveFile(destination.c_str(), rejected) && !hadDestination) {
    (void)fs->MoveFile(destination.c_str(), temporary.c_str());
  }
  if (hadDestination) {
    // Keep both candidates if restoration cannot be completed.
    (void)fs->MoveFile(backup.c_str(), destination.c_str());
  }
}

} // namespace detail

inline bool MakeReplacementPaths(const char *destination, PathString &temporary,
                                 PathString &backup) {
  if (destination == nullptr || destination[0] == '\0') {
    return false;
  }

  PathString normalized;
  if (!FileSystemPath::NormalizePath(destination, normalized) ||
      !FileSystemPath::IsAbsolutePath(normalized.c_str()) ||
      normalized == "/" || detail::HasSuffix(normalized, ".tmp") ||
      detail::HasSuffix(normalized, ".bak")) {
    return false;
  }

  temporary = normalized;
  backup = normalized;
  constexpr char temporarySuffix[] = ".tmp";
  constexpr char backupSuffix[] = ".bak";
  if (temporary.size() + sizeof(temporarySuffix) - 1 > temporary.capacity() ||
      backup.size() + sizeof(backupSuffix) - 1 > backup.capacity()) {
    return false;
  }
  temporary.append(temporarySuffix);
  backup.append(backupSuffix);
  return !temporary.is_truncated() && !backup.is_truncated() &&
         temporary != normalized && backup != normalized && temporary != backup;
}

inline bool MakeReplacementPaths(FileSystem *fs, const char *destination,
                                 PathString &temporary, PathString &backup) {
  if (fs == nullptr || !MakeReplacementPaths(destination, temporary, backup)) {
    return false;
  }

  // Never truncate an unrelated stale temporary or backup. If either default
  // sidecar exists, add a bounded suffix to both candidates until the pair is
  // unused. This also keeps the temporary and backup names distinct.
  for (;;) {
    if (!fs->exists(temporary.c_str()) && !fs->exists(backup.c_str())) {
      return true;
    }
    if (temporary.size() == temporary.capacity() ||
        backup.size() == backup.capacity()) {
      return false;
    }
    temporary.push_back('_');
    backup.push_back('_');
  }
}

inline bool HasReplacementSidecars(FileSystem *fs, const char *destination) {
  if (fs == nullptr) {
    return true;
  }
  PathString temporary;
  PathString backup;
  if (!MakeReplacementPaths(destination, temporary, backup)) {
    return false;
  }

  PathString parent;
  if (!FileSystemPath::DirName(destination, parent)) {
    return true;
  }
  const char *temporaryLeaf = std::strrchr(temporary.c_str(), '/');
  const char *backupLeaf = std::strrchr(backup.c_str(), '/');
  if (temporaryLeaf == nullptr || backupLeaf == nullptr) {
    return true;
  }
  ++temporaryLeaf;
  ++backupLeaf;

  // Do not probe every possible underscore suffix: that can require dozens of
  // SD reads for one file before the RTOS scheduler starts. Page through the
  // parent instead, checking both sidecar patterns ourselves. Directory
  // entries must not be passed through a file filter: Advance and WASM listings
  // intentionally retain directories for navigation, and a one-entry filtered
  // result can therefore look truncated even when no sidecar exists.
  const auto isSidecar = [](const FileSystemEntry &entry, const char *name) {
    const size_t nameSize = std::strlen(name);
    if (entry.type != PFT_FILE || entry.name.size() < nameSize) {
      return false;
    }
    for (size_t i = 0; i < nameSize; ++i) {
      if (std::tolower(static_cast<unsigned char>(entry.name[i])) !=
          std::tolower(static_cast<unsigned char>(name[i]))) {
        return false;
      }
    }
    for (size_t i = nameSize; i < entry.name.size(); ++i) {
      if (entry.name[i] != '_') {
        return false;
      }
    }
    return true;
  };

  etl::vector<FileSystemEntry, 3> entries;
  size_t offset = 0;
  size_t total = 0;
  for (;;) {
    entries.clear();
    if (!fs->ListDirectoryPage(parent.c_str(), &entries, "", false, true,
                               offset, total)) {
      // A missing parent has no sidecars. If the parent exists but cannot be
      // listed, retain the conservative recovery requirement.
      return fs->exists(parent.c_str());
    }
    for (const auto &entry : entries) {
      if (isSidecar(entry, temporaryLeaf) || isSidecar(entry, backupLeaf)) {
        return true;
      }
    }
    if (entries.empty()) {
      return offset < total;
    }
    offset += entries.size();
    if (offset >= total) {
      break;
    }
  }
  return false;
}

enum class FileFingerprintStatus : uint8_t {
  Missing,
  Present,
  Unreadable,
};

struct FileFingerprint {
  FileFingerprintStatus status = FileFingerprintStatus::Unreadable;
  uint64_t size = 0;
  uint64_t hash = 0;
};

// Fingerprint a file without using timestamps or allocating a file-sized
// buffer. A failed existence check is resolved with a paged parent listing so
// an I/O error is not mistaken for a missing file.
inline FileFingerprint FingerprintFile(FileSystem *fs, const char *path) {
  FileFingerprint result{};
  if (fs == nullptr || path == nullptr) {
    return result;
  }

  PathString normalized;
  PathString parent;
  PathString leaf;
  if (!FileSystemPath::NormalizePath(path, normalized) || normalized == "/" ||
      !FileSystemPath::DirName(normalized.c_str(), parent) ||
      !FileSystemPath::BaseName(normalized.c_str(), leaf)) {
    return result;
  }

  bool found = fs->exists(normalized.c_str());
  if (!found) {
    etl::vector<FileSystemEntry, 3> entries;
    size_t offset = 0;
    size_t total = 0;
    for (;;) {
      entries.clear();
      if (!fs->ListDirectoryPage(parent.c_str(), &entries, "", false, true,
                                 offset, total)) {
        return result;
      }
      for (const auto &entry : entries) {
        if (entry.name == leaf.c_str()) {
          if (entry.type != PFT_FILE) {
            return result;
          }
          found = true;
          break;
        }
      }
      if (found || total == 0 || offset >= total) {
        break;
      }
      if (entries.empty()) {
        return result;
      }
      offset += entries.size();
      if (offset >= total) {
        break;
      }
    }
    if (!found) {
      result.status = FileFingerprintStatus::Missing;
      return result;
    }
  }

  FileHandle file = fs->Open(normalized.c_str(), "r");
  if (!file) {
    return result;
  }

  uint8_t buffer[512];
  uint64_t hash = UINT64_C(14695981039346656037);
  uint64_t size = 0;
  bool valid = true;
  for (;;) {
    const int32_t count = file->Read(buffer, sizeof(buffer));
    if (count < 0 || static_cast<size_t>(count) > sizeof(buffer) ||
        (count == 0 && file->Error() != 0)) {
      valid = false;
      break;
    }
    if (count == 0) {
      break;
    }
    if (size > UINT64_MAX - static_cast<uint64_t>(count)) {
      valid = false;
      break;
    }
    for (int32_t index = 0; index < count; ++index) {
      hash ^= buffer[index];
      hash *= UINT64_C(1099511628211);
    }
    size += static_cast<uint64_t>(count);
  }
  const bool finalized = file.Finalize();
  if (!valid || !finalized) {
    return result;
  }

  result.status = FileFingerprintStatus::Present;
  result.size = size;
  result.hash = hash;
  return result;
}

inline bool ReplaceFinalized(FileSystem *fs, const PathString &temporary,
                             const PathString &destination,
                             const PathString &backup, uint64_t expectedSize) {
  if (fs == nullptr ||
      !detail::VerifyFile(fs, temporary.c_str(), expectedSize) ||
      fs->exists(backup.c_str())) {
    return false;
  }

  const bool hadDestination = fs->exists(destination.c_str());
  if (hadDestination && !fs->MoveFile(destination.c_str(), backup.c_str())) {
    return false;
  }

  if (!fs->MoveFile(temporary.c_str(), destination.c_str())) {
    if (hadDestination) {
      // Keep both candidates if restoration cannot be completed.
      (void)fs->MoveFile(backup.c_str(), destination.c_str());
    }
    return false;
  }

  if (!detail::SyncInstalledFile(fs, destination.c_str())) {
    detail::PreserveRejectedInstallation(fs, temporary, destination, backup,
                                         hadDestination);
    return false;
  }

  if (hadDestination && !fs->DeleteFile(backup.c_str())) {
    // The new file is valid, but the old backup remains for recovery.
    return false;
  }
  return true;
}

inline bool FinalizeAndReplace(FileSystem *fs, FileHandle &file,
                               const PathString &temporary,
                               const PathString &destination,
                               const PathString &backup) {
  if (fs == nullptr || !file) {
    return false;
  }
  const uint64_t expectedSize = file->Tell64();
  if (expectedSize == UINT64_MAX) {
    (void)file.Finalize();
    return false;
  }
  if (!file.Finalize()) {
    return false;
  }
  return ReplaceFinalized(fs, temporary, destination, backup, expectedSize);
}

template <typename Writer>
inline bool WriteWithAndReplace(FileSystem *fs, const char *destination,
                                Writer &&writer) {
  if (fs == nullptr || destination == nullptr) {
    return false;
  }
  PathString destPath(destination);
  PathString temporary;
  PathString backup;
  if (!MakeReplacementPaths(fs, destPath.c_str(), temporary, backup)) {
    return false;
  }
  FileHandle file = fs->Open(temporary.c_str(), "w");
  if (!file) {
    return false;
  }
  if (!writer(file.get())) {
    (void)file.Finalize();
    return false;
  }
  return FinalizeAndReplace(fs, file, temporary, destPath, backup);
}

inline bool WriteAndReplace(FileSystem *fs, const PathString &temporary,
                            const PathString &destination,
                            const PathString &backup, const void *data,
                            uint64_t size) {
  if (fs == nullptr || (data == nullptr && size != 0)) {
    return false;
  }
  FileHandle file = fs->Open(temporary.c_str(), "w");
  if (!file) {
    return false;
  }

  const uint8_t *bytes = static_cast<const uint8_t *>(data);
  uint64_t written = 0;
  bool valid = true;
  while (written < size) {
    const int32_t request = static_cast<int32_t>(
        std::min<uint64_t>(size - written, static_cast<uint64_t>(INT32_MAX)));
    const int32_t count = file->Write(bytes + written, 1, request);
    if (count <= 0 || static_cast<uint64_t>(count) > size - written) {
      valid = false;
      break;
    }
    written += static_cast<uint64_t>(count);
  }
  if (!valid) {
    (void)file.Finalize();
    return false;
  }
  return FinalizeAndReplace(fs, file, temporary, destination, backup);
}

} // namespace CheckedFile

#endif // _CHECKED_FILE_H_
