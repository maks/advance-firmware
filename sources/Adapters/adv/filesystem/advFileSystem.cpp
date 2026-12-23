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

#include "advFileSystem.h"
#include "Adapters/adv/usb/usb_disk.h"
#include "Externals/etl/include/etl/pool.h"
#include "Externals/etl/include/etl/string_utilities.h"
#include "FileHandle.h"
#include "FreeRTOS.h"
#include "System/FileSystem/FileSystemMath.h"
#include "System/FileSystem/PathUtils.h"
#include "task.h"
#include <cctype>
#include <cstdio>
#include <cstring>
#include <limits>

FATFS SDFatFS;
char SDPath[4];

static_assert(sizeof(FSIZE_t) == sizeof(uint64_t),
              "exFAT requires 64-bit FatFs file sizes");
static_assert(sizeof(LBA_t) == sizeof(uint32_t),
              "Advance cards in scope require 32-bit LBAs");

static etl::pool<PI_File, FF_FS_LOCK> filePool;

namespace {

PI_File *activeFiles = nullptr;

bool sdCardMounted = false;
FRESULT sdCardMountResult = FR_NOT_ENABLED;

static constexpr uint32_t FileCopyBufferSize = 64U * 1024U;

static BYTE fileCopyBuffer[FileCopyBufferSize]
    __attribute__((section(".SDRAM1_NC"))) __attribute__((aligned(32)));

class LocalOperation {
public:
  explicit LocalOperation(bool cleanup = false, bool write = false,
                          const char *writePath = nullptr,
                          uint32_t handleGeneration = 0)
      : active_(
            write
                ? (writePath != nullptr
                       ? AdvSdAccessLocalWriteOperationBeginForPath(writePath)
                       : AdvSdAccessLocalOperationBeginForHandle(
                             cleanup, true, handleGeneration))
                : (cleanup ? (handleGeneration != 0
                                  ? AdvSdAccessLocalOperationBeginForHandle(
                                        true, false, handleGeneration)
                                  : AdvSdAccessLocalOperationBegin(true))
                           : AdvSdAccessLocalOperationBeginForPreparation())) {}
  ~LocalOperation() {
    if (active_) {
      AdvSdAccessLocalOperationEnd();
    }
  }
  bool active() const { return active_; }

private:
  bool active_;
};

bool matchesFilter(const FileSystemPath::PathString &entryName,
                   const FileSystemPath::PathString &filter) {
  if (filter.empty()) {
    return true;
  }
  if (entryName.empty()) {
    return false;
  }

  FileSystemPath::PathString normalizedName(entryName);
  FileSystemPath::PathString normalizedFilter(filter);

  etl::to_lower_case(normalizedName);
  etl::to_lower_case(normalizedFilter);

  return normalizedName.find(normalizedFilter.c_str()) !=
         FileSystemPath::PathString::npos;
}

} // namespace

bool MountSdCard() {
  sdCardMounted = false;
  sdCardMountResult = f_mount(&SDFatFS, (TCHAR const *)SDPath, 1);
  if (sdCardMountResult != FR_OK) {
    Trace::Error("FILESYSTEM: Mount failed err:%d",
                 static_cast<int>(sdCardMountResult));
    (void)f_mount(nullptr, (TCHAR const *)SDPath, 0);
    return false;
  }

  DIR root = {};
  sdCardMountResult = f_opendir(&root, (TCHAR const *)"/");
  if (sdCardMountResult == FR_OK) {
    sdCardMountResult = f_closedir(&root);
  }
  if (sdCardMountResult != FR_OK) {
    Trace::Error("FILESYSTEM: Root validation failed err:%d",
                 static_cast<int>(sdCardMountResult));
    (void)f_mount(nullptr, (TCHAR const *)SDPath, 0);
    return false;
  }

  sdCardMounted = true;
  Trace::Log("FILESYSTEM", "Mounted and validated SD Card");
  return true;
}

