/*
 * SPDX-License-Identifier: GPL-3.0-only
 */

#ifndef PICOTRACKER_SD_SAMPLER_INSTRUMENT_H
#define PICOTRACKER_SD_SAMPLER_INSTRUMENT_H

#include "SampleInstrument.h"
#include "StreamSamplePages.h"

class SDSamplerInstrument final : public SampleInstrument, private SoundSource {
public:
  SDSamplerInstrument();
  ~SDSamplerInstrument() override;
  InstrumentType GetType() override { return IT_SD_SAMPLER; }
  bool IsEmpty() override { return fileName_.empty(); }
  bool Init() override { return SampleInstrument::IsInitialized(); }
  bool Start(int channel, unsigned char note,
             InstrumentStartMode mode) override;
  void Stop(int channel) override;
  void ProcessCommand(int channel, TrackerCommand command,
                      ushort value) override;
  void Purge() override;
  void CloneFrom(I_Instrument &source) override;
  void SaveContent(tinyxml2::XMLPrinter *printer) override;
  void RestoreContent(PersistencyDocument *doc) override;
  void SetAssetReference(const char *name);
  bool ResolveAsset(const char *projectName);
  bool ImportAsset(const char *projectName, const char *sourcePath,
                   bool canonical = false);
  const char *GetAssetPath() const { return path_.c_str(); }
  uint32_t GetFrameCount() const { return asset_.frameCount; }
  void WarmBounds();
  void DetachAsset();
  bool ReadPreviewBucket(uint32_t bucket, uint32_t bucketCount,
                         int16_t &minimum, int16_t &maximum) const;
  etl::string<MAX_INSTRUMENT_FILENAME_LENGTH> GetSampleFileName() override;

private:
  PcmSpan GetStreamSpan(int32_t channel, uint32_t frame,
                        uint32_t protectedFrame, bool reverse) override;
  void ReleaseAsset();
  bool Prepare(const char *path);
  int GetSize(int) override { return static_cast<int32_t>(asset_.frameCount); }
  int GetSampleRate(int) override {
    return static_cast<int32_t>(asset_.sampleRate);
  }
  int GetChannelCount(int) override { return asset_.channels; }
  void *GetSampleBuffer(int) override { return nullptr; }
  bool IsMulti() override { return false; }
  int GetRootNote(int) override { return 60; }
  float GetLengthInSec() override {
    return asset_.sampleRate ? float(asset_.frameCount) / asset_.sampleRate : 0;
  }

  etl::string<MAX_INSTRUMENT_FILENAME_LENGTH> fileName_;
  etl::string<sizeof(PROJECTS_DIR "/" PROJECT_STREAM_SAMPLES_DIR "/") +
              MAX_PROJECT_NAME_LENGTH + MAX_INSTRUMENT_FILENAME_LENGTH>
      path_;
  StreamWavDescriptor asset_;
  PlaybackBounds lastPlayableBounds_;
  bool hasPlayableBounds_ = false;
  bool leased_ = false;
};

#endif
