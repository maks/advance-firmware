/*
 * SPDX-License-Identifier: BSD-3-Clause
 */

#include "Application/Instruments/DecentSamplerPreset.h"
#include "Application/Instruments/WavFile.h"
#include "Application/Instruments/WavHeader.h"
#include "Externals/TinyXML2/tinyxml2.h"
#include "System/FileSystem/FakeFileSystem.h"
#include "TestStreamingSamplePool.h"
#include "doctest/doctest.h"
#include <string>

namespace {
class FileSystemScope {
public:
  explicit FileSystemScope(FileSystem *fileSystem)
      : previous_(FileSystem::GetInstance()) {
    FileSystem::Install(fileSystem);
  }
  ~FileSystemScope() { FileSystem::Install(previous_); }

private:
  FileSystem *previous_;
};

void addPcm16Wav(FakeFileSystem &fileSystem, const char *path) {
  fileSystem.AddFile(path);
  auto file = fileSystem.Open(path, "w");
  REQUIRE(file);
  REQUIRE(WavHeaderWriter::WriteHeader(file.get(), 44100, 1, 16));
  const int16_t samples[] = {0, 4096, -4096, 0};
  REQUIRE(file->Write(samples, sizeof(int16_t), 4) == sizeof(samples));
  REQUIRE(WavHeaderWriter::UpdateFileSize(file.get(), 4, 1, 2));
}
} // namespace

TEST_CASE("DecentSampler imports one supported key and velocity zone") {
  FakeFileSystem fileSystem;
  FileSystemScope fileSystemScope(&fileSystem);
  fileSystem.AddDirectory("/instruments");
  fileSystem.AddDirectory("/instruments/Samples");
  addPcm16Wav(fileSystem, "/instruments/Samples/C4.wav");
  fileSystem.AddFile(
      "/instruments/Guitar.dspreset",
      "<DecentSampler><groups><group><sample path=\"Samples/C4.wav\" "
      "rootNote=\"C4\" loNote=\"48\" hiNote=\"72\" loVel=\"1\" "
      "hiVel=\"127\"/></group></groups></DecentSampler>");

  DecentSamplerPreset preset;
  const auto result =
      LoadDecentSamplerPreset("/instruments/Guitar.dspreset", preset);
  REQUIRE(result);
  REQUIRE(preset.zoneCount_ == 1);
  CHECK(preset.zones_[0].rootNote_ == 60);
  CHECK(preset.zones_[0].lowNote_ == 48);
  CHECK(preset.zones_[0].highNote_ == 72);
  CHECK(preset.zones_[0].lowVelocity_ == 1);
  CHECK(preset.zones_[0].highVelocity_ == 127);
  CHECK(std::strcmp(preset.zones_[0].path_, "/instruments/Samples/C4.wav") ==
        0);
}

TEST_CASE("DecentSampler keeps preset order for overlapping mapping zones") {
  FakeFileSystem fileSystem;
  FileSystemScope fileSystemScope(&fileSystem);
  fileSystem.AddDirectory("/instruments");
  addPcm16Wav(fileSystem, "/instruments/C4.wav");
  fileSystem.AddFile("/instruments/Overlap.dspreset",
                     "<DecentSampler><groups><group>"
                     "<sample path=\"C4.wav\" rootNote=\"C4\" loNote=\"60\" "
                     "hiNote=\"60\" loVel=\"1\" hiVel=\"127\"/>"
                     "<sample path=\"C4.wav\" rootNote=\"C4\" loNote=\"60\" "
                     "hiNote=\"60\" loVel=\"64\" hiVel=\"127\"/>"
                     "</group></groups></DecentSampler>");

  DecentSamplerPreset preset;
  const auto result =
      LoadDecentSamplerPreset("/instruments/Overlap.dspreset", preset);
  REQUIRE(result);
  REQUIRE(preset.zoneCount_ == 2);
  CHECK(preset.zones_[0].lowVelocity_ == 1);
  CHECK(preset.zones_[1].lowVelocity_ == 64);
}

