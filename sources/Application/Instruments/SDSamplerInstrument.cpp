/*
 * SPDX-License-Identifier: GPL-3.0-only
 */

#include "SDSamplerInstrument.h"
#include "Application/Persistency/PersistencyDocument.h"
#include "SamplePool.h"
#include "System/FileSystem/FileSystem.h"
#include "System/FileSystem/PathUtils.h"
#include "System/Profiler/StreamingPerf.h"
#include <cstring>
#include <new>
#if defined(ADV)
#include "Application/Mixer/MixerService.h"
#endif

namespace {
constexpr uint32_t ChannelBytes =
    StreamSamplePages::PageBytes * StreamSamplePages::PageCount;
struct VoiceCache {
  StreamSamplePages pages;
  SDSamplerInstrument *owner = nullptr;
};
std::array<VoiceCache, SONG_CHANNEL_COUNT> voices;
constexpr size_t WarmPageCount = 64;
constexpr uint32_t RollingBytes = ChannelBytes * SONG_CHANNEL_COUNT;
constexpr uint32_t CacheBytes =
    RollingBytes + WarmPageCount * StreamSamplePages::PageBytes;
struct WarmPage {
  etl::string<PFILENAME_SIZE> path;
  uint32_t begin = 0;
  uint32_t end = 0;
  std::atomic<uint8_t> state{0};
};
using WarmPages = std::array<WarmPage, WarmPageCount>;
WarmPages *warmPages = nullptr;
static_assert(CacheBytes + sizeof(WarmPages) < 4u * 1024u * 1024u);
std::atomic<uint16_t> warmPending{0};
size_t warmWrite = 0;

int16_t *warmData(size_t index, int16_t *storage) {
  return storage + (RollingBytes + index * StreamSamplePages::PageBytes) /
                       sizeof(int16_t);
}

const WarmPage *findWarmPage(const char *path, uint32_t frame) {
  for (const auto &page : *warmPages) {
    if (page.state.load(std::memory_order_acquire) == 2 &&
        frame >= page.begin && frame < page.end && page.path == path) {
      return &page;
    }
  }
  return nullptr;
}

void warmFrame(const char *path, const StreamWavDescriptor &asset,
               uint32_t frame, int16_t *storage) {
  if (frame >= asset.frameCount || findWarmPage(path, frame)) {
    return;
  }
  const uint32_t pageFrames =
      StreamSamplePages::PageBytes / (asset.channels * sizeof(int16_t));
  const uint32_t begin = frame / pageFrames * pageFrames;
  const uint32_t count = std::min(pageFrames, asset.frameCount - begin);
  uint32_t offset = 0;
  uint32_t bytes = 0;
  if (!asset.GetReadRange(begin, count, offset, bytes)) {
    return;
  }
  const size_t index = warmWrite;
  warmWrite = (warmWrite + 1) % warmPages->size();
  auto &page = (*warmPages)[index];
#if defined(ADV)
  // The audio task may hold a span into this page for its current block.
  auto *mixer = MixerService::GetInstance();
  mixer->Lock();
#endif
  page.state.store(0, std::memory_order_relaxed);
  page.path = path;
  page.begin = begin;
  page.end = begin + count;
#if defined(ADV)
  mixer->Unlock();
#endif
  if (SampleStreamService::Read(path, offset, warmData(index, storage), bytes,
                                page.state, warmPending)) {
    SampleStreamService::Wait(warmPending);
  }
}

int16_t *storage = nullptr;
uint32_t leases = 0;
} // namespace

SDSamplerInstrument::SDSamplerInstrument() {
  auto *variables = Variables();
  for (auto it = variables->begin(); it != variables->end();) {
    const FourCC id = (*it)->GetID();
    if (id == FourCC::SampleInstrumentSample ||
        id == FourCC::SampleInstrumentDownsample) {
      it = variables->erase(it);
    } else {
      ++it;
    }
  }
}

SDSamplerInstrument::~SDSamplerInstrument() { ReleaseAsset(); }

void SDSamplerInstrument::ReleaseAsset() {
  SetSoundSource(nullptr);
  hasPlayableBounds_ = false;
  if (!leased_) {
    return;
  }
  for (int32_t channel = 0; channel < SONG_CHANNEL_COUNT; ++channel) {
    if (voices[channel].owner == this) {
      Stop(channel);
      voices[channel].pages.Drain();
    }
  }
  if (!path_.empty()) {
    std::atomic<uint16_t> pending{0};
    SampleStreamService::Release(pending, path_.c_str());
  }
  leased_ = false;
  if (--leases == 0) {
    SampleStreamService::Wait(warmPending);
    warmPages->~WarmPages();
    warmPages = nullptr;
    warmWrite = 0;
    for (auto &voice : voices) {
      voice.pages.Drain();
      voice.pages.SetStorage(nullptr);
    }
    SamplePool::GetInstance()->ReleaseStreamingStorage(storage);
    storage = nullptr;
  }
}