void UnmountSdCard() {
  (void)f_mount(nullptr, (TCHAR const *)SDPath, 0);
  sdCardMounted = false;
  sdCardMountResult = FR_NOT_ENABLED;
}

bool ReinitializeSdCard() {
  UnmountSdCard();
  FATFS_UnLinkDriver(SDPath);
  (void)HAL_SD_DeInit(&hsd1);
  MX_SDMMC1_SD_Init();
  FATFS_LinkDriver(&SD_DMA_Driver, SDPath);
  if ((SD_DMA_Driver.disk_initialize(0) & STA_NOINIT) != 0) {
    return false;
  }
  return MountSdCard();
}

void InvalidateLocalFiles() {
  taskENTER_CRITICAL();
  while (activeFiles != nullptr) {
    PI_File *file = activeFiles;
    // The volume is already unmounted or the card is physically absent. Do
    // not call f_close on a stale FIL object; just release its pool storage.
    file->isOpen_ = false;
    file->closeFailed_ = false;
    file->writeFailed_ = false;
    file->finalizationFailed_ = false;
    file->operationError_ = FR_NOT_READY;
    filePool.destroy(file);
  }
  taskEXIT_CRITICAL();
  AdvSdAccessLocalHandlesInvalidated();
}

bool IsSdCardMounted() { return sdCardMounted; }

FRESULT GetSdCardMountResult() { return sdCardMountResult; }

advFileSystem::advFileSystem() {
  FATFS_LinkDriver(&SD_DMA_Driver, SDPath);
  (void)MountSdCard();
}

bool advFileSystem::isExFat() {
#if FF_FS_EXFAT
  return sdCardMounted && SDFatFS.fs_type == FS_EXFAT;
#else
  return false;
#endif
}

FileHandle advFileSystem::Open(const char *name, const char *mode) {
  const bool hasPlus = (mode != nullptr) && (std::strchr(mode, '+') != nullptr);
  BYTE rmode = 0;

  if (name == nullptr || *name == '\0' || mode == nullptr || !*mode) {
    Trace::Error("Invalid file name or mode: %s", mode ? mode : "(null)");
    return FileHandle();
  }

  Trace::Log("FILESYSTEM", "Open file:%s, mode:%s", name, mode);

  switch (*mode) {
  case 'r':
    rmode = FA_READ | (hasPlus ? FA_WRITE : 0);
    break;
  case 'w':
    rmode = FA_CREATE_ALWAYS | FA_WRITE | (hasPlus ? FA_READ : 0);
    break;
  default:
    Trace::Error("Invalid mode: %s", mode);
    return FileHandle();
  }
  const bool writable = (rmode & FA_WRITE) != 0;
  if (writable && FileSystem::RecoveryWriteBlocked()) {
    return FileHandle();
  }
  LocalOperation operation(false, writable, name);
  if (!operation.active()) {
    return FileHandle();
  }

  FIL cwd;
  PI_File *wFile = 0;
  FRESULT res = f_open(&cwd, name, rmode);
  if (res == FR_LOCKED) {
    Trace::Error("FILESYSTEM: Cannot open file (locked): %s (mode:%s)", name,
                 mode);
    return FileHandle();
  }
  if (res != FR_OK) {
    Trace::Error("FILESYSTEM: Cannot open file:%s (mode:%s, err:%d)", name,
                 mode, static_cast<int>(res));
    return FileHandle();
  }
  taskENTER_CRITICAL();
  const uint32_t reconciliationGeneration =
      writable ? AdvSdAccessLocalWritePathGeneration(name) : 0;
  wFile = filePool.create(cwd, writable, reconciliationGeneration);
  taskEXIT_CRITICAL();
  if (wFile == nullptr) {
    // Avoid leaking an open FATFS object when the pool is exhausted.
    f_close(&cwd);
    Trace::Error("FILESYSTEM: No file slots available (max %d)",
                 static_cast<int>(FF_FS_LOCK));
    return FileHandle();
  }
  AdvSdAccessLocalHandleOpened();
  return MakeFileHandle(wFile);
}

