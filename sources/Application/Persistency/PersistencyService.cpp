/*
 * SPDX-License-Identifier: BSD-3-Clause AND GPL-3.0-only
 *
 * Copyright (c) 2018 Discodirt
 * Copyright (c) 2024 xiphonics, inc.
 *
 * This file is part of the picoTracker firmware
 *
 * Inherited BSD-licensed material remains BSD-3-Clause.
 * New original contributions by xiphonics, inc. are GPL-3.0-only.
 * Previously granted BSD permissions are preserved. See LICENSING.md.
 */

#include "PersistencyService.h"
#include "Application/Instruments/MSamplerInstrument.h"
#include "Application/Instruments/SDSamplerInstrument.h"
#include "Application/Views/InstrumentTransferProgress.h"
#include "Foundation/Services/ServiceRegistry.h"

#include "Foundation/Types/Types.h"
#include "Persistent.h"
#include "System/Console/Trace.h"
#include "System/Console/nanoprintf.h"
#include "System/FileSystem/CheckedFile.h"
#include "System/FileSystem/FileSystem.h"
#include "System/FileSystem/PathUtils.h"
#include "System/io/Status.h"
#include <cstring>
#include <limits>
#include <new>
#include <strings.h>

#define PROJECT_STATE_FILE "/.current"
#define MAX_DELETE_DEPTH 3

