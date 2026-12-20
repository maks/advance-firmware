/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 *
 * Inherited BSD-licensed material remains BSD-3-Clause.
 * New original contributions by xiphonics, inc. are GPL-3.0-only.
 * Previously granted BSD permissions are preserved. See LICENSING.md.
 */

#include "record.h"
#include "Application/Instruments/WavHeader.h"
#include "Application/Persistency/PersistenceConstants.h"
#include "Application/Player/Player.h"
#include "System/Console/Trace.h"
#include "System/FileSystem/FileSystem.h"
#include "System/FileSystem/PathUtils.h"
#include "advLineInCapture.h"
#include "sai.h"
#include "sd_diskio.h"
#include "tlv320aic3204.h"
#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>

static FileHandle RecordFile;

static constexpr uint32_t kRecordSampleRate = 44100;
// Scratch space for one half of the DMA ring. Capture is streamed to the WAV
// from the record task, so recording duration is limited by SD/WAV capacity,
// not by a multi-megabyte RAM buffer.
static constexpr uint32_t kRecordScratchSamples = RECORD_BUFFER_SIZE / 2;
static constexpr uint32_t kStopRecordingTimeoutMs = 30000;
// On ADV hardware, mic signal is present on the even interleaved lane.
static constexpr uint8_t kMicInputLaneIndex = 0;

__attribute__((section(".SDRAM1_NC")))
__attribute__((aligned(32))) uint16_t recordBuffer[RECORD_BUFFER_SIZE];
__attribute__((section(".SDRAM1_NC"))) __attribute__((
    aligned(32))) static uint16_t recordScratch[kRecordScratchSamples];

TaskHandle_t RecordHandle = NULL;

static volatile bool recordingActive = false;
// Remains true through stop/finalization until the peripheral is handed back.
static volatile bool captureSessionActive = false;
static volatile bool writeInProgress = false;
static volatile bool savingInProgress = false;
static volatile uint8_t savingProgressPercent = 0;
// True only when the latest recording was successfully persisted to disk.
static volatile bool lastRecordingSavedAudio = false;
// True only for explicit recording sessions (not monitor-only streaming).
static volatile bool recordingSessionActive = false;
// Set when the recording is to be thrown away rather than saved to the sdcard.
static volatile bool cancelRequested = false;

static volatile bool monitoringOnly = false;
static volatile uint8_t buffersToSkip = 0;

static int32_t lineInGainDb = 0;
static int32_t micGainDb = 0;

bool IsRecordingActive() { return recordingActive; }
bool IsSavingRecording() { return savingInProgress; }
uint8_t GetSavingProgressPercent() { return savingProgressPercent; }
bool DidLastRecordingCaptureAudio() { return lastRecordingSavedAudio; }

// Tracking which half is ready
static volatile bool isHalfBuffer = false;
static bool first_pass = true;
static uint32_t start = 0;
static uint32_t totalSamplesWritten = 0;
static uint32_t recordDuration_ = MAX_INT32;
static RecordSource source_ = AllOff;
static uint64_t totalRecordBytes = 0;
static bool recordingWriteFailed = false;
static bool wavLimitReached = false;
static FileSystemPath::PathString recordingFilename_;
static uint16_t recordChannelCount = 2;

namespace {

bool resolveRecordingPath(const FileSystemPath::PathString &path,
                          FileSystemPath::PathString &resolvedPath) {
  if (path.empty() || path.is_truncated() ||
      !FileSystemPath::NormalizePath(path.c_str(), resolvedPath) ||
      !FileSystemPath::IsAbsolutePath(resolvedPath.c_str())) {
    Trace::Error("RECORD: recording path must be absolute: %s", path.c_str());
    return false;
  }

  return true;
}

} // namespace