TEST_CASE("DecentSampler imports samples with unsupported playback features") {
  FakeFileSystem fileSystem;
  FileSystemScope fileSystemScope(&fileSystem);
  fileSystem.AddDirectory("/instruments");
  addPcm16Wav(fileSystem, "/instruments/C4.wav");
  fileSystem.AddFile(
      "/instruments/Features.dspreset",
      "<DecentSampler><groups><group loopEnabled=\"true\" "
      "seqMode=\"random\"><sample path=\"C4.wav\" rootNote=\"60\" "
      "trigger=\"release\" sampleMode=\"loop\" loopCrossfade=\"10\" "
      "releaseTrigger=\"true\"/></group></groups></DecentSampler>");

  DecentSamplerPreset preset;
  REQUIRE(LoadDecentSamplerPreset("/instruments/Features.dspreset", preset));
  REQUIRE(preset.zoneCount_ == 1);
  CHECK(preset.zones_[0].rootNote_ == 60);
  CHECK(std::strcmp(preset.zones_[0].path_, "/instruments/C4.wav") == 0);
}

TEST_CASE("DecentSampler rejects malformed XML before opening its samples") {
  FakeFileSystem fileSystem;
  FileSystemScope fileSystemScope(&fileSystem);
  fileSystem.AddDirectory("/instruments");
  fileSystem.AddFile("/instruments/Broken.dspreset",
                     "<DecentSampler><groups></other></DecentSampler>");

  DecentSamplerPreset preset;
  const auto result =
      LoadDecentSamplerPreset("/instruments/Broken.dspreset", preset);
  CHECK_FALSE(result);
  CHECK(result.error_ == DecentSamplerPresetError::MalformedXml);
}

namespace {
void addAiff(FakeFileSystem &fs, const char *path, bool truncated = false) {
  // Stereo 24-bit, two frames at 44100 Hz. Includes an odd-length chunk
  // and a nonzero SSND offset to exercise chunk traversal.
  const uint8_t bytes[] = {
      'F',  'O',  'R',  'M',  0,    0,    0, 74,   'A', 'I', 'F',  'F',
      'J',  'U',  'N',  'K',  0,    0,    0, 1,    7,   0,   'C',  'O',
      'M',  'M',  0,    0,    0,    18,   0, 2,    0,   0,   0,    2,
      0,    24,   0x40, 0x0e, 0xac, 0x44, 0, 0,    0,   0,   0,    0,
      'S',  'S',  'N',  'D',  0,    0,    0, 26,   0,   0,   0,    6,
      0,    0,    0,    0,    0,    0,    0, 0,    0,   0,   0x7f, 0xff,
      0xff, 0x80, 0,    0,    0x40, 0,    0, 0xc0, 0,   0};
  fs.AddFile(path);
  auto file = fs.Open(path, "w");
  REQUIRE(file);
  const uint32_t size = sizeof(bytes) - (truncated ? 1 : 0);
  REQUIRE(file->Write(bytes, 1, size) == size);
}
} // namespace

TEST_CASE("DecentSampler accepts stereo 24-bit AIFF and decodes PCM") {
  FakeFileSystem fs;
  FileSystemScope scope(&fs);
  fs.AddDirectory("/instruments");
  addAiff(fs, "/instruments/piano.aif");
  fs.AddFile("/instruments/Piano.dspreset",
             "<DecentSampler><groups><group><sample path=\"piano.aif\" "
             "rootNote=\"60\"/></group></groups></DecentSampler>");
  DecentSamplerPreset preset;
  REQUIRE(LoadDecentSamplerPreset("/instruments/Piano.dspreset", preset));
  REQUIRE(preset.zoneCount_ == 1);
  CHECK(preset.zones_[0].sampleRate_ == 44100);
  CHECK(preset.zones_[0].channelCount_ == 2);
  CHECK(preset.zones_[0].frameCount_ == 2);
  WavFile file;
  REQUIRE(file.Open("/instruments/piano.aif"));
  float samples[4]{};
  uint32_t count = 0;
  REQUIRE(file.ReadFloat(samples, 4, &count));
  REQUIRE(count == 4);
  CHECK(samples[0] == doctest::Approx(8388607.0 / 8388608.0));
  CHECK(samples[1] == -1.0f);
  CHECK(samples[2] == 0.5f);
  CHECK(samples[3] == -0.5f);
  REQUIRE(file.Rewind());
  int16_t pcm[6]{};
  REQUIRE(file.Read(pcm, sizeof(pcm), &count));
  CHECK(count == 8);
  CHECK(pcm[0] == 32767);
  CHECK(pcm[1] == -32768);
  CHECK(pcm[2] == 16384);
  CHECK(pcm[3] == -16384);
  REQUIRE(file.GetBuffer(1, 1));
  const auto *buffer = static_cast<const int16_t *>(file.GetSampleBuffer(-1));
  CHECK(buffer[0] == 16384);
  CHECK(buffer[1] == -16384);
  TestStreamingSamplePool pool;
  SampleConversionErrorCode error{};
  REQUIRE(pool.ConvertSampleFile("/instruments/piano.aif",
                                 "/instruments/converted.wav", error));
  WavFile converted;
  REQUIRE(converted.Open("/instruments/converted.wav"));
  CHECK(converted.GetSize(-1) == 2);
  CHECK(converted.GetChannelCount(-1) == 2);
  REQUIRE(converted.GetBuffer(0, 2));
  const auto *convertedPcm =
      static_cast<const int16_t *>(converted.GetSampleBuffer(-1));
  CHECK(convertedPcm[0] == 32767);
  CHECK(convertedPcm[1] == -32768);
  CHECK(convertedPcm[2] == 16384);
  CHECK(convertedPcm[3] == -16384);
}