namespace {

using PersistencyFileEntries =
    etl::vector<FileSystemEntry, MAX_FILE_INDEX_SIZE>;

#if defined(HOST_TEST)
#define PERSISTENCY_FILE_ENTRIES_ATTRIBUTES __attribute__((aligned(32)))
#else
#define PERSISTENCY_FILE_ENTRIES_ATTRIBUTES                                    \
  __attribute__((section(".SDRAM1_NC"))) __attribute__((aligned(32)))
#endif

alignas(
    PersistencyFileEntries) static unsigned char persistencyFileEntriesBuffer
    [sizeof(PersistencyFileEntries)] PERSISTENCY_FILE_ENTRIES_ATTRIBUTES;

PersistencyFileEntries &GetPersistencyFileEntries() {
  static PersistencyFileEntries *entries = nullptr;
  if (entries == nullptr) {
    entries = new (persistencyFileEntriesBuffer) PersistencyFileEntries();
  }
  return *entries;
}

#if defined(HOST_TEST)
#define MSAMPLER_EXPORT_SCRATCH_ATTRIBUTES __attribute__((aligned(32)))
#else
#define MSAMPLER_EXPORT_SCRATCH_ATTRIBUTES                                     \
  __attribute__((section(".RAM_EXT"))) __attribute__((aligned(32)))
#endif

struct MSamplerExportScratch {
  FileSystemPath::PathString sourceDir;
  FileSystemPath::PathString destination;
  FileSystemPath::PathString source;
  FileSystemPath::PathString target;
  etl::string<MAX_INSTRUMENT_FILENAME_LENGTH + 16> presetName;
};

alignas(MSamplerExportScratch) static unsigned char msamplerExportScratchBuffer
    [sizeof(MSamplerExportScratch)] MSAMPLER_EXPORT_SCRATCH_ATTRIBUTES;
#undef MSAMPLER_EXPORT_SCRATCH_ATTRIBUTES

MSamplerExportScratch &GetMSamplerExportScratch() {
  static MSamplerExportScratch *scratch = nullptr;
  if (scratch == nullptr) {
    scratch = new (msamplerExportScratchBuffer) MSamplerExportScratch();
  }
  return *scratch;
}

bool HasWavExtension(const char *fileName) {
  if (fileName == nullptr) {
    return false;
  }
  const char *ext = std::strrchr(fileName, '.');
  return ext != nullptr && strcasecmp(ext, ".wav") == 0;
}

__attribute__((noinline)) PersistencyResult ExportMSamplerInstrument(
    FileSystem *fs, MSamplerInstrument *sampler,
    const etl::string<MAX_INSTRUMENT_NAME_LENGTH> &name,
    etl::vector<FileSystemEntry, MAX_FILE_INDEX_SIZE> &fileEntries,
    bool &createdDestination) {
  createdDestination = false;
  const char *presetPath = sampler->GetPresetPath();
  if (presetPath == nullptr || presetPath[0] == '\0' ||
      !FileSystemPath::IsValidLeafName(name.c_str(),
                                       MAX_INSTRUMENT_NAME_LENGTH)) {
    return PERSIST_ERROR;
  }

  auto &scratch = GetMSamplerExportScratch();
  if (!FileSystemPath::DirName(presetPath, scratch.sourceDir) ||
      !FileSystemPath::JoinPath(INSTRUMENTS_DIR, name.c_str(),
                                scratch.destination)) {
    return PERSIST_ERROR;
  }
  if (fs->exists(scratch.destination.c_str())) {
    return PERSIST_EXISTS;
  }

  // First pass: page through sourceDir to count WAV files and estimate space.
  uint32_t sampleTotal = 0;
  uint64_t requiredBytes = 1024ULL * 1024ULL;
  size_t pageOffset = 0;
  size_t pageTotal = 0;
  do {
    fileEntries.clear();
    if (!fs->ListDirectoryPage(scratch.sourceDir.c_str(), &fileEntries, ".wav",
                               false, false, pageOffset, pageTotal)) {
      return PERSIST_ERROR;
    }
    for (const auto &entry : fileEntries) {
      if (entry.type != PFT_FILE || !HasWavExtension(entry.name.c_str())) {
        continue;
      }
      if (entry.size > std::numeric_limits<uint64_t>::max() - requiredBytes) {
        return PERSIST_ERROR;
      }
      requiredBytes += entry.size;
      ++sampleTotal;
    }
    if (fileEntries.empty()) {
      break;
    }
    pageOffset += fileEntries.size();
  } while (pageOffset < pageTotal);

  uint64_t freeBytes = 0;
  if (fs->GetFreeSpaceBytes(INSTRUMENTS_DIR, freeBytes) &&
      freeBytes < requiredBytes) {
    return PERSIST_ERROR;
  }

  if (!fs->makeDir(scratch.destination.c_str(), false)) {
    return PERSIST_ERROR;
  }
  createdDestination = true;

  scratch.presetName = name.c_str();
  scratch.presetName.append(".dspreset");
  bool ok =
      !scratch.presetName.is_truncated() &&
      FileSystemPath::JoinPath(scratch.destination.c_str(),
                               scratch.presetName.c_str(), scratch.target) &&
      fs->CopyFile(presetPath, scratch.target.c_str());

  // Second pass: copy every WAV file in sourceDir using paged listing so >255
  // zones are copied completely without 1,024 fs->exists() probes.
  uint32_t copied = 0;
  pageOffset = 0;
  pageTotal = 0;
  while (ok) {
    fileEntries.clear();
    if (!fs->ListDirectoryPage(scratch.sourceDir.c_str(), &fileEntries, ".wav",
                               false, false, pageOffset, pageTotal)) {
      ok = false;
      break;
    }
    for (const auto &entry : fileEntries) {
      if (entry.type != PFT_FILE || !HasWavExtension(entry.name.c_str())) {
        continue;
      }
      ok = FileSystemPath::JoinPath(scratch.sourceDir.c_str(),
                                    entry.name.c_str(), scratch.source) &&
           FileSystemPath::JoinPath(scratch.destination.c_str(),
                                    entry.name.c_str(), scratch.target) &&
           fs->CopyFile(scratch.source.c_str(), scratch.target.c_str());
      if (!ok) {
        break;
      }
      InstrumentTransferProgress::Update(++copied, sampleTotal);
    }
    if (!ok || fileEntries.empty()) {
      break;
    }
    pageOffset += fileEntries.size();
    if (pageOffset >= pageTotal) {
      break;
    }
  }

  return ok ? PERSIST_SAVED : PERSIST_ERROR;
}

bool ValidProjectName(const char *projectName) {
  return FileSystemPath::IsValidLeafName(projectName, MAX_PROJECT_NAME_LENGTH);
}

bool EqualsIgnoreCase(const char *lhs, const char *rhs) {
  if (lhs == nullptr || rhs == nullptr) {
    return false;
  }
  while (*lhs != '\0' && *rhs != '\0') {
    unsigned char a = static_cast<unsigned char>(*lhs++);
    unsigned char b = static_cast<unsigned char>(*rhs++);
    if (a >= 'A' && a <= 'Z') {
      a = static_cast<unsigned char>(a - 'A' + 'a');
    }
    if (b >= 'A' && b <= 'Z') {
      b = static_cast<unsigned char>(b - 'A' + 'a');
    }
    if (a != b) {
      return false;
    }
  }
  return *lhs == '\0' && *rhs == '\0';
}

bool ValidateProjectDataFile(const char *projectFilePath) {
  PersistencyDocument doc;
  if (!doc.Load(projectFilePath) || !doc.FirstChild() ||
      std::strcmp(doc.ElemName(), "PICOTRACKER") != 0 || doc.HadError()) {
    return false;
  }
  return true;
}

bool ResolveExplicitProjectDataPath(const char *projectName,
                                    FileSystemPath::PathString &outPath) {
  if (!ValidProjectName(projectName)) {
    return false;
  }

  FileSystemPath::PathString projectDir;
  auto fs = FileSystem::GetInstance();
  if (fs == nullptr ||
      !FileSystemPath::JoinPath(PROJECTS_DIR, projectName, projectDir) ||
      !FileSystemPath::JoinPath(projectDir.c_str(), PROJECT_DATA_FILE,
                                outPath)) {
    return false;
  }

  if (CheckedFile::HasReplacementSidecars(fs, outPath.c_str()) ||
      !fs->exists(outPath.c_str())) {
    return false;
  }

  return true;
}

#undef PERSISTENCY_FILE_ENTRIES_ATTRIBUTES

bool resolveInstrumentPath(const char *name,
                           FileSystemPath::PathString &resolvedPath) {
  if (name == nullptr || name[0] == '\0') {
    return false;
  }

  if (FileSystemPath::IsAbsolutePath(name)) {
    return FileSystemPath::NormalizePath(name, resolvedPath);
  }

  return FileSystemPath::JoinPath(INSTRUMENTS_DIR, name, resolvedPath);
}

bool extractInstrumentLeafName(
    const char *path, etl::string<MAX_INSTRUMENT_FILENAME_LENGTH> &leafName) {
  FileSystemPath::PathString baseName;
  if (!FileSystemPath::BaseName(path, baseName)) {
    leafName.clear();
    return false;
  }

  leafName = baseName.c_str();
  return !leafName.is_truncated() && !leafName.empty();
}

} // namespace

PersistencyService::PersistencyService()
    : Service(FourCC::ServicePersistency),
      fileEntries_(GetPersistencyFileEntries()) {}

