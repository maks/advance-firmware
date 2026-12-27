/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 */

#include "Application/Persistency/PersistencyService.h"
#include "boundary_test_utils.h"
#include "doctest/doctest.h"
#include <string>

TEST_CASE("PersistencyService deletes projects using explicit absolute paths") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/demo");
  env.fs.AddDirectory("/projects/demo/samples");
  env.fs.AddDirectory("/projects/demo/takes");
  env.fs.AddFile("/projects/demo/ptsav.dat", "state");
  env.fs.AddFile("/projects/demo/samples/kick.wav", "kick");
  env.fs.AddFile("/projects/demo/takes/clip.wav", "clip");

  env.fs.ClearOperationLog();
  const bool deleted = persistency->DeleteProject("demo");

  REQUIRE(deleted);
  CHECK_FALSE(env.fs.exists("/projects/demo"));
  CHECK_FALSE(env.fs.exists("/projects/demo/samples/kick.wav"));
  CHECK(operationLogHasNoChdir(env.fs));
  CHECK(std::any_of(env.fs.operationLog().begin(), env.fs.operationLog().end(),
                    [](const FakeFileSystemOperation &entry) {
                      return entry.type ==
                                 FakeFileSystemOperationType::ListDirectory &&
                             entry.resolvedPath == "/projects/demo" &&
                             entry.success;
                    }));
  CHECK(std::any_of(env.fs.operationLog().begin(), env.fs.operationLog().end(),
                    [](const FakeFileSystemOperation &entry) {
                      return entry.type ==
                                 FakeFileSystemOperationType::DeleteDir &&
                             entry.resolvedPath == "/projects/demo" &&
                             entry.success;
                    }));
}

TEST_CASE("PersistencyService deletes sibling entries after nested directory "
          "recursion") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/demo");
  env.fs.AddDirectory("/projects/demo/aaa-nested");
  env.fs.AddDirectory("/projects/demo/zzz-dir");
  env.fs.AddFile("/projects/demo/aaa-nested/inner-a.wav", "a");
  env.fs.AddFile("/projects/demo/aaa-nested/inner-b.wav", "b");
  env.fs.AddFile("/projects/demo/aaa-nested/inner-c.wav", "c");
  env.fs.AddFile("/projects/demo/zzz-dir/clip.wav", "clip");
  env.fs.AddFile("/projects/demo/zzz-last.wav", "tail");

  env.fs.ClearOperationLog();
  const bool deleted = persistency->DeleteProject("demo");

  // Regression coverage: the old implementation iterated fileEntries_ while a
  // recursive delete repopulated that same buffer. After deleting
  // /projects/demo/aaa-nested, the stale outer iterator advances into
  // inner-b.wav and tries to delete /projects/demo/inner-b.wav, which fails.
  REQUIRE(deleted);
  CHECK_FALSE(env.fs.exists("/projects/demo"));
  CHECK_FALSE(env.fs.exists("/projects/demo/aaa-nested/inner-a.wav"));
  CHECK_FALSE(env.fs.exists("/projects/demo/aaa-nested/inner-b.wav"));
  CHECK_FALSE(env.fs.exists("/projects/demo/aaa-nested/inner-c.wav"));
  CHECK_FALSE(env.fs.exists("/projects/demo/zzz-dir/clip.wav"));
  CHECK_FALSE(env.fs.exists("/projects/demo/zzz-last.wav"));
  CHECK(operationLogHasNoChdir(env.fs));
  CHECK(std::any_of(env.fs.operationLog().begin(), env.fs.operationLog().end(),
                    [](const FakeFileSystemOperation &entry) {
                      return entry.type ==
                                 FakeFileSystemOperationType::DeleteDir &&
                             entry.resolvedPath == "/projects/demo/zzz-dir" &&
                             entry.success;
                    }));
  CHECK(std::any_of(env.fs.operationLog().begin(), env.fs.operationLog().end(),
                    [](const FakeFileSystemOperation &entry) {
                      return entry.type ==
                                 FakeFileSystemOperationType::DeleteFile &&
                             entry.resolvedPath ==
                                 "/projects/demo/zzz-last.wav" &&
                             entry.success;
                    }));
}