bool advFileSystem::ListDirectory(const char *absoluteDir,
                                  etl::ivector<FileSystemEntry> *entries,
                                  const char *filter, bool directoriesOnly,
                                  bool includeHidden) {
  size_t totalMatches = 0;
  const bool listed =
      ListDirectoryPage(absoluteDir, entries, filter, directoriesOnly,
                        includeHidden, 0, totalMatches);
  if (listed && entries != nullptr && totalMatches > entries->size()) {
    SetLastListDirectoryStatus(DirectoryListStatus::Truncated);
    return false;
  }
  return listed;
}

bool advFileSystem::ListDirectoryPage(const char *absoluteDir,
                                      etl::ivector<FileSystemEntry> *entries,
                                      const char *filter, bool directoriesOnly,
                                      bool includeHidden, size_t offset,
                                      size_t &totalMatches) {
  LocalOperation operation;
  totalMatches = 0;
  if (!operation.active()) {
    SetLastListDirectoryStatus(DirectoryListStatus::Error);
    return false;
  }
  SetLastListDirectoryStatus(DirectoryListStatus::Ok);
  totalMatches = 0;

  if (entries == nullptr) {
    Trace::Error("FILESYSTEM: ListDirectory received null entries vector");
    SetLastListDirectoryStatus(DirectoryListStatus::Error);
    return false;
  }

  entries->clear();
  FileSystemPath::PathString normalizedFilter;
  if (filter != nullptr) {
    normalizedFilter = filter;
  }

  FileSystemPath::PathString normalizedDir;
  if (!FileSystemPath::NormalizePath(absoluteDir, normalizedDir) ||
      !FileSystemPath::IsAbsolutePath(normalizedDir.c_str())) {
    Trace::Error("FILESYSTEM: ListDirectory requires an absolute directory");
    SetLastListDirectoryStatus(DirectoryListStatus::Error);
    return false;
  }

  DIR dir = {};
  FRESULT res = f_opendir(&dir, normalizedDir.c_str());
  if (res != FR_OK) {
    Trace::Error("FILESYSTEM: Failed to open directory %s (err:%d)",
                 normalizedDir.c_str(), static_cast<int>(res));
    SetLastListDirectoryStatus(DirectoryListStatus::Error);
    return false;
  }

  bool success = true;
  for (;;) {
    FILINFO fno = {};
    res = f_readdir(&dir, &fno);
    if (res != FR_OK) {
      Trace::Error("FILESYSTEM: Failed to read directory %s (err:%d)",
                   normalizedDir.c_str(), static_cast<int>(res));
      success = false;
      SetLastListDirectoryStatus(DirectoryListStatus::Error);
      break;
    }
    if (fno.fname[0] == '\0') {
      break;
    }
    if (std::strcmp(fno.fname, ".") == 0 || std::strcmp(fno.fname, "..") == 0) {
      continue;
    }

    const bool isDir = (fno.fattrib & AM_DIR) != 0;
    const bool isHidden = fno.fname[0] == '.';
    if (!includeHidden && isHidden) {
      continue;
    }
    if (directoriesOnly && !isDir) {
      continue;
    }
    FileSystemPath::PathString entryName(fno.fname);
    if (entryName.is_truncated()) {
      Trace::Error("FILESYSTEM: Entry name truncated in %s",
                   normalizedDir.c_str());
      success = false;
      SetLastListDirectoryStatus(DirectoryListStatus::Error);
      break;
    }
    if (!isDir && !matchesFilter(entryName, normalizedFilter)) {
      continue;
    }
    const size_t matchIndex = totalMatches++;
    if (matchIndex < offset) {
      continue;
    }
    if (entries->full()) {
      continue;
    }

    FileSystemEntry entry;
    entry.name = entryName;
    entry.type = isDir ? PFT_DIR : PFT_FILE;
    entry.size = isDir ? 0 : fno.fsize;
    entry.isHidden = isHidden;
    entries->push_back(entry);
  }

  const FRESULT closeResult = f_closedir(&dir);
  if (closeResult != FR_OK) {
    success = false;
    SetLastListDirectoryStatus(DirectoryListStatus::Error);
  }
  return success;
}