void SDSamplerInstrument::SetAssetReference(const char *name) {
  if (!name || !*name || std::strlen(name) > fileName_.capacity() ||
      std::strpbrk(name, "/\\:") || !std::strcmp(name, ".") ||
      !std::strcmp(name, "..")) {
    return;
  }
  fileName_ = name;
}

void SDSamplerInstrument::DetachAsset() {
  if (warmPages) {
    for (auto &page : *warmPages) {
      if (page.state.load(std::memory_order_acquire) == 2 &&
          page.path == path_.c_str()) {
        page.state.store(0, std::memory_order_release);
      }
    }
  }
  ReleaseAsset();
  asset_ = {};
  path_.clear();
}

bool SDSamplerInstrument::ResolveAsset(const char *projectName) {
  if (fileName_.empty() || !projectName || !*projectName) {
    return false;
  }
  etl::string<PFILENAME_SIZE> path(PROJECTS_DIR);
  constexpr const char directory[] = "/" PROJECT_STREAM_SAMPLES_DIR "/";
  if (path.size() + 1 + std::strlen(projectName) + sizeof(directory) - 1 +
          fileName_.size() >=
      path.capacity()) {
    return false;
  }
  path += '/';
  path += projectName;
  path += directory;
  path += fileName_.c_str();
  return Prepare(path.c_str());
}

bool SDSamplerInstrument::ImportAsset(const char *projectName,
                                      const char *sourcePath, bool canonical) {
  etl::string<MAX_INSTRUMENT_FILENAME_LENGTH> name;
  FileSystemPath::PathString project, directory, output, temporary;
  if (!SamplePool::GetProjectSampleFilename(sourcePath, name) ||
      !FileSystemPath::JoinPath(PROJECTS_DIR, projectName, project) ||
      !FileSystemPath::JoinPath(project.c_str(), PROJECT_STREAM_SAMPLES_DIR,
                                directory) ||
      !FileSystemPath::JoinPath(directory.c_str(), name.c_str(), output) ||
      output.size() >= path_.capacity()) {
    return false;
  }
  auto *fs = FileSystem::GetInstance();
  if (output == sourcePath) {
    const bool preserve = name == fileName_;
    if (!Prepare(output.c_str())) {
      return false;
    }
    if (!preserve) {
      FindVariable(FourCC::SampleInstrumentStart)->SetInt(0, false);
      FindVariable(FourCC::SampleInstrumentLoopStart)->SetInt(0, false);
      FindVariable(FourCC::SampleInstrumentEnd)
          ->SetInt(static_cast<int32_t>(asset_.frameCount), false);
    }
    fileName_ = name;
    WarmBounds();
    SetChanged();
    NotifyObservers();
    return true;
  }
  if ((!fs->exists(directory.c_str()) &&
       !fs->makeDir(directory.c_str(), true)) ||
      fs->exists(output.c_str()) ||
      !FileSystemPath::JoinPath(directory.c_str(), ".import.tmp", temporary)) {
    return false;
  }
  SampleConversionErrorCode error;
  const bool converted = canonical
                             ? fs->CopyFile(sourcePath, temporary.c_str())
                             : SamplePool::GetInstance()->ConvertSampleFile(
                                   sourcePath, temporary.c_str(), error);
  if (!converted) {
    fs->DeleteFile(temporary.c_str());
    return false;
  }
  auto file = fs->Open(temporary.c_str(), "r");
  const auto descriptor = StreamWavDescriptor::Read(file.get());
  file.reset();
  if (!descriptor || !fs->MoveFile(temporary.c_str(), output.c_str())) {
    fs->DeleteFile(temporary.c_str());
    return false;
  }
  const auto setBound = [this](FourCC id, uint32_t frame) {
    FindVariable(id)->SetInt(static_cast<int32_t>(frame), false);
  };
  const int32_t oldStart =
      FindVariable(FourCC::SampleInstrumentStart)->GetInt();
  const int32_t oldLoop =
      FindVariable(FourCC::SampleInstrumentLoopStart)->GetInt();
  const int32_t oldEnd = FindVariable(FourCC::SampleInstrumentEnd)->GetInt();
  setBound(FourCC::SampleInstrumentStart, 0);
  setBound(FourCC::SampleInstrumentLoopStart, 0);
  setBound(FourCC::SampleInstrumentEnd, descriptor->frameCount);
  if (!Prepare(output.c_str())) {
    setBound(FourCC::SampleInstrumentStart, oldStart);
    setBound(FourCC::SampleInstrumentLoopStart, oldLoop);
    setBound(FourCC::SampleInstrumentEnd, oldEnd);
    fs->DeleteFile(output.c_str());
    return false;
  }
  fileName_ = name;
  SetChanged();
  NotifyObservers();
  return true;
}