TEST_CASE("AIFF rejects truncated sample data") {
  FakeFileSystem fs;
  FileSystemScope scope(&fs);
  fs.AddDirectory("/instruments");
  addAiff(fs, "/instruments/truncated.aif", true);
  WavFile file;
  CHECK_FALSE(file.Open("/instruments/truncated.aif"));
}

TEST_CASE("DecentSampler accepts end equal to sample frameCount and rejects "
          "beyond frameCount") {
  FakeFileSystem fs;
  FileSystemScope scope(&fs);
  fs.AddDirectory("/instruments");
  addPcm16Wav(fs, "/instruments/C4.wav"); // 4 frames

  fs.AddFile("/instruments/ExactEnd.dspreset",
             "<DecentSampler><groups><group><sample path=\"C4.wav\" "
             "rootNote=\"60\" start=\"1\" end=\"4\"/></group></groups>"
             "</DecentSampler>");
  DecentSamplerPreset preset;
  REQUIRE(LoadDecentSamplerPreset("/instruments/ExactEnd.dspreset", preset));
  REQUIRE(preset.zoneCount_ == 1);
  CHECK(preset.zones_[0].startFrame_ == 1);
  CHECK(preset.zones_[0].endFrame_ == 4);

  fs.AddFile("/instruments/PastEnd.dspreset",
             "<DecentSampler><groups><group><sample path=\"C4.wav\" "
             "rootNote=\"60\" end=\"5\"/></group></groups></DecentSampler>");
  const auto pastEnd =
      LoadDecentSamplerPreset("/instruments/PastEnd.dspreset", preset);
  CHECK_FALSE(pastEnd);
  CHECK(pastEnd.error_ == DecentSamplerPresetError::InvalidMapping);
}

TEST_CASE("tinyxml2 XMLPrinter formats 64-bit integer attributes cleanly") {
  FakeFileSystem fs;
  FileSystemScope scope(&fs);
  fs.AddFile("/out.xml");
  {
    auto file = fs.Open("/out.xml", "w");
    REQUIRE(file);
    tinyxml2::XMLPrinter printer(file.get(), true);
    printer.OpenElement("sample");
    printer.PushAttribute("u0", uint64_t{0});
    printer.PushAttribute("u64", uint64_t{143408});
    printer.PushAttribute("ubig", uint64_t{5000000000ULL});
    printer.PushAttribute("i64neg", int64_t{-42});
    printer.CloseElement();
  }
  auto readBack = fs.Open("/out.xml", "r");
  REQUIRE(readBack);
  std::string xml;
  for (int c = readBack->GetC(); c != EOF; c = readBack->GetC()) {
    xml.push_back(static_cast<char>(c));
  }
  CHECK(xml == "<sample u0=\"0\" u64=\"143408\" ubig=\"5000000000\" "
               "i64neg=\"-42\"/>\n");
}