bool advFileSystem::DeleteFile(const char *path) {
  if (FileSystem::RecoveryWriteBlocked()) {
    return false;
  }
  LocalOperation operation(false, true, path);
  if (!operation.active()) {
    return false;
  }
  FILINFO fil;
  FRESULT res;
  res = f_stat(path, &fil);
  if (res != FR_OK) {
    Trace::Error("Path does not exist");
    return false;
  }
  if (fil.fattrib & AM_DIR) {
    Trace::Error("Path is not a file");
    return false;
  }
  return f_unlink(path) == FR_OK;
}

// directory has to be empty
bool advFileSystem::DeleteDir(const char *path) {
  if (FileSystem::RecoveryWriteBlocked()) {
    return false;
  }
  LocalOperation operation(false, true, path);
  if (!operation.active()) {
    return false;
  }
  FILINFO fil;
  FRESULT res;
  res = f_stat(path, &fil);
  if (res != FR_OK) {
    Trace::Error("Path does not exist");
    return false;
  }
  if (!(fil.fattrib & AM_DIR)) {
    Trace::Error("Path is not a directory");
    return false;
  }
  return f_unlink(path) == FR_OK;
}

void advFileSystem::BeginBatch() {}

void advFileSystem::EndBatch() {}

bool advFileSystem::exists(const char *path) {
  LocalOperation operation;
  if (!operation.active()) {
    return false;
  }
  if (path != nullptr && std::strcmp(path, "/") == 0) {
    DIR dir;
    const FRESULT dirResult = f_opendir(&dir, path);
    if (dirResult == FR_OK) {
      f_closedir(&dir);
      return true;
    }
    return false;
  }

  FILINFO fno;
  FRESULT res = f_stat(path, &fno);
  return res == FR_OK;
}

/**
 * Create a directory at the specified path.
 *
 * \param[in] path The path where the directory will be created.
 * \param[in] pFlag If true, create missing parent directories.
 *
 * \return true if the directory was successfully created, false otherwise.
 */
bool advFileSystem::makeDir(const char *path, bool pFlag) {
  if (FileSystem::RecoveryWriteBlocked()) {
    return false;
  }
  LocalOperation operation(false, true, path);
  if (!operation.active()) {
    return false;
  }
  if (!pFlag) {
    return f_mkdir(path) == FR_OK;
  }

  char tempPath[256];
  strncpy(tempPath, path, sizeof(tempPath));
  tempPath[sizeof(tempPath) - 1] = '\0'; // ensure null-termination

  size_t len = strlen(tempPath);
  if (len == 0)
    return false;

  // Iterate through the path and create components
  for (size_t i = 1; i < len; ++i) {
    if (tempPath[i] == '/') {
      tempPath[i] = '\0';

      FRESULT res = f_mkdir(tempPath);
      if (res != FR_OK && res != FR_EXIST) {
        return false;
      }

      tempPath[i] = '/'; // restore slash
    }
  }

  // Make final directory
  FRESULT res = f_mkdir(tempPath);
  return res == FR_OK || res == FR_EXIST;
}

bool advFileSystem::CopyFile(const char *srcFilename,
                             const char *destFilename) {
  if (FileSystem::RecoveryWriteBlocked()) {
    return false;
  }
  LocalOperation operation(false, true, destFilename);
  if (!operation.active()) {
    return false;
  }
  FIL fsrc = {};
  FIL fdst = {};
  UINT br = 0;
  UINT bw = 0;
  FRESULT res = f_open(&fsrc, srcFilename, FA_READ);
  if (res != FR_OK) {
    return false;
  }

  res = f_open(&fdst, destFilename, FA_WRITE | FA_CREATE_ALWAYS);
  if (res != FR_OK) {
    (void)f_close(&fsrc);
    return false;
  }

  bool copied = true;
  for (;;) {
    br = 0;
    res = f_read(&fsrc, fileCopyBuffer, sizeof(fileCopyBuffer), &br);
    if (res != FR_OK || br == 0) {
      copied = res == FR_OK;
      break;
    }
    bw = 0;
    res = f_write(&fdst, fileCopyBuffer, br, &bw);
    if (res != FR_OK || bw != br) {
      copied = false;
      break;
    }
  }

  const FRESULT sourceClose = f_close(&fsrc);
  const FRESULT destinationSync = f_sync(&fdst);
  const FRESULT destinationClose = f_close(&fdst);
  return copied && sourceClose == FR_OK && destinationSync == FR_OK &&
         destinationClose == FR_OK;
}