static bool DeleteRecordingFile(const char *filename) {
  if (!filename || filename[0] == '\0') {
    return false;
  }

  FileSystemPath::PathString requestedPath(filename);
  FileSystemPath::PathString recordingPath;
  if (!resolveRecordingPath(requestedPath, recordingPath)) {
    return false;
  }

  auto fs = FileSystem::GetInstance();
  if (!fs) {
    Trace::Error("RECORD: filesystem unavailable while deleting recording");
    return false;
  }
  if (!fs->DeleteFile(recordingPath.c_str())) {
    Trace::Error("RECORD: failed to delete file %s", recordingPath.c_str());
    return false;
  }
  return true;
}

static bool OpenRecordingWav() {
  auto fs = FileSystem::GetInstance();
  if (!fs || fs->exists(recordingFilename_.c_str())) {
    Trace::Error("RECORD: recording path unavailable or already exists");
    return false;
  }
  RecordFile = fs->Open(recordingFilename_.c_str(), "w");
  if (!RecordFile ||
      !WavHeaderWriter::WriteHeader(RecordFile.get(), kRecordSampleRate,
                                    recordChannelCount, 2)) {
    Trace::Error("RECORD: could not initialize WAV %s",
                 recordingFilename_.c_str());
    RecordFile.reset();
    DeleteRecordingFile(recordingFilename_.c_str());
    return false;
  }
  totalRecordBytes = 0;
  wavLimitReached = false;
  return true;
}

static bool AppendRecordingSamples(const uint16_t *samples, uint32_t count) {
  constexpr uint64_t kMaxWavDataBytes = UINT32_MAX - 36ULL;
  if (!RecordFile) {
    return false;
  }
  const uint64_t availableBytes = kMaxWavDataBytes - totalRecordBytes;
  uint32_t writeCount = static_cast<uint32_t>(
      std::min<uint64_t>(count, availableBytes / sizeof(uint16_t)));
  writeCount -= writeCount % recordChannelCount;
  wavLimitReached = writeCount < count;
  if (writeCount == 0) {
    return true;
  }
  writeInProgress = true;
  const int written =
      RecordFile->Write(samples, static_cast<int>(sizeof(uint16_t)),
                        static_cast<int>(writeCount));
  writeInProgress = false;
  if (written != static_cast<int>(writeCount)) {
    Trace::Error("RECORD: SD write failed (file err=%d)", RecordFile->Error());
    return false;
  }
  totalRecordBytes += static_cast<uint64_t>(writeCount) * sizeof(uint16_t);
  totalSamplesWritten = static_cast<uint32_t>(
      totalRecordBytes / (recordChannelCount * sizeof(uint16_t)));
  return true;
}

static bool FinalizeRecordingWav() {
  if (!RecordFile) {
    return false;
  }
  const uint32_t frames = static_cast<uint32_t>(
      totalRecordBytes / (recordChannelCount * sizeof(uint16_t)));
  const bool ok = RecordFile->Sync() &&
                  WavHeaderWriter::UpdateFileSize(RecordFile.get(), frames,
                                                  recordChannelCount, 2);
  RecordFile.reset();
  if (!ok) {
    DeleteRecordingFile(recordingFilename_.c_str());
  }
  return ok;
}

// Swap L/R channels for interleaved 16-bit stereo using a 32-bit rotate.
// 'size' is the number of uint16_t entries; assumes even (multiple of 2).
static inline void SwapChannelsToBuffer(const uint16_t *src, uint16_t *dst,
                                        uint32_t size) {
  uint32_t words = size >> 1; // two samples per 32-bit word
  const uint32_t *src32 = reinterpret_cast<const uint32_t *>(src);
  uint32_t *dst32 = reinterpret_cast<uint32_t *>(dst);
  for (uint32_t i = 0; i < words; ++i) {
    uint32_t lr = src32[i];
    // Rotate by 16 bits: [RRRR][LLLL] -> [LLLL][RRRR]
    dst32[i] = (lr >> 16) | (lr << 16);
  }
}

StaticSemaphore_t xSemaphoreBuffer;
SemaphoreHandle_t recordingFinishedSemaphore = NULL;

