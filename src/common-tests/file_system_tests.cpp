// SPDX-FileCopyrightText: 2019-2024 Connor McLaughlin <stenzek@gmail.com>
// SPDX-License-Identifier: (GPL-3.0 OR CC-BY-NC-ND-4.0)

#include "common/error.h"
#include "common/file_system.h"

#include <gtest/gtest.h>

#include <cstring>
#include <filesystem>
#include <fstream>
#include <random>
#include <string>

#ifdef _WIN32
#include "common/windows_headers.h"
#endif

#ifdef _WIN32

TEST(FileSystem, GetWin32Path)
{
  ASSERT_EQ(FileSystem::GetWin32Path("test.txt"), L"test.txt");
  ASSERT_EQ(FileSystem::GetWin32Path("D:\\test.txt"), L"\\\\?\\D:\\test.txt");
  ASSERT_EQ(FileSystem::GetWin32Path("C:\\foo"), L"\\\\?\\C:\\foo");
  ASSERT_EQ(FileSystem::GetWin32Path("C:\\foo\\bar\\..\\baz"), L"\\\\?\\C:\\foo\\baz");
  ASSERT_EQ(FileSystem::GetWin32Path("\\\\foo\\bar\\baz"), L"\\\\?\\UNC\\foo\\bar\\baz");
  ASSERT_EQ(FileSystem::GetWin32Path("\\\\foo\\bar\\baz\\sub\\.."), L"\\\\?\\UNC\\foo\\bar\\baz");
  ASSERT_EQ(FileSystem::GetWin32Path("ŻąłóРстуぬねのはen🍪⟑η∏☉ⴤℹ︎∩₲ ₱⟑♰⫳🐱"), L"ŻąłóРстуぬねのはen🍪⟑η∏☉ⴤℹ︎∩₲ ₱⟑♰⫳🐱");
  ASSERT_EQ(FileSystem::GetWin32Path("C:\\ŻąłóРстуぬねのはen🍪⟑η∏☉ⴤℹ︎∩₲ ₱⟑♰⫳🐱"),
            L"\\\\?\\C:\\ŻąłóРстуぬねのはen🍪⟑η∏☉ⴤℹ︎∩₲ ₱⟑♰⫳🐱");
  ASSERT_EQ(FileSystem::GetWin32Path("\\\\foo\\bar\\ŻąłóРстуぬねのはen🍪⟑η∏☉ⴤℹ︎∩₲ ₱⟑♰⫳🐱"),
            L"\\\\?\\UNC\\foo\\bar\\ŻąłóРстуぬねのはen🍪⟑η∏☉ⴤℹ︎∩₲ ₱⟑♰⫳🐱");
  ASSERT_EQ(FileSystem::GetWin32Path("C:\\ŻąłóРстуぬね\\のはen🍪\\⟑η∏☉ⴤ\\..\\ℹ︎∩₲ ₱⟑♰⫳🐱"),
            L"\\\\?\\C:\\ŻąłóРстуぬね\\のはen🍪\\ℹ︎∩₲ ₱⟑♰⫳🐱");
  ASSERT_EQ(FileSystem::GetWin32Path("\\\\foo\\bar\\ŻąłóРстуぬねのはen🍪\\⟑η∏☉ⴤ\\..\\ℹ︎∩₲ ₱⟑♰⫳🐱"),
            L"\\\\?\\UNC\\foo\\bar\\ŻąłóРстуぬねのはen🍪\\ℹ︎∩₲ ₱⟑♰⫳🐱");
}

#endif

namespace {

// A fresh directory per test, removed afterwards. The name is unique, so concurrent runs never share or delete each
// other's directory.
class AtomicRenamedFileTest : public ::testing::Test
{
protected:
  void SetUp() override
  {
    const ::testing::TestInfo* info = ::testing::UnitTest::GetInstance()->current_test_info();
    std::random_device random;
    for (;;)
    {
      m_dir = std::filesystem::temp_directory_path() /
              (std::string("arcadeduck-atomic-") + info->name() + "-" + std::to_string(random()));
      std::error_code ec;
      if (std::filesystem::create_directory(m_dir, ec))
        break;
      ASSERT_FALSE(ec) << "cannot create " << m_dir.string() << ": " << ec.message();
    }
    m_dest = (m_dir / "dest.bin").string();
  }