PersistencyResult PersistencyService::CreateProject(bool useDefaultTemplate) {
  Trace::Log("APPLICATION", "create new project");

  if (useDefaultTemplate) {
    etl::string<MAX_PROJECT_NAME_LENGTH> templateName;
    if (FindDefaultTemplateProject_(templateName)) {
      if (CloneTemplateToUnnamed_(templateName.c_str())) {
        Trace::Log("PERSISTENCYSERVICE",
                   "Created unnamed project from template '%s'",
                   templateName.c_str());
        return PERSIST_SAVED;
      }
      Trace::Error("PERSISTENCYSERVICE: Failed to clone template '%s', "
                   "falling back to blank project",
                   templateName.c_str());
    }
  }

  if (Exists(UNNAMED_PROJECT_NAME) && !PurgeUnnamedProject()) {
    Trace::Error("PERSISTENCYSERVICE: Could not clear unnamed project");
    return PERSIST_ERROR;
  }

  if (CreateProjectDirs_(UNNAMED_PROJECT_NAME) != PERSIST_SAVED) {
    Trace::Error("PERSISTENCYSERVICE: Could not create unnamed project");
    return PERSIST_ERROR;
  }

  return PersistencyService::GetInstance()->Save(UNNAMED_PROJECT_NAME, "",
                                                 false);
};

bool PersistencyService::PurgeUnnamedProject() {
  return DeleteProject(UNNAMED_PROJECT_NAME);
};

bool PersistencyService::DeleteProject(const char *projectName) {
  if (!ValidProjectName(projectName)) {
    return false;
  }
  auto fs = FileSystem::GetInstance();
  FileSystemPath::PathString projectPath;

  Trace::Debug("PERSISTENCYSERVICE", "Deleting project: %s", projectName);

  if (!FileSystemPath::JoinPath(PROJECTS_DIR, projectName, projectPath)) {
    Trace::Error("PERSISTENCYSERVICE: Could not resolve project path: %s",
                 projectName);
    return false;
  }

  if (!fs->exists(projectPath.c_str())) {
    Trace::Error("PERSISTENCYSERVICE: Project does not exist: %s",
                 projectPath.c_str());
    return false;
  }

  if (!DeleteDirectoryTree_(projectPath.c_str(), 0)) {
    Trace::Error("PERSISTENCYSERVICE: Could not delete project contents");
    return false;
  }

  return true;
}

bool PersistencyService::DeleteDirectoryContents_(const char *directoryPath,
                                                  uint8_t depth) {
  auto fs = FileSystem::GetInstance();
  if (depth > MAX_DELETE_DEPTH) {
    Trace::Error("PERSISTENCYSERVICE: delete depth exceeded");
    return false;
  }

  while (true) {
    fileEntries_.clear();
    if (!fs->ListDirectory(directoryPath, &fileEntries_, "", false, true)) {
      Trace::Error("PERSISTENCYSERVICE: Could not list directory: %s",
                   directoryPath);
      return false;
    }

    if (fileEntries_.empty()) {
      return true;
    }

    // Recursive deletes reuse fileEntries_, so only keep a local copy of the
    // next entry to process and refresh the directory listing afterwards.
    const auto entry = fileEntries_[0];
    FileSystemPath::PathString entryPath;
    if (!FileSystemPath::JoinPath(directoryPath, entry.name.c_str(),
                                  entryPath)) {
      Trace::Error("PERSISTENCYSERVICE: Could not resolve path for %s in %s",
                   entry.name.c_str(), directoryPath);
      return false;
    }

    if (entry.type == PFT_FILE) {
      if (!fs->DeleteFile(entryPath.c_str())) {
        Trace::Error("PERSISTENCYSERVICE: Could not delete file: %s",
                     entryPath.c_str());
        return false;
      }
      continue;
    }

    if (entry.type == PFT_DIR) {
      if (!DeleteDirectoryTree_(entryPath.c_str(), depth + 1)) {
        return false;
      }
      continue;
    }

    Trace::Error("PERSISTENCYSERVICE: Unknown file type for %s",
                 entryPath.c_str());
    return false;
  }
}

bool PersistencyService::DeleteDirectoryTree_(const char *directoryPath,
                                              uint8_t depth) {
  auto fs = FileSystem::GetInstance();

  if (depth > MAX_DELETE_DEPTH) {
    Trace::Error("PERSISTENCYSERVICE: delete depth exceeded");
    return false;
  }

  if (!DeleteDirectoryContents_(directoryPath, depth)) {
    return false;
  }

  if (!fs->DeleteDir(directoryPath)) {
    Trace::Error("PERSISTENCYSERVICE: Could not delete dir: %s", directoryPath);
    return false;
  }

  return true;
}

PersistencyResult
PersistencyService::CreateProjectDirs_(const char *projectName) {
  if (!ValidProjectName(projectName)) {
    return PERSIST_ERROR;
  }
  auto fs = FileSystem::GetInstance();

  // create samples sub dir as well as project dir containing it
  etl::vector<const char *, 3> segments = {PROJECTS_DIR, projectName,
                                           PROJECT_SAMPLES_DIR};
  CreatePath(pathBufferA, segments);
  if (pathBufferA.is_truncated()) {
    return PERSIST_ERROR;
  }

  auto result = fs->makeDir(pathBufferA.c_str(), true);
  Trace::Log("PERSISTENCYSERVICE", "created samples subdir: %s [%b]",
             pathBufferA.c_str(), result);

  return result ? PersistencyResult::PERSIST_SAVED
                : PersistencyResult::PERSIST_ERROR;
}