static void ApplyInputSource(RecordSource source) {
  switch (source) {
  case LineIn:
    tlv320_disable_mic();
    tlv320_enable_linein();
    tlv320_set_linein_analog_gain_db(lineInGainDb);
    break;
  case Mic:
    tlv320_disable_linein();
    tlv320_enable_mic();
    tlv320_set_mic_digital_gain_db(micGainDb);
    break;
  case USBIn:
    // TODO:
    NAssert(false);
    break;
  case AllOff:
    // default to all off
    tlv320_disable_linein();
    tlv320_disable_mic();
    break;
  }
}

void SetInputSource(RecordSource source) {
  source_ = source;
  if (!captureSessionActive) {
    return;
  }
  ApplyInputSource(source_);
}

void SetLineInGain(int32_t gainDb) {
  lineInGainDb = gainDb;
  if (captureSessionActive && source_ == LineIn) {
    tlv320_set_linein_analog_gain_db(lineInGainDb);
  }
}

void SetMicGain(int32_t gainDb) {
  micGainDb = gainDb;
  if (captureSessionActive && source_ == Mic) {
    tlv320_set_mic_digital_gain_db(micGainDb);
  }
}

void StartMonitoring() {

  // The record path takes SAI block B and the codec for itself
  if (!AdvLineInCapture::GetInstance().setRecordSessionActive(true)) {
    return;
  }
  recordingFinishedSemaphore = xSemaphoreCreateBinaryStatic(&xSemaphoreBuffer);

  // Set the flag for monitoring-only mode
  monitoringOnly = true;
  recordingSessionActive = false;
  // Monitoring should not inherit a prior recording timeout.
  recordDuration_ = MAX_INT32;
  start = xTaskGetTickCount();
  recordingActive = true; // Use this to keep the task loop active
  first_pass = true;      // Ensure StartRecordStreaming is called
  captureSessionActive = true;
  if (source_ != AllOff) {
    ApplyInputSource(source_);
  }

  // Clear the buffer and start the SAI DMA
  memset(recordBuffer, 0, RECORD_BUFFER_SIZE * sizeof(uint16_t));
  HAL_SAI_Receive_DMA(&hsai_BlockB1, (uint8_t *)recordBuffer,
                      RECORD_BUFFER_SIZE);

  // Notifications are retained even if the previous stop is still returning.
  xTaskNotifyGive(RecordHandle);
  Trace::Log("RECORD", "Monitoring started");
}

void StopMonitoring() {
  StopRecording();
  monitoringOnly = false;
  Trace::Log("RECORD", "Monitoring stopped");
}

bool StartRecording(const char *filename, uint8_t threshold,
                    uint32_t milliseconds) {
  if (RecordFile) {
    Trace::Error("RECORD: stale file handle detected before start, closing");
    RecordFile.reset();
  }
  recordingSessionActive = false;
  cancelRequested = false;

  if (milliseconds != 0) {
    recordDuration_ = pdMS_TO_TICKS(milliseconds);
  } else {
    recordDuration_ = MAX_INT32;
  }

  if (filename == nullptr || filename[0] == '\0') {
    Trace::Error("RECORD: invalid recording filename");
    recordingFilename_.clear();
    return false;
  }
  FileSystemPath::PathString requestedPath(filename);
  FileSystemPath::PathString recordingPath;
  if (!resolveRecordingPath(requestedPath, recordingPath)) {
    Trace::Error("RECORD: invalid recording filename");
    recordingFilename_.clear();
    return false;
  }
  recordingFilename_ = recordingPath;

  // The record path takes SAI block B and the codec for itself. Acquire only
  // after validation so rejected requests leave live line-in untouched.
  if (!AdvLineInCapture::GetInstance().setRecordSessionActive(true)) {
    return false;
  }

  recordChannelCount = (source_ == Mic) ? 1 : 2;

  // Activate record mode.
  monitoringOnly = false;
  recordingSessionActive = true;
  buffersToSkip = 2; // drop monitoring buffers from before we start recording
  first_pass = true;
  recordingFinishedSemaphore = xSemaphoreCreateBinaryStatic(&xSemaphoreBuffer);

  // Reset sample counter
  totalSamplesWritten = 0;
  totalRecordBytes = 0;
  recordingWriteFailed = false;
  wavLimitReached = false;
  lastRecordingSavedAudio = false;
  savingInProgress = false;
  savingProgressPercent = 0;

  // Signal task to start recording
  recordingActive = true;
  start = xTaskGetTickCount();
  captureSessionActive = true;
  if (source_ != AllOff) {
    ApplyInputSource(source_);
  }

  // Clear / init buffers
  memset(recordBuffer, 0, RECORD_BUFFER_SIZE * sizeof(uint16_t));

  // Start first DMA transfer
  auto status = HAL_SAI_Receive_DMA(&hsai_BlockB1, (uint8_t *)recordBuffer,
                                    RECORD_BUFFER_SIZE);
  if (status != HAL_OK) {
    Trace::Error("SAI receive failed");
  }
  xTaskNotifyGive(RecordHandle);
  return true;
}