  void TearDown() override
  {
#ifdef _WIN32
    SetFileAttributesW(FileSystem::GetWin32Path(m_dest).c_str(), FILE_ATTRIBUTE_NORMAL);
#endif
    std::error_code ec;
    std::filesystem::remove_all(m_dir, ec);
  }

  static bool WriteTestFile(const std::string& path, const std::string& contents)
  {
    std::ofstream out(path, std::ios::binary);
    out << contents;
    out.close();
    return !out.fail();
  }

  bool WriteDest(const std::string& contents) { return WriteTestFile(m_dest, contents); }

  std::string ReadDest() const
  {
    const std::optional<std::string> contents = FileSystem::ReadFileToString(m_dest.c_str());
    return contents.value_or(std::string("<unreadable>"));
  }

  // Every file in the directory other than the destination is a leftover temporary file.
  size_t CountOtherFiles() const
  {
    size_t count = 0;
    for (const auto& entry : std::filesystem::directory_iterator(m_dir))
      count += (entry.path().filename() != "dest.bin");
    return count;
  }

  std::filesystem::path m_dir;
  std::string m_dest;
};

} // namespace

TEST_F(AtomicRenamedFileTest, WriteReplacesDestination)
{
  ASSERT_TRUE(WriteDest("old contents"));
  Error error;
  ASSERT_TRUE(FileSystem::WriteAtomicRenamedFile(m_dest, "new", 3, &error)) << error.GetDescription();
  EXPECT_EQ(ReadDest(), "new");
  EXPECT_EQ(CountOtherFiles(), 0u);
}

TEST_F(AtomicRenamedFileTest, WriteCreatesDestination)
{
  Error error;
  ASSERT_TRUE(FileSystem::WriteAtomicRenamedFile(m_dest, "new", 3, &error)) << error.GetDescription();
  EXPECT_EQ(ReadDest(), "new");
  EXPECT_EQ(CountOtherFiles(), 0u);
}

TEST_F(AtomicRenamedFileTest, WriteFailsWhenDestinationCannotBeReplaced)
{
  // A non-empty directory cannot be replaced by a file on any platform.
  std::filesystem::create_directories(m_dest);
  ASSERT_TRUE(WriteTestFile((std::filesystem::path(m_dest) / "keep.txt").string(), "keep"));

  Error error;
  EXPECT_FALSE(FileSystem::WriteAtomicRenamedFile(m_dest, "new", 3, &error));
  EXPECT_TRUE(error.IsValid());
  EXPECT_TRUE(std::filesystem::is_directory(m_dest));
  EXPECT_EQ(CountOtherFiles(), 0u);
}

TEST_F(AtomicRenamedFileTest, CommitReportsResult)
{
  ASSERT_TRUE(WriteDest("old contents"));
  Error error;
  FileSystem::AtomicRenamedFile fp = FileSystem::CreateAtomicRenamedFile(m_dest, "wb", &error);
  ASSERT_TRUE(fp) << error.GetDescription();
  ASSERT_EQ(std::fwrite("new", 1, 3, fp.get()), 3u);
  EXPECT_EQ(ReadDest(), "old contents");
  ASSERT_TRUE(FileSystem::CommitAtomicRenamedFile(fp, &error)) << error.GetDescription();
  EXPECT_FALSE(fp);
  EXPECT_EQ(ReadDest(), "new");
  EXPECT_EQ(CountOtherFiles(), 0u);

  // A second commit has no file.
  EXPECT_FALSE(FileSystem::CommitAtomicRenamedFile(fp, &error));
}