bool PersistencyService::CopyStreamSamples_(const char *oldProjectPath,
                                            const char *projectName) {
  auto *fs = FileSystem::GetInstance();
  FileSystemPath::PathString newProject, oldStreams, newStreams, source, target;
  if (!FileSystemPath::JoinPath(PROJECTS_DIR, projectName, newProject) ||
      !FileSystemPath::JoinPath(oldProjectPath, PROJECT_STREAM_SAMPLES_DIR,
                                oldStreams) ||
      !FileSystemPath::JoinPath(newProject.c_str(), PROJECT_STREAM_SAMPLES_DIR,
                                newStreams)) {
    return false;
  }
  if (fs->exists(oldStreams.c_str())) {
    fileEntries_.clear();
    if ((!fs->exists(newStreams.c_str()) &&
         !fs->makeDir(newStreams.c_str(), true)) ||
        !fs->ListDirectory(oldStreams.c_str(), &fileEntries_, ".wav", false)) {
      return false;
    }
    for (const auto &entry : fileEntries_) {
      if (entry.type != PFT_FILE) {
        continue;
      }
      if (!FileSystemPath::JoinPath(oldStreams.c_str(), entry.name.c_str(),
                                    source) ||
          !FileSystemPath::JoinPath(newStreams.c_str(), entry.name.c_str(),
                                    target) ||
          !fs->CopyFile(source.c_str(), target.c_str())) {
        return false;
      }
    }
  }
  return true;
}

bool PersistencyService::CopyProjectSamples_(const char *sourceProjectName,
                                             const char *destProjectName,
                                             const char *statusTitle) {
  auto fs = FileSystem::GetInstance();
  FileSystemPath::PathString sourceProjectPath;
  FileSystemPath::PathString sourceSamplesPath;

  if (!FileSystemPath::JoinPath(PROJECTS_DIR, sourceProjectName,
                                sourceProjectPath) ||
      !FileSystemPath::JoinPath(sourceProjectPath.c_str(), PROJECT_SAMPLES_DIR,
                                sourceSamplesPath)) {
    Trace::Error("PERSISTENCYSERVICE: Could not resolve samples path for %s",
                 sourceProjectName);
    return false;
  }

  Trace::Debug("get list of samples to copy from project: %s",
               sourceSamplesPath.c_str());

  if (fs->exists(sourceSamplesPath.c_str())) {
    fileEntries_.clear();
    if (!fs->ListDirectory(sourceSamplesPath.c_str(), &fileEntries_, ".wav",
                           false)) {
      Trace::Error("PERSISTENCYSERVICE: Could not list samples dir: %s",
                   sourceSamplesPath.c_str());
      return false;
    }

    uint32_t sampleCount = 0;
    for (const auto &entry : fileEntries_) {
      if (entry.type == PFT_FILE) {
        sampleCount++;
      }
    }

    uint32_t sampleIndex = 0;
    for (const auto &entry : fileEntries_) {
      if (entry.type != PFT_FILE) {
        continue;
      }
      sampleIndex++;

      etl::vector<const char *, 4> filePathSegments = {
          PROJECTS_DIR, sourceProjectName, PROJECT_SAMPLES_DIR,
          entry.name.c_str()};
      CreatePath(pathBufferA, filePathSegments);

      filePathSegments = {PROJECTS_DIR, destProjectName, PROJECT_SAMPLES_DIR,
                          entry.name.c_str()};
      CreatePath(pathBufferB, filePathSegments);

      progressBar_t progressBar;
      fillProgressBar(sampleIndex, sampleCount, &progressBar);
      Status::SetMultiLine("%s\nCopying sample\n%.19s\n%s", statusTitle,
                           entry.name.c_str(), progressBar);

      if (!fs->CopyFile(pathBufferA.c_str(), pathBufferB.c_str())) {
        Trace::Error("PERSISTENCYSERVICE: Could not copy %s to %s",
                     pathBufferA.c_str(), pathBufferB.c_str());
        return false;
      }
    }
  }

  return CopyStreamSamples_(sourceProjectPath.c_str(), destProjectName);
}

bool PersistencyService::FindDefaultTemplateProject_(
    etl::string<MAX_PROJECT_NAME_LENGTH> &templateName) {
  FileSystemPath::PathString explicitPath;
  if (ResolveExplicitProjectDataPath(DEFAULT_PROJECT_NAME, explicitPath) &&
      ValidateProjectDataFile(explicitPath.c_str())) {
    templateName = DEFAULT_PROJECT_NAME;
    return true;
  }

  auto fs = FileSystem::GetInstance();
  if (fs == nullptr || !fs->exists(PROJECTS_DIR)) {
    return false;
  }

  fileEntries_.clear();
  fs->ListDirectory(PROJECTS_DIR, &fileEntries_, "", true);

  for (const auto &entry : fileEntries_) {
    if (entry.type != PFT_DIR || entry.name.size() > MAX_PROJECT_NAME_LENGTH ||
        !EqualsIgnoreCase(entry.name.c_str(), DEFAULT_PROJECT_NAME)) {
      continue;
    }
    if (ResolveExplicitProjectDataPath(entry.name.c_str(), explicitPath) &&
        ValidateProjectDataFile(explicitPath.c_str())) {
      templateName = entry.name.c_str();
      return true;
    }
  }

  return false;
}

bool PersistencyService::CloneTemplateToUnnamed_(const char *templateName) {
  auto fs = FileSystem::GetInstance();
  FileSystemPath::PathString sourceDataPath;
  FileSystemPath::PathString destProjectPath;
  FileSystemPath::PathString destDataPath;

  if (fs == nullptr ||
      !ResolveExplicitProjectDataPath(templateName, sourceDataPath) ||
      !FileSystemPath::JoinPath(PROJECTS_DIR, UNNAMED_PROJECT_NAME,
                                destProjectPath) ||
      !FileSystemPath::JoinPath(destProjectPath.c_str(), PROJECT_DATA_FILE,
                                destDataPath)) {
    return false;
  }

  if (Exists(UNNAMED_PROJECT_NAME) && !PurgeUnnamedProject()) {
    Trace::Error("PERSISTENCYSERVICE: Could not clear unnamed project");
    return false;
  }

  if (CreateProjectDirs_(UNNAMED_PROJECT_NAME) != PERSIST_SAVED) {
    Trace::Error("PERSISTENCYSERVICE: Could not create unnamed project");
    return false;
  }

  if (!CopyProjectSamples_(templateName, UNNAMED_PROJECT_NAME,
                           "Creating project")) {
    return false;
  }

  Status::SetMultiLine("Creating project\nCopying data");
  if (!fs->CopyFile(sourceDataPath.c_str(), destDataPath.c_str())) {
    Trace::Error("PERSISTENCYSERVICE: Could not copy %s to %s",
                 sourceDataPath.c_str(), destDataPath.c_str());
    return false;
  }

  return true;
}