TEST_CASE("DecentSampler sets nativePcm16_ only for 44.1 kHz 16-bit PCM WAV") {
  FakeFileSystem fs;
  FileSystemScope scope(&fs);
  fs.AddDirectory("/instruments");

  // 44.1 kHz 16-bit PCM WAV (native)
  addPcm16Wav(fs, "/instruments/native.wav");

  // 48 kHz 16-bit PCM WAV (needs resample)
  fs.AddFile("/instruments/rate48k.wav");
  {
    auto file = fs.Open("/instruments/rate48k.wav", "w");
    REQUIRE(file);
    REQUIRE(WavHeaderWriter::WriteHeader(file.get(), 48000, 1, 16));
    const int16_t samples[] = {0, 4096, -4096, 0};
    REQUIRE(file->Write(samples, sizeof(int16_t), 4) == sizeof(samples));
    REQUIRE(WavHeaderWriter::UpdateFileSize(file.get(), 4, 1, 2));
  }

  // 44.1 kHz 24-bit PCM WAV (needs bit-depth conversion)
  fs.AddFile("/instruments/depth24.wav");
  {
    auto file = fs.Open("/instruments/depth24.wav", "w");
    REQUIRE(file);
    REQUIRE(WavHeaderWriter::WriteHeader(file.get(), 44100, 1, 24));
    const uint8_t bytes[12] = {0, 0, 0, 0, 0, 0x10, 0, 0, 0xF0, 0, 0, 0};
    REQUIRE(file->Write(bytes, 1, sizeof(bytes)) == sizeof(bytes));
    REQUIRE(WavHeaderWriter::UpdateFileSize(file.get(), 4, 1, 3));
  }

  // 44.1 kHz AIFF (container conversion required)
  addAiff(fs, "/instruments/aiff44k.aif");

  fs.AddFile("/instruments/Formats.dspreset",
             "<DecentSampler><groups><group>"
             "<sample path=\"native.wav\" rootNote=\"60\" loNote=\"60\" "
             "hiNote=\"60\"/>"
             "<sample path=\"rate48k.wav\" rootNote=\"61\" loNote=\"61\" "
             "hiNote=\"61\"/>"
             "<sample path=\"depth24.wav\" rootNote=\"62\" loNote=\"62\" "
             "hiNote=\"62\"/>"
             "<sample path=\"aiff44k.aif\" rootNote=\"63\" loNote=\"63\" "
             "hiNote=\"63\"/>"
             "</group></groups></DecentSampler>");

  DecentSamplerPreset preset;
  REQUIRE(LoadDecentSamplerPreset("/instruments/Formats.dspreset", preset));
  REQUIRE(preset.zoneCount_ == 4);
  CHECK(preset.zones_[0].nativePcm16_);
  CHECK_FALSE(preset.zones_[1].nativePcm16_);
  CHECK_FALSE(preset.zones_[2].nativePcm16_);
  CHECK_FALSE(preset.zones_[3].nativePcm16_);
}

TEST_CASE("SamplePool::ConvertSampleFile cancels cleanly and removes partial "
          "output") {
  FakeFileSystem fs;
  FileSystemScope scope(&fs);
  fs.AddDirectory("/instruments");
  addPcm16Wav(fs, "/instruments/src44.wav");

  fs.AddFile("/instruments/src48.wav");
  {
    auto file = fs.Open("/instruments/src48.wav", "w");
    REQUIRE(file);
    REQUIRE(WavHeaderWriter::WriteHeader(file.get(), 48000, 1, 16));
    std::vector<int16_t> pcm(48000, 1000);
    REQUIRE(file->Write(pcm.data(), sizeof(int16_t), pcm.size()) ==
            static_cast<int32_t>(pcm.size() * sizeof(int16_t)));
    REQUIRE(WavHeaderWriter::UpdateFileSize(file.get(), 48000, 1, 2));
  }

  TestStreamingSamplePool pool;
  SampleConversionErrorCode error = SampleConversionErrorCode::None;

  // Immediate cancel on non-resampled WAV
  auto alwaysCancel = [](void *) { return true; };
  CHECK_FALSE(pool.ConvertSampleFile("/instruments/src44.wav",
                                     "/instruments/out44.wav", error,
                                     alwaysCancel, nullptr));
  CHECK(error == SampleConversionErrorCode::Cancelled);
  CHECK_FALSE(fs.exists("/instruments/out44.wav"));

  // Mid-conversion cancel on resampled WAV
  int checks = 0;
  auto cancelAfterFirstCheck = [](void *ctx) {
    int *count = static_cast<int *>(ctx);
    return ++(*count) >= 2;
  };
  CHECK_FALSE(pool.ConvertSampleFile("/instruments/src48.wav",
                                     "/instruments/out48.wav", error,
                                     cancelAfterFirstCheck, &checks));
  CHECK(error == SampleConversionErrorCode::Cancelled);
  CHECK_FALSE(fs.exists("/instruments/out48.wav"));
}