bool advFileSystem::MoveFile(const char *srcFilename,
                             const char *destFilename) {
  if (FileSystem::RecoveryWriteBlocked()) {
    return false;
  }
  LocalOperation operation(false, true, destFilename);
  return operation.active() &&
         (!AdvSdAccessReconciliationPending() ||
          AdvSdAccessLocalWritePathGeneration(srcFilename) != 0) &&
         f_rename(srcFilename, destFilename) == FR_OK;
}

bool advFileSystem::GetFreeSpaceBytes(const char *path, uint64_t &bytes) {
  LocalOperation operation;
  if (!operation.active()) {
    bytes = 0;
    return false;
  }
  if (path == nullptr) {
    bytes = 0;
    return false;
  }
  DWORD freeClusters = 0;
  FATFS *filesystem = nullptr;
  if (f_getfree(path, &freeClusters, &filesystem) != FR_OK ||
      filesystem == nullptr || filesystem->csize == 0) {
    bytes = 0;
    return false;
  }
  const uint64_t bytesPerCluster =
      static_cast<uint64_t>(filesystem->csize) * 512ULL;
  if (bytesPerCluster == 0 ||
      freeClusters > std::numeric_limits<uint64_t>::max() / bytesPerCluster) {
    bytes = 0;
    return false;
  }
  bytes = static_cast<uint64_t>(freeClusters) * bytesPerCluster;
  return true;
}

bool advFileSystem::RenameDir(const char *srcPath, const char *destPath) {
  if (FileSystem::RecoveryWriteBlocked()) {
    return false;
  }
  LocalOperation operation(false, true, destPath);
  if (!operation.active() ||
      (AdvSdAccessReconciliationPending() &&
       AdvSdAccessLocalWritePathGeneration(srcPath) == 0)) {
    return false;
  }
  if (srcPath == nullptr || destPath == nullptr || exists(destPath)) {
    return false;
  }
  FILINFO info;
  if (f_stat(srcPath, &info) != FR_OK || (info.fattrib & AM_DIR) == 0) {
    return false;
  }
  return f_rename(srcPath, destPath) == FR_OK;
}

PI_File::PI_File(FIL file, bool writable, uint32_t reconciliationGeneration)
    : file_(file), isOpen_(true), writable_(writable), writeFailed_(false),
      closeFailed_(false), finalizationFailed_(false),
      reconciliationGeneration_(reconciliationGeneration),
      operationError_(FR_OK), nextActive_(activeFiles) {
  activeFiles = this;
}

void PI_File::UnlinkActive() {
  PI_File **link = &activeFiles;
  while (*link != nullptr) {
    if (*link == this) {
      *link = nextActive_;
      nextActive_ = nullptr;
      return;
    }
    link = &(*link)->nextActive_;
  }
}

PI_File::~PI_File() {
  if (isOpen_) {
    (void)Close();
  }
  UnlinkActive();
}

int PI_File::Read(void *ptr, int size) {
  LocalOperation operation;
  if (!operation.active()) {
    operationError_ = FR_NOT_READY;
    return -1;
  }
  if (!isOpen_ || size < 0 || (size > 0 && ptr == nullptr)) {
    operationError_ = FR_INVALID_PARAMETER;
    return -1;
  }
  if (size == 0) {
    return 0;
  }

  UINT read = 0;
  const FRESULT res = f_read(&file_, ptr, static_cast<UINT>(size), &read);
  if (res != FR_OK) {
    operationError_ = res;
    return -1;
  }
  return static_cast<int>(read);
}

