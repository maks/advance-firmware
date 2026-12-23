/*
 * SPDX-License-Identifier: GPL-3.0-only
 *
 * Copyright (c) 2026 xiphonics, inc.
 */

#include "Externals/TinyXML2/tinyxml2.h"
#include "System/FileSystem/CheckedFile.h"
#include "System/FileSystem/FakeFileSystem.h"
#include "doctest/doctest.h"
#include <string>

namespace {
std::string ReadAll(FakeFileSystem &fs, const char *path) {
  FileHandle file = fs.Open(path, "r");
  REQUIRE(file);
  std::string result;
  char buffer[64];
  for (;;) {
    const int count = file->Read(buffer, sizeof(buffer));
    REQUIRE(count >= 0);
    if (count == 0) {
      break;
    }
    result.append(buffer, static_cast<size_t>(count));
  }
  REQUIRE(file.Finalize());
  return result;
}
} // namespace

TEST_CASE("Replacement sidecars avoid existing unrelated files") {
  FakeFileSystem fs;
  fs.AddFile("/projects/demo.ptt", "old");
  fs.AddFile("/projects/demo.ptt.tmp", "keep temporary");
  fs.AddFile("/projects/demo.ptt.bak", "keep backup");

  CheckedFile::PathString temporary;
  CheckedFile::PathString backup;
  REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                            temporary, backup));
  CHECK(temporary == "/projects/demo.ptt.tmp_");
  CHECK(backup == "/projects/demo.ptt.bak_");

  REQUIRE(CheckedFile::WriteAndReplace(&fs, temporary, "/projects/demo.ptt",
                                       backup, "new", 3));
  CHECK(ReadAll(fs, "/projects/demo.ptt") == "new");
  CHECK(ReadAll(fs, "/projects/demo.ptt.tmp") == "keep temporary");
  CHECK(ReadAll(fs, "/projects/demo.ptt.bak") == "keep backup");
}

TEST_CASE("A failed replacement leaves the original destination intact") {
  FakeFileSystem fs;
  fs.AddFile("/projects/demo.ptt", "old");
  CheckedFile::PathString temporary;
  CheckedFile::PathString backup;
  REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                            temporary, backup));
  fs.FailNext(FakeFileSystemOperationType::MoveFile);

  CHECK_FALSE(CheckedFile::WriteAndReplace(&fs, temporary, "/projects/demo.ptt",
                                           backup, "new", 3));
  CHECK(ReadAll(fs, "/projects/demo.ptt") == "old");
  CHECK(ReadAll(fs, temporary.c_str()) == "new");
}

TEST_CASE("Short writes and finalization failures preserve the old project") {
  SUBCASE("short write") {
    FakeFileSystem fs;
    fs.AddFile("/projects/demo.ptt", "old");
    CheckedFile::PathString temporary;
    CheckedFile::PathString backup;
    REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                              temporary, backup));
    fs.FailNext(FakeFileSystemOperationType::ShortWrite);
    CHECK_FALSE(CheckedFile::WriteAndReplace(
        &fs, temporary, "/projects/demo.ptt", backup, "new", 3));
    CHECK(ReadAll(fs, "/projects/demo.ptt") == "old");
  }
  SUBCASE("sync failure") {
    FakeFileSystem fs;
    fs.AddFile("/projects/demo.ptt", "old");
    CheckedFile::PathString temporary;
    CheckedFile::PathString backup;
    REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                              temporary, backup));
    fs.FailNext(FakeFileSystemOperationType::Sync);
    CHECK_FALSE(CheckedFile::WriteAndReplace(
        &fs, temporary, "/projects/demo.ptt", backup, "new", 3));
    CHECK(ReadAll(fs, "/projects/demo.ptt") == "old");
  }
  SUBCASE("close failure") {
    FakeFileSystem fs;
    fs.AddFile("/projects/demo.ptt", "old");
    CheckedFile::PathString temporary;
    CheckedFile::PathString backup;
    REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                              temporary, backup));
    fs.FailNext(FakeFileSystemOperationType::Close);
    CHECK_FALSE(CheckedFile::WriteAndReplace(
        &fs, temporary, "/projects/demo.ptt", backup, "new", 3));
    CHECK(ReadAll(fs, "/projects/demo.ptt") == "old");
  }
}