TEST_CASE("PersistencyService replaces an invalid unnamed project") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/.untitled");
  env.fs.AddDirectory("/projects/.untitled/samples");
  env.fs.AddFile("/projects/.untitled/ptsav.dat", "invalid project data");
  env.fs.AddFile("/projects/.untitled/" AUTO_SAVE_FILENAME,
                 "invalid autosave data");
  env.fs.AddFile("/projects/.untitled/samples/stale.wav", "sample data");

  const PersistencyResult result = persistency->CreateProject();

  REQUIRE(result == PERSIST_SAVED);
  CHECK(persistency->Load(UNNAMED_PROJECT_NAME) == PERSIST_LOADED);
  CHECK(env.fs.exists("/projects/.untitled/samples"));
  CHECK_FALSE(env.fs.exists("/projects/.untitled/" AUTO_SAVE_FILENAME));
  CHECK_FALSE(env.fs.exists("/projects/.untitled/samples/stale.wav"));
}

TEST_CASE("PersistencyService save-as copies project samples from explicit "
          "absolute paths") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/source");
  env.fs.AddDirectory("/projects/source/samples");
  env.fs.AddFile("/projects/source/samples/kick.wav", "kick");
  env.fs.AddFile("/projects/source/samples/notes.txt", "notes");
  env.fs.AddFile("/projects/source/ptsav.dat", "<PICOTRACKER/>");

  env.fs.ClearOperationLog();
  const PersistencyResult result = persistency->Save("copy", "source", true);

  REQUIRE(result == PERSIST_SAVED);
  CHECK(env.fs.exists("/projects/copy"));
  CHECK(env.fs.exists("/projects/copy/samples/kick.wav"));
  CHECK_FALSE(env.fs.exists("/projects/copy/samples/notes.txt"));
  CHECK(operationLogHasNoChdir(env.fs));
  CHECK(std::any_of(env.fs.operationLog().begin(), env.fs.operationLog().end(),
                    [](const FakeFileSystemOperation &entry) {
                      return entry.type ==
                                 FakeFileSystemOperationType::ListDirectory &&
                             entry.resolvedPath == "/projects/source/samples" &&
                             entry.success;
                    }));
  CHECK(std::any_of(env.fs.operationLog().begin(), env.fs.operationLog().end(),
                    [](const FakeFileSystemOperation &entry) {
                      return entry.type ==
                                 FakeFileSystemOperationType::CopyFile &&
                             entry.resolvedPath ==
                                 "/projects/source/samples/kick.wav -> "
                                 "/projects/copy/samples/kick.wav" &&
                             entry.success;
                    }));
}

TEST_CASE("Startup recovery scan covers project replacement candidates") {
  BoundaryTestEnvironment env;
  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/demo");
  CHECK_FALSE(PersistencyService::HasRecoveryMetadata());

  env.fs.AddFile("/projects/demo/ptsav.dat.tmp__", "partial");
  CHECK(PersistencyService::HasRecoveryMetadata());
  CHECK(env.fs.exists("/projects/demo/ptsav.dat.tmp__"));
}

TEST_CASE("Startup recovery scan covers config replacement candidates") {
  BoundaryTestEnvironment env;
  env.fs.AddFile("/.config.xml.bak_", "previous");
  CHECK(PersistencyService::HasRecoveryMetadata());
  CHECK(env.fs.exists("/.config.xml.bak_"));
}

TEST_CASE(
    "PersistencyService prefers autosave when present and validates project") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/demo");
  env.fs.AddFile("/projects/demo/ptsav.dat", "<PICOTRACKER/>");
  env.fs.AddFile("/projects/demo/" AUTO_SAVE_FILENAME, "<PICOTRACKER/>");

  CHECK(persistency->ValidateProject("demo"));
  CHECK(persistency->Load("demo") == PERSIST_LOADED);
  CHECK(std::any_of(env.fs.operationLog().begin(), env.fs.operationLog().end(),
                    [](const FakeFileSystemOperation &entry) {
                      return entry.type == FakeFileSystemOperationType::Open &&
                             entry.resolvedPath ==
                                 "/projects/demo/" AUTO_SAVE_FILENAME &&
                             entry.success;
                    }));
}