void StopRecording() {
  // Idempotent: if neither active recording nor save finalization is running,
  // there is nothing to wait for.
  if (!captureSessionActive) {
    return;
  }

  if (recordingActive) {
    RequestStopRecording();
  }

  // Block for a bounded amount of time while recording data is flushed to SD.
  if (!WaitForRecordingStop(kStopRecordingTimeoutMs)) {
    Trace::Error("RECORD: stop timed out after %lu ms",
                 kStopRecordingTimeoutMs);
  }
}

void CancelRecording() {
  // Flag first so the record task throws the captured audio away instead of
  // writing it out, and closes and deletes the file if a write already started.
  cancelRequested = true;
  RequestStopRecording();
}

void RequestStopRecording() {
  if (!recordingActive) {
    return;
  }

  recordingActive = false;

  // Notify the Record task to wake it up
  if (RecordHandle != NULL) {
    xTaskNotifyGive(RecordHandle);
  }
}

bool WaitForRecordingStop(uint32_t timeoutMs) {
  if (recordingFinishedSemaphore == NULL) {
    return true;
  }

  if (timeoutMs == MAX_INT32) {
    return xSemaphoreTake(recordingFinishedSemaphore, portMAX_DELAY) == pdTRUE;
  }

  return xSemaphoreTake(recordingFinishedSemaphore, pdMS_TO_TICKS(timeoutMs)) ==
         pdTRUE;
}