bool SDSamplerInstrument::Prepare(const char *path) {
  auto file = FileSystem::GetInstance()->Open(path, "r");
  const auto descriptor = StreamWavDescriptor::Read(file.get());
  constexpr uint32_t MaxMarkerFrame = 0x0fffffffu;
  if (!descriptor || descriptor->frameCount > MaxMarkerFrame) {
    return false;
  }
  file.reset();
#if defined(ADV) || defined(HOST_TEST)
  if (!SampleStreamService::Start()) {
    return false;
  }
  if (!storage) {
    storage = static_cast<int16_t *>(
        SamplePool::GetInstance()->ReserveStreamingStorage(CacheBytes +
                                                           sizeof(WarmPages)));
    if (!storage) {
      return false;
    }
    warmPages = new (storage + CacheBytes / sizeof(int16_t)) WarmPages{};
    for (size_t channel = 0; channel < voices.size(); ++channel) {
      voices[channel].pages.SetStorage(storage + channel * ChannelBytes /
                                                     sizeof(int16_t));
    }
  }
  if (!leased_) {
    ++leases;
    leased_ = true;
  }
  for (int32_t channel = 0; channel < SONG_CHANNEL_COUNT; ++channel) {
    if (voices[channel].owner == this) {
      Stop(channel);
    }
  }
  path_ = path;
  asset_ = *descriptor;
  hasPlayableBounds_ = false;
  SetSoundSource(this);
  WarmBounds();
  return true;
#else
  return false;
#endif
}

void SDSamplerInstrument::WarmBounds() {
  if (!leased_ || !asset_.frameCount) {
    return;
  }
  for (FourCC bound :
       {FourCC::SampleInstrumentStart, FourCC::SampleInstrumentLoopStart,
        FourCC::SampleInstrumentEnd}) {
    const int32_t frame = FindVariable(bound)->GetInt();
    if (frame >= 0 && asset_.frameCount) {
      const uint32_t first =
          std::min(static_cast<uint32_t>(frame), asset_.frameCount - 1);
      warmFrame(path_.c_str(), asset_, first, storage);
      if (first + 1 < asset_.frameCount) {
        warmFrame(path_.c_str(), asset_, first + 1, storage);
      }
    }
  }
}

bool SDSamplerInstrument::Start(int channel, unsigned char note,
                                InstrumentStartMode mode) {
  if (!leased_ || channel < 0 || channel >= SONG_CHANNEL_COUNT) {
    return false;
  }
  auto &voice = voices[channel];
  if (voice.owner != this) {
    voice.pages.Invalidate();
    voice.owner = this;
    if (mode == InstrumentStartMode::TiedNote) {
      mode = InstrumentStartMode::NewNote;
    }
  }
  const PlaybackBounds edited{
      .first = FindVariable(FourCC::SampleInstrumentStart)->GetInt(),
      .loopStart = FindVariable(FourCC::SampleInstrumentLoopStart)->GetInt(),
      .end = FindVariable(FourCC::SampleInstrumentEnd)->GetInt(),
  };
  const int32_t topology =
      FindVariable(FourCC::SampleInstrumentLoopMode)->GetInt();
  if (topology < SILM_ONESHOT || topology > SILM_LOOP_PINGPONG) {
    return false;
  }
  if (mode == InstrumentStartMode::TiedNote && hasPlayableBounds_) {
    return StartWithBounds(channel, note, mode, &lastPlayableBounds_);
  }
  const auto ready = [&](const PlaybackBounds &bounds) {
    if (bounds.first < 0 || bounds.loopStart < 0 || bounds.end < 0 ||
        uint32_t(bounds.first) >= asset_.frameCount ||
        uint32_t(bounds.loopStart) >= asset_.frameCount ||
        uint32_t(bounds.end) > asset_.frameCount) {
      return false;
    }
    const uint32_t entry = static_cast<uint32_t>(bounds.first);
    return GetStreamSpan(channel, entry, entry, bounds.first > bounds.end)
               .data != nullptr;
  };
  if (ready(edited)) {
    lastPlayableBounds_ = edited;
    hasPlayableBounds_ = true;
  } else if (!hasPlayableBounds_ || !ready(lastPlayableBounds_)) {
#if defined(ADV)
    streamingPerf.sdSamplerColdStarts = streamingPerf.sdSamplerColdStarts + 1;
#endif
    return false;
  }
  return StartWithBounds(channel, note, mode, &lastPlayableBounds_);
}