TEST_CASE("Project persistence rejects unsafe and overlong names") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  CHECK(persistency->SaveProjectState("../escape") == PERSIST_ERROR);
  CHECK(persistency->SaveProjectState("..") == PERSIST_ERROR);
  CHECK(persistency->SaveProjectState("bad/name") == PERSIST_ERROR);
  CHECK(persistency->SaveProjectState("bad:name") == PERSIST_ERROR);
  const std::string overlong(MAX_PROJECT_NAME_LENGTH + 1, 'a');
  CHECK(persistency->SaveProjectState(overlong.c_str()) == PERSIST_ERROR);
  CHECK(persistency->Load("../escape") == PERSIST_LOAD_FAILED);
  CHECK_FALSE(persistency->DeleteProject("../escape"));
  CHECK_FALSE(persistency->ClearAutosave("../escape"));
  CHECK_FALSE(env.fs.exists("/escape"));
  CHECK_FALSE(env.fs.exists("/projects/escape"));

  CHECK(persistency->SaveProjectState("demo") == PERSIST_SAVED);
  CHECK(env.fs.exists("/.current"));
}

namespace {
std::string readWholeFile(FakeFileSystem &fs, const char *path) {
  auto file = fs.Open(path, "r");
  if (!file) {
    return {};
  }
  char buffer[512];
  const int bytesRead = file->Read(buffer, sizeof(buffer));
  if (bytesRead <= 0) {
    return {};
  }
  return std::string(buffer, static_cast<size_t>(bytesRead));
}
} // namespace

TEST_CASE("PersistencyService CreateProject clones default project template") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  constexpr const char *kTemplateXml =
      "<PICOTRACKER><PROJECT><PARAMETER NAME=\"tempo\" VALUE=\"140\"/>"
      "</PROJECT></PICOTRACKER>";

  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/default");
  env.fs.AddDirectory("/projects/default/samples");
  env.fs.AddDirectory("/projects/default/stream-samples");
  env.fs.AddFile("/projects/default/ptsav.dat", kTemplateXml);
  env.fs.AddFile("/projects/default/" AUTO_SAVE_FILENAME,
                 "<PICOTRACKER><AUTOSAVE/></PICOTRACKER>");
  env.fs.AddFile("/projects/default/samples/kick.wav", "kick-data");
  env.fs.AddFile("/projects/default/samples/notes.txt", "ignored");
  env.fs.AddFile("/projects/default/stream-samples/pad.wav", "pad-data");

  env.fs.AddDirectory("/projects/.untitled");
  env.fs.AddDirectory("/projects/.untitled/samples");
  env.fs.AddFile("/projects/.untitled/ptsav.dat", "<PICOTRACKER/>");
  env.fs.AddFile("/projects/.untitled/" AUTO_SAVE_FILENAME, "<PICOTRACKER/>");
  env.fs.AddFile("/projects/.untitled/samples/stale.wav", "stale");

  env.fs.ClearOperationLog();
  const PersistencyResult result = persistency->CreateProject();

  REQUIRE(result == PERSIST_SAVED);
  CHECK(readWholeFile(env.fs, "/projects/.untitled/ptsav.dat") == kTemplateXml);
  CHECK(readWholeFile(env.fs, "/projects/.untitled/samples/kick.wav") ==
        "kick-data");
  CHECK(readWholeFile(env.fs, "/projects/.untitled/stream-samples/pad.wav") ==
        "pad-data");
  CHECK_FALSE(env.fs.exists("/projects/.untitled/samples/notes.txt"));
  CHECK_FALSE(env.fs.exists("/projects/.untitled/samples/stale.wav"));
  CHECK_FALSE(env.fs.exists("/projects/.untitled/" AUTO_SAVE_FILENAME));
  CHECK(operationLogHasNoChdir(env.fs));
}

TEST_CASE("PersistencyService CreateProject matches default template "
          "case-insensitively") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  constexpr const char *kTemplateXml =
      "<PICOTRACKER><PROJECT><PARAMETER NAME=\"tempo\" VALUE=\"132\"/>"
      "</PROJECT></PICOTRACKER>";

  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/DEFAULT");
  env.fs.AddFile("/projects/DEFAULT/ptsav.dat", kTemplateXml);

  const PersistencyResult result = persistency->CreateProject();

  REQUIRE(result == PERSIST_SAVED);
  CHECK(readWholeFile(env.fs, "/projects/.untitled/ptsav.dat") == kTemplateXml);
  CHECK(env.fs.exists("/projects/.untitled/samples"));
}