void Record(void *) {
  uint32_t lastLoggedTime = xTaskGetTickCount();
  for (;;) {
    // Only the session owner may stop DMA or touch the codec. Stale stop
    // notifications must not run cleanup again after live capture resumes.
    if (!captureSessionActive) {
      ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
      continue;
    }

    if (!monitoringOnly && (xTaskGetTickCount() - start > recordDuration_)) {
      RequestStopRecording();
    }

    if (!recordingActive) {
      HAL_SAI_DMAStop(&hsai_BlockB1);

      Player::GetInstance()->StopRecordStreaming();
      tlv320_disable_linein();
      tlv320_disable_mic();

      bool writeFailed = false;
      if (recordingSessionActive) {
        writeFailed = recordingWriteFailed;
        if (cancelRequested) {
          // Cancelled recordings are discarded even after their chunks reached
          // the open WAV file.
          const bool fileCreated = static_cast<bool>(RecordFile);
          RecordFile.reset();
          if (fileCreated) {
            DeleteRecordingFile(recordingFilename_.c_str());
          }
          savingInProgress = false;
          lastRecordingSavedAudio = false;
          totalSamplesWritten = 0;
        } else if (totalRecordBytes > 0 && RecordFile) {
          savingInProgress = true;
          const bool saved = !recordingWriteFailed && FinalizeRecordingWav();
          if (recordingWriteFailed) {
            const bool fileCreated = static_cast<bool>(RecordFile);
            RecordFile.reset();
            if (fileCreated) {
              DeleteRecordingFile(recordingFilename_.c_str());
            }
          }
          lastRecordingSavedAudio = saved;
          writeFailed = !saved;
          if (saved) {
            savingProgressPercent = 100;
          }
          savingInProgress = false;
        } else if (RecordFile) {
          RecordFile.reset();
          DeleteRecordingFile(recordingFilename_.c_str());
        } else {
          // No captured audio: treat this as cancelled (no file created).
          lastRecordingSavedAudio = false;
          totalSamplesWritten = 0;
        }

        recordingSessionActive = false;

        Trace::Log("RECORD", "STOP Recording: dur:%d samples:%d status:%s",
                   (xTaskGetTickCount() - start), totalSamplesWritten,
                   cancelRequested ? "CANCELLED"
                   : writeFailed   ? "FAILED"
                                   : "OK");
      }

      // Complete codec cleanup before live capture can enable line-in again.
      AdvLineInCapture::GetInstance().setRecordSessionActive(false);
      captureSessionActive = false;

      if (recordingFinishedSemaphore != NULL) {
        xSemaphoreGive(recordingFinishedSemaphore);
      }

      continue;
    }

    // Interrupt return
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    // A stop request also wakes this task. In that case, skip buffer processing
    // and let the next loop iteration run the stop/finalize path immediately.
    if (!recordingActive) {
      continue;
    }
    // DMA transmit finished, dump to file
    // Tracking which half is ready
    uint32_t offset = 0;
    if (!isHalfBuffer) {
      offset = RECORD_BUFFER_SIZE / 2;
    }

    const uint32_t halfSamples = RECORD_BUFFER_SIZE / 2; // uint16_t entries
    if (!monitoringOnly) {
      // When we monitor we are continously recording, so there is data before
      // we start recording. We skip a couple of buffers to actually record from
      // after the moment we press the recording button
      if (buffersToSkip > 0) {
        buffersToSkip = buffersToSkip - 1;
        continue;
      }
      if (!RecordFile && !OpenRecordingWav()) {
        recordingWriteFailed = true;
        recordingActive = false;
      } else {
        if (recordChannelCount == 1) {
          // Mic source is recorded as mono WAV and always uses the even lane
          // on ADV interleaved input.
          const uint32_t halfFrames = halfSamples / 2;
          for (uint32_t i = 0; i < halfFrames; ++i) {
            recordScratch[i] =
                recordBuffer[offset + i * 2 + kMicInputLaneIndex];
          }
          if (!AppendRecordingSamples(recordScratch, halfFrames)) {
            recordingWriteFailed = true;
            recordingActive = false;
          } else if (wavLimitReached) {
            recordingActive = false;
          }
        } else {
          SwapChannelsToBuffer(recordBuffer + offset, recordScratch,
                               halfSamples);
          if (!AppendRecordingSamples(recordScratch, halfSamples)) {
            recordingWriteFailed = true;
            recordingActive = false;
          } else if (wavLimitReached) {
            recordingActive = false;
          }
        }

        auto now = xTaskGetTickCount();
        if ((now - lastLoggedTime) > 1000) { // log every sec
          Trace::Debug("RECORDING [%i]s [%d]",
                       (xTaskGetTickCount() - start) / 1000,
                       totalSamplesWritten);
          lastLoggedTime = now;
        }
      }
    }
    // start playing
    if (first_pass) {
      first_pass = false;
      Player::GetInstance()->StartRecordStreaming(recordBuffer,
                                                  RECORD_BUFFER_SIZE, true);
    }
  }
}

void RecordRxHalfCplt() {
  BaseType_t xHigherPriorityTaskWoken = pdFALSE;
  isHalfBuffer = true;
  if (writeInProgress) {
    Trace::Error("RECORD - write underrun!");
  }
  vTaskNotifyGiveFromISR(RecordHandle, &xHigherPriorityTaskWoken);
  portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}

void RecordRxCplt() {
  BaseType_t xHigherPriorityTaskWoken = pdFALSE;
  isHalfBuffer = false;
  if (writeInProgress) {
    Trace::Error("RECORD - write underrun!");
  }
  vTaskNotifyGiveFromISR(RecordHandle, &xHigherPriorityTaskWoken);
  portYIELD_FROM_ISR(xHigherPriorityTaskWoken);
}