void PI_File::Seek(long offset, int whence) {
  if (writable_ && FileSystem::RecoveryWriteBlocked()) {
    operationError_ = FR_NOT_READY;
    return;
  }
  LocalOperation operation(false, writable_, nullptr,
                           reconciliationGeneration_);
  if (!operation.active()) {
    operationError_ = FR_NOT_READY;
    return;
  }
  if (!isOpen_) {
    operationError_ = FR_INVALID_OBJECT;
    return;
  }

  uint64_t target = 0;
  if (!FileSystemMath::ResolveSignedSeek(f_tell(&file_), f_size(&file_),
                                         static_cast<int64_t>(offset), whence,
                                         target) ||
      target > static_cast<uint64_t>(std::numeric_limits<FSIZE_t>::max()) ||
      (!writable_ && target > f_size(&file_))) {
    operationError_ = FR_INVALID_PARAMETER;
    Trace::Error("FILESYSTEM: Invalid seek offset/whence: %d", whence);
    return;
  }

  const FRESULT res = f_lseek(&file_, static_cast<FSIZE_t>(target));
  if (res != FR_OK || f_tell(&file_) != target) {
    operationError_ = res == FR_OK ? FR_DISK_ERR : res;
    Trace::Error("FILESYSTEM: f_lseek failed err:%d", static_cast<int>(res));
  }
}

int PI_File::GetC() {
  LocalOperation operation;
  if (!operation.active() || !isOpen_) {
    operationError_ = isOpen_ ? FR_NOT_READY : FR_INVALID_OBJECT;
    return EOF;
  }
  BYTE c = 0;
  UINT bytesRead = 0;
  const FRESULT res = f_read(&file_, &c, 1, &bytesRead);
  if (res != FR_OK) {
    operationError_ = res;
    return EOF;
  }
  if (bytesRead == 0) {
    return EOF;
  }
  return static_cast<int>(c);
}

int PI_File::Write(const void *ptr, int size, int nmemb) {
  if (FileSystem::RecoveryWriteBlocked()) {
    operationError_ = FR_NOT_READY;
    return -1;
  }
  LocalOperation operation(false, true, nullptr, reconciliationGeneration_);
  if (!operation.active()) {
    operationError_ = FR_NOT_READY;
    return -1;
  }
  uint32_t length = 0;
  if (!isOpen_ || writeFailed_ ||
      !FileSystemMath::CheckedWriteLength(size, nmemb, length) ||
      (length > 0 && ptr == nullptr)) {
    writeFailed_ = true;
    operationError_ = FR_INVALID_PARAMETER;
    return -1;
  }
  if (length == 0) {
    return 0;
  }

  UINT written = 0;
  const FRESULT res = f_write(&file_, ptr, static_cast<UINT>(length), &written);
  if (res != FR_OK || written != length) {
    writeFailed_ = true;
    operationError_ = res == FR_OK ? FR_DISK_ERR : res;
    Trace::Error("FILESYSTEM: f_write failed err:%d/short:%u",
                 static_cast<int>(res), static_cast<unsigned>(written));
    return res == FR_OK ? static_cast<int>(written) : -1;
  }
  return static_cast<int>(written);
}

long PI_File::Tell() {
  LocalOperation operation;
  if (!operation.active()) {
    return -1;
  }
  const uint64_t position = Tell64();
  if (position == UINT64_MAX ||
      position > static_cast<uint64_t>(std::numeric_limits<long>::max())) {
    return -1;
  }
  return static_cast<long>(position);
}