PersistencyResult PersistencyService::Save(const char *projectName,
                                           const char *oldProjectName,
                                           bool saveAs) {
  if (saveAs && !Exists(projectName)) {
    if (CreateProjectDirs_(projectName) != PERSIST_SAVED ||
        !CopyProjectSamples_(oldProjectName, projectName, "Saving project")) {
      return PERSIST_ERROR;
    }
  }
  if (saveAs) {
    Status::SetMultiLine("Saving project\nWriting data");
  }
  return SaveProjectData(projectName, false);
};

PersistencyResult
PersistencyService::AutoSaveProjectData(const char *projectName) {
  return SaveProjectData(projectName, true);
};

PersistencyResult PersistencyService::SaveProjectData(const char *projectName,
                                                      bool autosave) {
  if (!ValidProjectName(projectName)) {
    return PERSIST_ERROR;
  }

  const char *filename = autosave ? AUTO_SAVE_FILENAME : PROJECT_DATA_FILE;

  etl::vector<const char *, 3> segments = {PROJECTS_DIR, projectName, filename};
  CreatePath(pathBufferA, segments);
  if (pathBufferA.is_truncated()) {
    return PERSIST_ERROR;
  }

  auto fs = FileSystem::GetInstance();
  const bool saved = CheckedFile::WriteWithAndReplace(
      fs, pathBufferA.c_str(), [this](I_File *file) {
        tinyxml2::XMLPrinter printer(file);
        printer.OpenElement("PICOTRACKER");
        // Loop on all registered persistable subservices
        for (auto *sub : SubServices()) {
          auto *currentItem =
              static_cast<Persistent *>(static_cast<void *>(sub));
          currentItem->Save(&printer);
        }
        printer.CloseElement();
        return !printer.HadError();
      });
  if (!saved) {
    Trace::Error("PERSISTENCYSERVICE: Failed to save project file: %s",
                 pathBufferA.c_str());
    return PERSIST_ERROR;
  }

  // Clear the prior autosave only after the explicit save is installed and
  // verified. A stale autosave must not silently win the next automatic load.
  if (!autosave && !ClearAutosave(projectName)) {
    Trace::Error("PERSISTENCYSERVICE: Error deleting autosave for %s",
                 projectName);
    return PERSIST_ERROR;
  }

  return PERSIST_SAVED;
};

// return true if existing proj with the given name already exists
bool PersistencyService::Exists(const char *projectName) {
  if (!ValidProjectName(projectName)) {
    return false;
  }
  etl::string<128> projectFilePath(PROJECTS_DIR);
  projectFilePath.append("/");
  projectFilePath.append(projectName);

  auto fs = FileSystem::GetInstance();
  return fs->exists(projectFilePath.c_str());
}

namespace {
bool ResolveProjectDataPath(const char *projectName,
                            FileSystemPath::PathString &outPath,
                            bool *outUseAutosave = nullptr) {
  if (!ValidProjectName(projectName)) {
    return false;
  }

  FileSystemPath::PathString projectDir;
  FileSystemPath::PathString autoSavePath;
  FileSystemPath::PathString explicitPath;
  auto fs = FileSystem::GetInstance();
  if (fs == nullptr ||
      !FileSystemPath::JoinPath(PROJECTS_DIR, projectName, projectDir) ||
      !FileSystemPath::JoinPath(projectDir.c_str(), AUTO_SAVE_FILENAME,
                                autoSavePath) ||
      !FileSystemPath::JoinPath(projectDir.c_str(), PROJECT_DATA_FILE,
                                explicitPath)) {
    return false;
  }

  if (CheckedFile::HasReplacementSidecars(fs, explicitPath.c_str()) ||
      CheckedFile::HasReplacementSidecars(fs, autoSavePath.c_str())) {
    Trace::Error("PERSISTENCYSERVICE: Replacement candidates require recovery");
    return false;
  }

  const bool useAutosave = fs->exists(autoSavePath.c_str());
  if (outUseAutosave != nullptr) {
    *outUseAutosave = useAutosave;
  }
  outPath = useAutosave ? autoSavePath : explicitPath;
  return true;
}
} // namespace

PersistencyResult PersistencyService::Load(const char *projectName) {
  FileSystemPath::PathString projectFilePath;
  bool useAutosave = false;
  if (!ResolveProjectDataPath(projectName, projectFilePath, &useAutosave)) {
    return PERSIST_LOAD_FAILED;
  }
  Trace::Log("PERSISTENCYSERVICE", "using autosave: %b", useAutosave);

  PersistencyDocument doc;
  if (!doc.Load(projectFilePath.c_str()))
    return PERSIST_LOAD_FAILED;

  bool elem = doc.FirstChild(); // advance to first child
  if (!elem || strcmp(doc.ElemName(), "PICOTRACKER")) {
    Trace::Error("could not find master node");
    return PERSIST_LOAD_FAILED;
  }

  elem = doc.FirstChild();
  while (elem) {
    for (auto *sub : SubServices()) {
      auto *currentItem = static_cast<Persistent *>(static_cast<void *>(sub));
      if (currentItem->Restore(&doc)) {
        break;
      }
    }
    elem = doc.NextSibling();
  }
  if (doc.HadError()) {
    Trace::Error("XML errors detected while loading project '%s'", projectName);
    return PERSIST_LOAD_FAILED;
  }
  return PERSIST_LOADED;
};