TEST_CASE("Startup replacement guard detects preserved sidecars") {
  FakeFileSystem fs;
  CHECK_FALSE(CheckedFile::HasReplacementSidecars(&fs, "/projects/demo.ptt"));
  fs.AddFile("/projects/demo.ptt.tmp", "incomplete");
  CHECK(CheckedFile::HasReplacementSidecars(&fs, "/projects/demo.ptt"));
  fs.AddFile("/projects/demo.ptt.bak", "previous");
  CHECK(CheckedFile::HasReplacementSidecars(&fs, "/projects/demo.ptt"));
}

TEST_CASE("Startup replacement guard detects suffixed collision candidates") {
  FakeFileSystem fs;
  fs.AddFile("/projects/demo.ptt.tmp__", "incomplete");
  CHECK(CheckedFile::HasReplacementSidecars(&fs, "/projects/demo.ptt"));

  FakeFileSystem backupFs;
  backupFs.AddFile("/projects/demo.ptt.bak_", "previous");
  CHECK(CheckedFile::HasReplacementSidecars(&backupFs, "/projects/demo.ptt"));
}

TEST_CASE("Startup replacement guard uses bounded directory scans") {
  FakeFileSystem fs;
  fs.AddFile("/projects/demo.ptt.tmp__", "incomplete");
  fs.ClearOperationLog();

  CHECK(CheckedFile::HasReplacementSidecars(&fs, "/projects/demo.ptt"));

  size_t existsCalls = 0;
  size_t listCalls = 0;
  for (const auto &operation : fs.operationLog()) {
    if (operation.type == FakeFileSystemOperationType::Exists) {
      ++existsCalls;
    } else if (operation.type == FakeFileSystemOperationType::ListDirectory) {
      ++listCalls;
    }
  }
  CHECK(existsCalls == 0);
  CHECK(listCalls <= 2);
}

TEST_CASE("Startup replacement guard handles directories and paged listings") {
  FakeFileSystem fs;
  fs.AddFile("/.current", "project");
  fs.AddDirectory("/projects");
  fs.AddDirectory("/samples");
  fs.AddDirectory("/instruments");
  fs.AddDirectory("/renders");
  fs.AddDirectory("/themes");

  CHECK_FALSE(CheckedFile::HasReplacementSidecars(&fs, "/.current"));

  fs.AddFile("/.current.tmp__", "incomplete");
  CHECK(CheckedFile::HasReplacementSidecars(&fs, "/.current"));
}

TEST_CASE("Recovery write gate blocks writes but preserves read-only access") {
  FakeFileSystem fs;
  fs.AddFile("/projects/demo.ptt", "old");
  CheckedFile::PathString temporary;
  CheckedFile::PathString backup;
  REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                            temporary, backup));

  FileSystem::SetRecoveryWriteBlocked(true);
  FileHandle readFile = fs.Open("/projects/demo.ptt", "r");
  const bool readOpened = static_cast<bool>(readFile);
  char value = 0;
  const int readCount = readOpened ? readFile->Read(&value, 1) : -1;
  const bool readClosed = readOpened ? readFile.Finalize() : false;
  FileSystem::SetRecoveryWriteBlocked(false);
  REQUIRE(readOpened);
  CHECK(readCount == 1);
  CHECK(value == 'o');
  CHECK(readClosed);

  FileSystem::SetRecoveryWriteBlocked(true);
  const bool replaced = CheckedFile::WriteAndReplace(
      &fs, temporary, "/projects/demo.ptt", backup, "new", 3);
  FileSystem::SetRecoveryWriteBlocked(false);
  CHECK_FALSE(replaced);
  CHECK(ReadAll(fs, "/projects/demo.ptt") == "old");
}