bool PI_File::Seek64(uint64_t offset, int whence) {
  if (writable_ && FileSystem::RecoveryWriteBlocked()) {
    operationError_ = FR_NOT_READY;
    return false;
  }
  LocalOperation operation(false, writable_, nullptr,
                           reconciliationGeneration_);
  if (!operation.active()) {
    operationError_ = FR_NOT_READY;
    return false;
  }
  if (!isOpen_) {
    operationError_ = FR_INVALID_OBJECT;
    return false;
  }

  uint64_t target = 0;
  if (!FileSystemMath::ResolveUnsignedSeek(f_tell(&file_), f_size(&file_),
                                           offset, whence, target) ||
      target > static_cast<uint64_t>(std::numeric_limits<FSIZE_t>::max()) ||
      (!writable_ && target > f_size(&file_))) {
    operationError_ = FR_INVALID_PARAMETER;
    return false;
  }

  const FRESULT res = f_lseek(&file_, static_cast<FSIZE_t>(target));
  if (res != FR_OK || f_tell(&file_) != target) {
    operationError_ = res == FR_OK ? FR_DISK_ERR : res;
    return false;
  }
  return true;
}

uint64_t PI_File::Tell64() {
  LocalOperation operation;
  if (!operation.active()) {
    return UINT64_MAX;
  }
  return isOpen_ ? static_cast<uint64_t>(f_tell(&file_)) : UINT64_MAX;
}

int PI_File::Error() {
  if (operationError_ != FR_OK) {
    return static_cast<int>(operationError_);
  }
  return isOpen_ ? static_cast<int>(f_error(&file_)) : FR_OK;
}

bool PI_File::Close() {
  if (writable_ && FileSystem::RecoveryWriteBlocked()) {
    operationError_ = FR_NOT_READY;
    return false;
  }
  LocalOperation operation(true, writable_, nullptr, reconciliationGeneration_);
  if (!operation.active()) {
    operationError_ = FR_NOT_READY;
    return false;
  }
  if (!isOpen_) {
    return !closeFailed_;
  }

  const FRESULT res = f_close(&file_);
  if (res == FR_OK) {
    isOpen_ = false;
    AdvSdAccessLocalHandleClosed();
    return true;
  }

  closeFailed_ = true;
  operationError_ = res;
  Trace::Error("FILESYSTEM: f_close failed err:%d", static_cast<int>(res));
  return false;
}

bool PI_File::Sync() {
  if (writable_ && FileSystem::RecoveryWriteBlocked()) {
    operationError_ = FR_NOT_READY;
    return false;
  }
  LocalOperation operation(true, writable_, nullptr, reconciliationGeneration_);
  if (!operation.active()) {
    operationError_ = FR_NOT_READY;
    return false;
  }
  if (!isOpen_) {
    operationError_ = FR_INVALID_OBJECT;
    return false;
  }

  const FRESULT res = f_sync(&file_);
  if (res != FR_OK) {
    operationError_ = res;
    Trace::Error("FILESYSTEM: f_sync failed err:%d", static_cast<int>(res));
    return false;
  }
  return !writeFailed_;
}

bool PI_File::Finalize() {
  if (writable_ && FileSystem::RecoveryWriteBlocked()) {
    finalizationFailed_ = true;
    return false;
  }
  LocalOperation operation(true, writable_, nullptr, reconciliationGeneration_);
  if (!operation.active()) {
    finalizationFailed_ = true;
    return false;
  }
  if (!isOpen_) {
    return !writeFailed_ && !closeFailed_ && !finalizationFailed_;
  }

  const bool synced = Sync();
  const int error = Error();
  const bool closed = Close();
  if (writeFailed_ || !synced || error != 0 || !closed) {
    finalizationFailed_ = true;
  }
  return !finalizationFailed_;
}

void PI_File::Dispose() {
  if (isOpen_ && !closeFailed_ && !Close()) {
    return;
  }

  // A failed close or finalization must not release a FatFs object that may
  // still be registered. Keep its pool slot quarantined until recovery.
  if (isOpen_ || closeFailed_) {
    return;
  }

  taskENTER_CRITICAL();
  filePool.destroy(this);
  taskEXIT_CRITICAL();
}