bool PersistencyService::ValidateProject(const char *projectName) {
  FileSystemPath::PathString projectFilePath;
  if (!ResolveProjectDataPath(projectName, projectFilePath)) {
    return false;
  }

  return ValidateProjectDataFile(projectFilePath.c_str());
}

bool PersistencyService::HasRecoveryMetadata() {
  auto fs = FileSystem::GetInstance();
  if (fs == nullptr) {
    return true;
  }

  const auto checkSidecars = [&](const char *path) {
    const bool found = CheckedFile::HasReplacementSidecars(fs, path);
    if (found) {
      Trace::Log("PERSISTENCYSERVICE", "Recovery candidate: %s", path);
    }
    return found;
  };

  constexpr char configPath[] = "/.config.xml";
  if (checkSidecars(PROJECT_STATE_FILE) || checkSidecars(configPath)) {
    return true;
  }

  auto &entries = GetPersistencyFileEntries();
  entries.clear();
  if (!fs->ListDirectory("/", &entries, "", false, true)) {
    // An unreadable root is not evidence that recovery is unnecessary.
    return true;
  }

  bool projectsPresent = false;
  for (const auto &entry : entries) {
    if (entry.type == PFT_DIR && entry.name == "projects") {
      projectsPresent = true;
      break;
    }
  }
  if (!projectsPresent) {
    return false;
  }

  entries.clear();
  if (!fs->ListDirectory(PROJECTS_DIR, &entries, "", false, true)) {
    return true;
  }
  for (const auto &entry : entries) {
    if (entry.type != PFT_DIR) {
      continue;
    }

    FileSystemPath::PathString projectPath;
    if (!FileSystemPath::JoinPath(PROJECTS_DIR, entry.name.c_str(),
                                  projectPath)) {
      return true;
    }
    for (const char *filename : {PROJECT_DATA_FILE, AUTO_SAVE_FILENAME}) {
      FileSystemPath::PathString path(projectPath);
      path.append("/");
      path.append(filename);
      if (path.is_truncated() || checkSidecars(path.c_str())) {
        if (path.is_truncated()) {
          Trace::Error("PERSISTENCYSERVICE: Recovery path truncated");
        }
        return true;
      }
    }
  }
  return false;
}

PersistencyResult
PersistencyService::LoadCurrentProjectName(char *projectName) {
  auto fs = FileSystem::GetInstance();
  if (projectName == nullptr || fs == nullptr ||
      CheckedFile::HasReplacementSidecars(fs, PROJECT_STATE_FILE)) {
    return PERSIST_LOAD_FAILED;
  }
  if (fs->exists(PROJECT_STATE_FILE)) {
    auto current = fs->Open(PROJECT_STATE_FILE, "r");
    if (!current) {
      Trace::Error("PERSISTENCYSERVICE: Could not open project state file");
      return PERSIST_LOAD_FAILED;
    }
    const int len = current->Read(projectName, MAX_PROJECT_NAME_LENGTH);
    const bool finalized = current.Finalize();
    if (len <= 0 || len > MAX_PROJECT_NAME_LENGTH || !finalized) {
      Trace::Error("PERSISTENCYSERVICE: Invalid project state file");
      return PERSIST_LOAD_FAILED;
    }
    projectName[len] = '\0';
    Trace::Log("APPLICATION", "read [%d] load proj name: %s", len, projectName);
    if (Exists(projectName)) {
      return PERSIST_LOADED;
    }

    Trace::Log(
        "APPLICATION",
        "Project '%s' not found, loading untitled project; state preserved",
        projectName);
    strcpy(projectName, UNNAMED_PROJECT_NAME);
    return PERSIST_LOADED;
  } else {
    return PERSIST_LOAD_FAILED;
  }
}

PersistencyResult
PersistencyService::SaveProjectState(const char *projectName) {
  auto fs = FileSystem::GetInstance();
  if (fs == nullptr || !ValidProjectName(projectName)) {
    return PERSIST_ERROR;
  }
  CheckedFile::PathString destination(PROJECT_STATE_FILE);
  CheckedFile::PathString temporary;
  CheckedFile::PathString backup;
  if (!CheckedFile::MakeReplacementPaths(fs, destination.c_str(), temporary,
                                         backup)) {
    return PERSIST_ERROR;
  }
  return CheckedFile::WriteAndReplace(fs, temporary, destination, backup,
                                      projectName, std::strlen(projectName))
             ? PERSIST_SAVED
             : PERSIST_ERROR;
}

void PersistencyService::CreatePath(
    etl::istring &path, const etl::ivector<const char *> &segments) {
  // concatenate path segments into a single path
  path.clear();
  // iterate over segments and concatenate using iterator
  for (auto it = segments.begin(); it != segments.end(); ++it) {
    path.append(*it);
    if (it != segments.end() - 1) {
      path.append("/");
    }
  }
}

bool PersistencyService::ClearAutosave(const char *projectName) {
  if (!ValidProjectName(projectName)) {
    return false;
  }
  auto fs = FileSystem::GetInstance();
  etl::vector<const char *, 3> segments = {PROJECTS_DIR, projectName,
                                           AUTO_SAVE_FILENAME};
  CreatePath(pathBufferA, segments);
  if (!fs->exists(pathBufferA.c_str())) {
    return true;
  }
  return fs->DeleteFile(pathBufferA.c_str());
}