TEST_CASE("Installed sync failure preserves recovery candidates") {
  SUBCASE("new destination becomes a backup candidate") {
    FakeFileSystem fs;
    CheckedFile::PathString temporary;
    CheckedFile::PathString backup;
    REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                              temporary, backup));
    fs.AddFile(temporary.c_str(), "new");
    fs.FailNextWritableSync();

    CHECK_FALSE(CheckedFile::ReplaceFinalized(&fs, temporary,
                                              "/projects/demo.ptt", backup, 3));
    CHECK(fs.exists(backup.c_str()));
    CHECK_FALSE(fs.exists("/projects/demo.ptt"));
    CHECK(ReadAll(fs, backup.c_str()) == "new");
  }

  SUBCASE("old destination is restored and new file remains temporary") {
    FakeFileSystem fs;
    fs.AddFile("/projects/demo.ptt", "old");
    CheckedFile::PathString temporary;
    CheckedFile::PathString backup;
    REQUIRE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt",
                                              temporary, backup));
    fs.AddFile(temporary.c_str(), "new");
    fs.FailNextWritableSync();

    CHECK_FALSE(CheckedFile::ReplaceFinalized(&fs, temporary,
                                              "/projects/demo.ptt", backup, 3));
    CHECK(ReadAll(fs, "/projects/demo.ptt") == "old");
    CHECK(ReadAll(fs, temporary.c_str()) == "new");
    CHECK_FALSE(fs.exists(backup.c_str()));
  }
}

TEST_CASE("File fingerprints distinguish changes, absence, and read errors") {
  FakeFileSystem fs;
  fs.AddDirectory("/projects");
  fs.AddDirectory("/projects/demo");

  const auto missing =
      CheckedFile::FingerprintFile(&fs, "/projects/demo/ptsav.dat");
  CHECK(missing.status == CheckedFile::FileFingerprintStatus::Missing);

  fs.AddFile("/projects/demo/ptsav.dat", "abc");
  const auto original =
      CheckedFile::FingerprintFile(&fs, "/projects/demo/ptsav.dat");
  REQUIRE(original.status == CheckedFile::FileFingerprintStatus::Present);
  CHECK(original.size == 3);
  CHECK(CheckedFile::SameFileFingerprint(original, original));

  fs.AddFile("/projects/demo/ptsav.dat", "abd");
  const auto changed =
      CheckedFile::FingerprintFile(&fs, "/projects/demo/ptsav.dat");
  REQUIRE(changed.status == CheckedFile::FileFingerprintStatus::Present);
  CHECK(changed.size == original.size);
  CHECK_FALSE(CheckedFile::SameFileFingerprint(original, changed));

  fs.FailNext(FakeFileSystemOperationType::Open);
  const auto unreadable =
      CheckedFile::FingerprintFile(&fs, "/projects/demo/ptsav.dat");
  CHECK(unreadable.status == CheckedFile::FileFingerprintStatus::Unreadable);
  CHECK_FALSE(CheckedFile::SameFileFingerprint(original, unreadable));

  FakeFileSystem unreadableRoot;
  unreadableRoot.FailNext(FakeFileSystemOperationType::ListDirectory);
  const auto unknown =
      CheckedFile::FingerprintFile(&unreadableRoot, "/missing");
  CHECK(unknown.status == CheckedFile::FileFingerprintStatus::Unreadable);
}

TEST_CASE("XML printer preserves formatted values through the file sink") {
  FakeFileSystem fs;
  FileHandle file = fs.Open("/config.xml", "w");
  REQUIRE(file);
  {
    tinyxml2::XMLPrinter printer(file.get());
    printer.OpenElement("ROOT");
    printer.PushAttribute("number", 12345);
    printer.PushAttribute("large", UINT64_C(0x123456789));
    printer.CloseElement();
    CHECK_FALSE(printer.HadError());
  }
  REQUIRE(file.Finalize());
  const std::string xml = ReadAll(fs, "/config.xml");
  CHECK(xml.find("number=\"12345\"") != std::string::npos);
  CHECK(xml.find("large=\"4886718345\"") != std::string::npos);
}

TEST_CASE("Replacement rejects destinations that are themselves sidecars") {
  FakeFileSystem fs;
  CheckedFile::PathString temporary;
  CheckedFile::PathString backup;
  CHECK_FALSE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt.tmp",
                                                temporary, backup));
  CHECK_FALSE(CheckedFile::MakeReplacementPaths(&fs, "/projects/demo.ptt.bak",
                                                temporary, backup));
}