void SDSamplerInstrument::Stop(int channel) {
  if (channel < 0 || channel >= SONG_CHANNEL_COUNT ||
      voices[channel].owner != this) {
    return;
  }
  SampleInstrument::Stop(channel);
  voices[channel].pages.Invalidate();
  voices[channel].owner = nullptr;
}

SampleInstrument::PcmSpan
SDSamplerInstrument::GetStreamSpan(int32_t channel, uint32_t frame,
                                   uint32_t protectedFrame, bool reverse) {
  auto &pages = voices[channel].pages;
  if (const auto *warm = findWarmPage(path_.c_str(), frame)) {
    if (protectedFrame >= warm->begin && protectedFrame < warm->end) {
      const uint32_t next = reverse ? warm->begin - 1 : warm->end;
      if (!findWarmPage(path_.c_str(), next)) {
        pages.Request(path_.c_str(), asset_, next, frame);
      }
    }
    return {.data = warmData(warm - warmPages->data(), storage),
            .begin = warm->begin,
            .end = warm->end};
  }
  const auto span = pages.Find(frame);
  if (!span.data) {
    if (pages.Failed(frame)) {
      for (auto &page : *warmPages) {
        if (page.state.load(std::memory_order_acquire) == 2 &&
            page.path == path_.c_str()) {
          page.state.store(0, std::memory_order_release);
        }
      }
#if defined(ADV)
      streamingPerf.sdSamplerReadFailures =
          streamingPerf.sdSamplerReadFailures + 1;
#endif
    }
    pages.Request(path_.c_str(), asset_, frame, protectedFrame);
    return {};
  }
  const uint32_t next = reverse ? span.begin - 1 : span.end;
  if (protectedFrame >= span.begin && protectedFrame < span.end) {
    pages.Request(path_.c_str(), asset_, next, frame);
  }
  return {.data = span.data, .begin = span.begin, .end = span.end};
}

bool SDSamplerInstrument::ReadPreviewBucket(uint32_t bucket,
                                            uint32_t bucketCount,
                                            int16_t &minimum,
                                            int16_t &maximum) const {
  if (!leased_ || bucket >= bucketCount || asset_.frameCount == 0) {
    return false;
  }
  constexpr uint32_t PreviewFrames = 64;
  const uint32_t begin = uint64_t{bucket} * asset_.frameCount / bucketCount;
  const uint32_t end = uint64_t{bucket + 1} * asset_.frameCount / bucketCount;
  const uint32_t count = std::clamp(end - begin, uint32_t{1}, PreviewFrames);
  const uint32_t first = begin + (std::max(end - begin, count) - count) / 2;
  uint32_t offset = 0;
  uint32_t bytes = 0;
  if (!asset_.GetReadRange(first, count, offset, bytes)) {
    return false;
  }
  auto file = FileSystem::GetInstance()->Open(path_.c_str(), "r");
  std::array<int16_t, PreviewFrames * 2> samples;
  if (!file || !file->Seek64(offset, SEEK_SET) ||
      file->Read(samples.data(), bytes) != static_cast<int32_t>(bytes)) {
    return false;
  }
  const auto bounds = std::minmax_element(
      samples.begin(), samples.begin() + count * asset_.channels);
  minimum = *bounds.first;
  maximum = *bounds.second;
  return true;
}

void SDSamplerInstrument::ProcessCommand(int channel, TrackerCommand command,
                                         ushort value) {
  if (command != TrackerCommand::InstrumentCommandPlayOfset &&
      command != TrackerCommand::InstrumentCommandLoopOfset) {
    SampleInstrument::ProcessCommand(channel, command, value);
  }
}

void SDSamplerInstrument::Purge() {
  ReleaseAsset();
  fileName_.clear();
  path_.clear();
  SampleInstrument::Purge();
}

void SDSamplerInstrument::CloneFrom(I_Instrument &source) {
  SampleInstrument::CloneFrom(source);
  auto &other = static_cast<SDSamplerInstrument &>(source);
  fileName_ = other.fileName_;
  if (other.leased_) {
    path_ = other.path_;
    asset_ = other.asset_;
    if (!leased_) {
      ++leases;
      leased_ = true;
    }
    SetSoundSource(this);
  }
}

void SDSamplerInstrument::SaveContent(tinyxml2::XMLPrinter *printer) {
  printer->PushAttribute("STREAM_SAMPLE", fileName_.c_str());
  I_Instrument::SaveContent(printer);
}

void SDSamplerInstrument::RestoreContent(PersistencyDocument *doc) {
  I_Instrument::RestoreContent(doc);
}

etl::string<MAX_INSTRUMENT_FILENAME_LENGTH>
SDSamplerInstrument::GetSampleFileName() {
  return fileName_;
}