PersistencyResult PersistencyService::ExportInstrument(
    I_Instrument *instrument, etl::string<MAX_INSTRUMENT_NAME_LENGTH> name,
    bool overwrite) {
  auto fs = FileSystem::GetInstance();

  if (instrument && instrument->GetType() == IT_MSAMPLER) {
    auto *sampler = static_cast<MSamplerInstrument *>(instrument);
    bool createdDestination = false;
    const PersistencyResult result = ExportMSamplerInstrument(
        fs, sampler, name, fileEntries_, createdDestination);
    if (result != PERSIST_SAVED && createdDestination) {
      DeleteDirectoryTree_(GetMSamplerExportScratch().destination.c_str(), 0);
    }
    return result;
  }

  if (instrument && instrument->GetType() == IT_SD_SAMPLER) {
    auto *sampler = static_cast<SDSamplerInstrument *>(instrument);
    if (name.empty() || name == "." || name == ".." ||
        std::strpbrk(name.c_str(), "/\\:") || !*sampler->GetAssetPath()) {
      return PERSIST_ERROR;
    }
    FileSystemPath::PathString documentPath;
    if (!FileSystemPath::JoinPath(INSTRUMENTS_DIR, name.c_str(),
                                  documentPath)) {
      return PERSIST_ERROR;
    }
    FileSystemPath::PathString wavePath(documentPath);
    wavePath += ".wav";
    documentPath += INSTRUMENT_FILE_EXTENSION;
    if (fs->exists(documentPath.c_str()) || fs->exists(wavePath.c_str())) {
      return overwrite ? PERSIST_ERROR : PERSIST_EXISTS;
    }
    if (!fs->CopyFile(sampler->GetAssetPath(), wavePath.c_str())) {
      return PERSIST_ERROR;
    }
    auto file = fs->Open(documentPath.c_str(), "w");
    if (!file) {
      fs->DeleteFile(wavePath.c_str());
      return PERSIST_ERROR;
    }
    tinyxml2::XMLPrinter printer(file.get());
    sampler->Save(&printer);
    if (!file->Sync()) {
      file.reset();
      fs->DeleteFile(documentPath.c_str());
      fs->DeleteFile(wavePath.c_str());
      return PERSIST_ERROR;
    }
    return PERSIST_SAVED;
  }

  // Add .pti extension to the filename
  etl::string<MAX_INSTRUMENT_FILENAME_LENGTH> filename = name;
  filename.append(INSTRUMENT_FILE_EXTENSION);

  etl::vector<const char *, 2> segments = {INSTRUMENTS_DIR, filename.c_str()};
  CreatePath(pathBufferA, segments);

  // check if file already exists
  if (fs->exists(pathBufferA.c_str())) {
    if (!overwrite) {
      return PERSIST_EXISTS;
    }
    // Delete the existing file if overwrite is true
    if (!fs->DeleteFile(pathBufferA.c_str())) {
      Trace::Error("PERSISTENCYSERVICE: Failed to delete existing file: %s",
                   pathBufferA.c_str());
      return PERSIST_ERROR;
    }
  }

  auto fp = fs->Open(pathBufferA.c_str(), "w");
  if (!fp) {
    Trace::Error("PERSISTENCYSERVICE: Could not open file for writing: %s",
                 pathBufferA.c_str());
    return PERSIST_ERROR;
  }

  tinyxml2::XMLPrinter printer(fp.get());

  // Use the instrument's Persistent interface to save its data
  instrument->Save(&printer);

  return PERSIST_SAVED;
}

InstrumentType PersistencyService::DetectInstrumentType(const char *name) {
  if (name != nullptr) {
    const char *extension = std::strrchr(name, '.');
    if (extension != nullptr && !strcasecmp(extension, ".dspreset")) {
      return IT_MSAMPLER;
    }
  }
  FileSystemPath::PathString instrumentPath;
  if (!resolveInstrumentPath(name, instrumentPath)) {
    Trace::Error("PERSISTENCYSERVICE: Could not resolve instrument path: %s",
                 name ? name : "(null)");
    return IT_NONE;
  }

  // Load the XML document
  PersistencyDocument doc;
  if (!doc.Load(instrumentPath.c_str())) {
    Trace::Error("PERSISTENCYSERVICE: Could not parse XML from file: %s",
                 instrumentPath.c_str());
    return IT_NONE;
  }

  // Find the INSTRUMENT element
  bool elem = doc.FirstChild();
  if (!elem || strcmp(doc.ElemName(), "INSTRUMENT")) {
    Trace::Error(
        "PERSISTENCYSERVICE: Could not find INSTRUMENT node in file: %s",
        instrumentPath.c_str());
    return IT_NONE;
  }

  // Check for TYPE attribute in the INSTRUMENT element
  InstrumentType importedType = IT_NONE;
  bool hasAttr = doc.NextAttribute();
  while (hasAttr) {
    if (!strcasecmp(doc.attrname_, "TYPE")) {
      Trace::Log("PERSISTENCYSERVICE", "Found instrument type in XML: %s",
                 doc.attrval_);

      // Map the type string to InstrumentType enum
      for (int i = 0; i < IT_LAST; i++) {
        if (!strcasecmp(doc.attrval_, InstrumentTypeNames[i])) {
          importedType = static_cast<InstrumentType>(i);
          Trace::Log("PERSISTENCYSERVICE", "Mapped to instrument type: %d",
                     importedType);
          break;
        }
      }
    }
    hasAttr = doc.NextAttribute();
  }
  return importedType;
}