TEST_CASE("PersistencyService CreateProject(false) bypasses default template") {
  BoundaryTestEnvironment env;
  PersistencyService *persistency = PersistencyService::GetInstance();
  constexpr const char *kTemplateXml =
      "<PICOTRACKER><PROJECT><PARAMETER NAME=\"tempo\" VALUE=\"140\"/>"
      "</PROJECT></PICOTRACKER>";

  env.fs.AddDirectory("/projects");
  env.fs.AddDirectory("/projects/default");
  env.fs.AddDirectory("/projects/default/samples");
  env.fs.AddFile("/projects/default/ptsav.dat", kTemplateXml);
  env.fs.AddFile("/projects/default/samples/kick.wav", "kick-data");

  const PersistencyResult result = persistency->CreateProject(false);

  REQUIRE(result == PERSIST_SAVED);
  CHECK(persistency->Load(UNNAMED_PROJECT_NAME) == PERSIST_LOADED);
  CHECK(readWholeFile(env.fs, "/projects/.untitled/ptsav.dat") != kTemplateXml);
  CHECK_FALSE(env.fs.exists("/projects/.untitled/samples/kick.wav"));
}

TEST_CASE("PersistencyService CreateProject falls back to blank when default "
          "template is invalid or cannot be copied") {
  constexpr const char *kTemplateXml =
      "<PICOTRACKER><PROJECT><PARAMETER NAME=\"tempo\" VALUE=\"140\"/>"
      "</PROJECT></PICOTRACKER>";

  SUBCASE("invalid XML in default ptsav.dat") {
    BoundaryTestEnvironment env;
    PersistencyService *persistency = PersistencyService::GetInstance();
    env.fs.AddDirectory("/projects");
    env.fs.AddDirectory("/projects/default");
    env.fs.AddDirectory("/projects/default/samples");
    env.fs.AddFile("/projects/default/ptsav.dat", "corrupt data");
    env.fs.AddFile("/projects/default/samples/kick.wav", "kick-data");

    const PersistencyResult result = persistency->CreateProject();

    REQUIRE(result == PERSIST_SAVED);
    CHECK(persistency->Load(UNNAMED_PROJECT_NAME) == PERSIST_LOADED);
    CHECK_FALSE(env.fs.exists("/projects/.untitled/samples/kick.wav"));
  }

  SUBCASE("replacement sidecar present on default ptsav.dat") {
    BoundaryTestEnvironment env;
    PersistencyService *persistency = PersistencyService::GetInstance();
    env.fs.AddDirectory("/projects");
    env.fs.AddDirectory("/projects/default");
    env.fs.AddDirectory("/projects/default/samples");
    env.fs.AddFile("/projects/default/ptsav.dat", kTemplateXml);
    env.fs.AddFile("/projects/default/ptsav.dat.tmp__", "partial");
    env.fs.AddFile("/projects/default/samples/kick.wav", "kick-data");

    const PersistencyResult result = persistency->CreateProject();

    REQUIRE(result == PERSIST_SAVED);
    CHECK(persistency->Load(UNNAMED_PROJECT_NAME) == PERSIST_LOADED);
    CHECK(readWholeFile(env.fs, "/projects/.untitled/ptsav.dat") !=
          kTemplateXml);
    CHECK_FALSE(env.fs.exists("/projects/.untitled/samples/kick.wav"));
  }

  SUBCASE("sample copy failure mid-clone") {
    BoundaryTestEnvironment env;
    PersistencyService *persistency = PersistencyService::GetInstance();
    env.fs.AddDirectory("/projects");
    env.fs.AddDirectory("/projects/default");
    env.fs.AddDirectory("/projects/default/samples");
    env.fs.AddFile("/projects/default/ptsav.dat", kTemplateXml);
    env.fs.AddFile("/projects/default/samples/kick.wav", "kick-data");
    env.fs.FailNext(FakeFileSystemOperationType::CopyFile);

    const PersistencyResult result = persistency->CreateProject();

    REQUIRE(result == PERSIST_SAVED);
    CHECK(persistency->Load(UNNAMED_PROJECT_NAME) == PERSIST_LOADED);
    CHECK(readWholeFile(env.fs, "/projects/.untitled/ptsav.dat") !=
          kTemplateXml);
    CHECK_FALSE(env.fs.exists("/projects/.untitled/samples/kick.wav"));
  }
}