TEST_F(AtomicRenamedFileTest, DiscardKeepsDestination)
{
  ASSERT_TRUE(WriteDest("old contents"));
  {
    FileSystem::AtomicRenamedFile fp = FileSystem::CreateAtomicRenamedFile(m_dest, "wb");
    ASSERT_TRUE(fp);
    ASSERT_EQ(std::fwrite("new", 1, 3, fp.get()), 3u);
    FileSystem::DiscardAtomicRenamedFile(fp);
  }
  EXPECT_EQ(ReadDest(), "old contents");
  EXPECT_EQ(CountOtherFiles(), 0u);

  FileSystem::AtomicRenamedFile fp = FileSystem::CreateAtomicRenamedFile(m_dest, "wb");
  ASSERT_TRUE(fp);
  FileSystem::DiscardAtomicRenamedFile(fp);
  Error error;
  EXPECT_FALSE(FileSystem::CommitAtomicRenamedFile(fp, &error));
  EXPECT_EQ(ReadDest(), "old contents");
  EXPECT_EQ(CountOtherFiles(), 0u);
}

TEST_F(AtomicRenamedFileTest, ReleaseWithoutCommitCleansUpOnFailure)
{
  std::filesystem::create_directories(m_dest);
  ASSERT_TRUE(WriteTestFile((std::filesystem::path(m_dest) / "keep.txt").string(), "keep"));
  {
    FileSystem::AtomicRenamedFile fp = FileSystem::CreateAtomicRenamedFile(m_dest, "wb");
    ASSERT_TRUE(fp);
    ASSERT_EQ(std::fwrite("new", 1, 3, fp.get()), 3u);
  }
  EXPECT_TRUE(std::filesystem::is_directory(m_dest));
  EXPECT_EQ(CountOtherFiles(), 0u);
}

#ifdef _WIN32

TEST_F(AtomicRenamedFileTest, WriteFailsOnReadOnlyDestination)
{
  ASSERT_TRUE(WriteDest("old contents"));
  ASSERT_TRUE(SetFileAttributesW(FileSystem::GetWin32Path(m_dest).c_str(), FILE_ATTRIBUTE_READONLY));

  Error error;
  EXPECT_FALSE(FileSystem::WriteAtomicRenamedFile(m_dest, "new", 3, &error));
  EXPECT_TRUE(error.IsValid());
  EXPECT_EQ(ReadDest(), "old contents");
  EXPECT_EQ(CountOtherFiles(), 0u);

  // Once the file is writable again, the same write succeeds.
  ASSERT_TRUE(SetFileAttributesW(FileSystem::GetWin32Path(m_dest).c_str(), FILE_ATTRIBUTE_NORMAL));
  ASSERT_TRUE(FileSystem::WriteAtomicRenamedFile(m_dest, "new", 3, &error)) << error.GetDescription();
  EXPECT_EQ(ReadDest(), "new");
  EXPECT_EQ(CountOtherFiles(), 0u);
}

TEST_F(AtomicRenamedFileTest, WriteFailsOnLockedDestination)
{
  ASSERT_TRUE(WriteDest("old contents"));

  // Another program holding the file open without delete sharing blocks the replacement.
  const HANDLE handle = CreateFileW(FileSystem::GetWin32Path(m_dest).c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                                    OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  ASSERT_NE(handle, INVALID_HANDLE_VALUE);

  Error error;
  EXPECT_FALSE(FileSystem::WriteAtomicRenamedFile(m_dest, "new", 3, &error));
  EXPECT_TRUE(error.IsValid());
  CloseHandle(handle);

  EXPECT_EQ(ReadDest(), "old contents");
  EXPECT_EQ(CountOtherFiles(), 0u);

  ASSERT_TRUE(FileSystem::WriteAtomicRenamedFile(m_dest, "new", 3, &error)) << error.GetDescription();
  EXPECT_EQ(ReadDest(), "new");
}

#endif