namespace {
__attribute__((noinline)) PersistencyResult
importXmlInstrument(I_Instrument *instrument,
                    const FileSystemPath::PathString &instrumentPath,
                    const char *projectName) {
  // Load the XML document
  PersistencyDocument doc;
  if (!doc.Load(instrumentPath.c_str())) {
    Trace::Error("PERSISTENCYSERVICE: Could not parse XML from file: %s",
                 instrumentPath.c_str());
    return PERSIST_ERROR;
  }

  // Find the INSTRUMENT element
  bool elem = doc.FirstChild();
  if (!elem || strcmp(doc.ElemName(), "INSTRUMENT")) {
    Trace::Error(
        "PERSISTENCYSERVICE: Could not find INSTRUMENT node in file: %s",
        instrumentPath.c_str());
    return PERSIST_ERROR;
  }

  // Check for VERSION and TYPE attributes in the INSTRUMENT element
  InstrumentType importedType = IT_NONE;
  bool hasAttr = doc.NextAttribute();
  etl::string<32> versionInfo;

  while (hasAttr) {
    if (!strcasecmp(doc.attrname_, "VERSION")) {
      // Store version information for logging
      versionInfo = doc.attrval_;
      Trace::Log("PERSISTENCYSERVICE", "Instrument file version: %s",
                 doc.attrval_);
    } else if (!strcasecmp(doc.attrname_, "TYPE")) {
      Trace::Log("PERSISTENCYSERVICE", "Found instrument type in XML: %s",
                 doc.attrval_);

      // Map the type string to InstrumentType enum
      for (int i = 0; i < IT_LAST; i++) {
        if (!strcasecmp(doc.attrval_, InstrumentTypeNames[i])) {
          importedType = static_cast<InstrumentType>(i);
          Trace::Log("PERSISTENCYSERVICE", "Mapped to instrument type: %d",
                     importedType);
          break;
        }
      }
    }
    hasAttr = doc.NextAttribute();
  }

  // Log the complete version info if available
  if (versionInfo.length() > 0) {
    Trace::Log("PERSISTENCYSERVICE",
               "Instrument created with firmware version: %s",
               versionInfo.c_str());
  }

  // If we found a valid instrument type and it doesn't match the current
  // instrument
  if (importedType != IT_NONE && importedType != instrument->GetType()) {
    Trace::Log("PERSISTENCYSERVICE",
               "Current instrument type: %d, imported type: %d",
               instrument->GetType(), importedType);

    // We can't directly change the instrument type, so we'll need to
    // create a new instrument of the correct type and copy parameters later
    Trace::Log("PERSISTENCYSERVICE",
               "Instrument type mismatch, will convert after loading");
  }

  if (instrument && instrument->GetType() == IT_SD_SAMPLER) {
    auto *sampler = static_cast<SDSamplerInstrument *>(instrument);
    FileSystemPath::PathString wavePath(instrumentPath);
    const size_t extension = wavePath.find_last_of('.');
    if (!projectName || extension == FileSystemPath::PathString::npos) {
      return PERSIST_ERROR;
    }
    wavePath.resize(extension);
    wavePath += ".wav";
    if (!sampler->ImportAsset(projectName, wavePath.c_str(), true)) {
      return PERSIST_ERROR;
    }
  }

  // Restore the instrument content
  if (!instrument->Restore(&doc)) {
    Trace::Error(
        "PERSISTENCYSERVICE: Failed to restore instrument from file: %s",
        instrumentPath.c_str());
    return PERSIST_ERROR;
  }

  // Extract instrument name from filename (minus .pti extension)
  etl::string<MAX_INSTRUMENT_NAME_LENGTH> instrumentName;
  etl::string<MAX_INSTRUMENT_FILENAME_LENGTH> leafName;
  if (!extractInstrumentLeafName(instrumentPath.c_str(), leafName)) {
    Trace::Error("PERSISTENCYSERVICE: Failed to extract filename from %s",
                 instrumentPath.c_str());
    return PERSIST_ERROR;
  }

  const char *dotPos = strrchr(leafName.c_str(), '.');
  if (dotPos) {
    // Calculate the length of the name without extension
    size_t nameLength = dotPos - leafName.c_str();
    // Copy only up to MAX_INSTRUMENT_NAME_LENGTH characters
    nameLength = nameLength < MAX_INSTRUMENT_NAME_LENGTH
                     ? nameLength
                     : MAX_INSTRUMENT_NAME_LENGTH - 1;
    instrumentName.assign(leafName.c_str(), nameLength);
  } else {
    // No extension found, use the whole name (up to MAX_INSTRUMENT_NAME_LENGTH)
    instrumentName.assign(leafName.c_str(),
                          leafName.size() < MAX_INSTRUMENT_NAME_LENGTH
                              ? leafName.size()
                              : MAX_INSTRUMENT_NAME_LENGTH - 1);
  }

  // Set the instrument name
  Variable *nameVar = instrument->FindVariable(FourCC::InstrumentName);
  if (nameVar) {
    nameVar->SetString(instrumentName.c_str());
  }

  // Mark the instrument as changed to trigger UI updates
  instrument->SetChanged();
  instrument->NotifyObservers();

  Trace::Log("PERSISTENCYSERVICE", "Successfully imported instrument settings");
  Trace::Log("PERSISTENCYSERVICE", "Set instrument name to: %s",
             instrumentName.c_str());
  return PERSIST_LOADED;
}
} // namespace

PersistencyResult
PersistencyService::ImportInstrument(I_Instrument *instrument, const char *name,
                                     const char *projectName) {
  FileSystemPath::PathString instrumentPath;
  if (!resolveInstrumentPath(name, instrumentPath)) {
    Trace::Error("PERSISTENCYSERVICE: Could not resolve instrument path: %s",
                 name ? name : "(null)");
    return PERSIST_ERROR;
  }

  if (instrument != nullptr && instrument->GetType() == IT_MSAMPLER) {
    auto *msampler = static_cast<MSamplerInstrument *>(instrument);
    return msampler->LoadPreset(instrumentPath.c_str()) ? PERSIST_LOADED
                                                        : PERSIST_ERROR;
  }

  return importXmlInstrument(instrument, instrumentPath, projectName);
}
