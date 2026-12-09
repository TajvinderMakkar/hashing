#include <gtest/gtest.h>

#include <algorithm>

#include "hashvault/text.h"
#include "hashvault/walker.h"
#include "hashvault/win.h"
#include "test_util.h"

TEST(Glob, Basics) {
  EXPECT_TRUE(hv::glob_match("*.txt", "a/b/c.TXT"));            // no '/' -> name only, case-insensitive
  EXPECT_FALSE(hv::glob_match("*.txt", "a/b/c.txt.bak"));
  EXPECT_TRUE(hv::glob_match("a?c", "abc"));
  EXPECT_FALSE(hv::glob_match("a?c", "ac"));
  EXPECT_TRUE(hv::glob_match("src/*.cpp", "src/main.cpp"));
  EXPECT_FALSE(hv::glob_match("src/*.cpp", "src/x/main.cpp"));  // '*' does not cross '/'
  EXPECT_TRUE(hv::glob_match("src/**/*.cpp", "src/x/y/main.cpp"));
  EXPECT_TRUE(hv::glob_match("src/**/*.cpp", "src/main.cpp"));
  EXPECT_TRUE(hv::glob_match("**", "anything/at/all"));
  EXPECT_TRUE(hv::glob_match("node_modules", "a/node_modules"));
  EXPECT_TRUE(hv::glob_match("a/**/b/*.x", "a/1/2/b/f.x"));
  EXPECT_FALSE(hv::glob_match("a/**/b/*.x", "a/1/2/b/c/f.x"));
  EXPECT_TRUE(hv::glob_match("**/*.LOG", "deep/er/file.log"));
  EXPECT_FALSE(hv::glob_match("x/*", "x/a/b"));
  // Pathological pattern stays fast (memoized).
  EXPECT_FALSE(hv::glob_match("src/*a*a*a*a*a*a*a*a*a*b", "src/" + std::string(200, 'a')));
}

namespace {
std::vector<std::string> rels(const std::vector<std::filesystem::path>& inputs, const hv::WalkOptions& o,
                              std::vector<hv::WalkProblem>* problems = nullptr) {
  std::vector<std::string> out;
  hv::walk(inputs, o, nullptr, [&](hv::WalkEntry&& e) { out.push_back(e.relative); },
           [&](hv::WalkProblem&& p) {
             if (problems) problems->push_back(std::move(p));
           });
  std::sort(out.begin(), out.end());
  return out;
}
}  // namespace

class WalkerTree : public ::testing::Test {
 protected:
  void SetUp() override {
    hvtest::write_file(t / L"a.txt", "a");
    std::filesystem::create_directories(t / L"sub/deeper");
    std::filesystem::create_directories(t / L"skip");
    hvtest::write_file(t / L"sub/b.cpp", "b");
    hvtest::write_file(t / L"sub/deeper/c.txt", "cc");
    hvtest::write_file(t / L"skip/d.txt", "d");
    hvtest::write_file(t / L"स्वागत.txt", "welcome");
    hvtest::write_file(t / L"hidden.txt", "h");
    ::SetFileAttributesW(hv::to_extended_path(t / L"hidden.txt").c_str(), FILE_ATTRIBUTE_HIDDEN);
  }
  hvtest::TempDir t;
};

TEST_F(WalkerTree, RecursiveDefaultsSkipHidden) {
  const auto r = rels({t.path()}, {});
  const std::vector<std::string> want = {"a.txt", "skip/d.txt", "sub/b.cpp", "sub/deeper/c.txt",
                                         "\xE0\xA4\xB8\xE0\xA5\x8D\xE0\xA4\xB5\xE0\xA4\xBE\xE0\xA4\x97\xE0\xA4\xA4.txt"};
  EXPECT_EQ(r, want);
}

TEST_F(WalkerTree, IncludeExcludeAndHidden) {
  hv::WalkOptions o;
  o.include = {"*.txt"};
  o.exclude = {"skip"};
  o.include_hidden = true;
  const auto r = rels({t.path()}, o);
  EXPECT_EQ(std::count(r.begin(), r.end(), "hidden.txt"), 1);
  EXPECT_EQ(std::count(r.begin(), r.end(), "skip/d.txt"), 0);
  EXPECT_EQ(std::count(r.begin(), r.end(), "sub/b.cpp"), 0);
  EXPECT_EQ(std::count(r.begin(), r.end(), "sub/deeper/c.txt"), 1);
}

TEST_F(WalkerTree, NonRecursive) {
  hv::WalkOptions o;
  o.recursive = false;
  const auto r = rels({t.path()}, o);
  EXPECT_EQ(r.size(), 2u);  // a.txt + the Hindi name
}

TEST_F(WalkerTree, FileInputAndSizes) {
  std::vector<hv::WalkEntry> got;
  hv::walk({t / L"sub/deeper/c.txt"}, {}, nullptr, [&](hv::WalkEntry&& e) { got.push_back(std::move(e)); }, [](auto&&) {});
  ASSERT_EQ(got.size(), 1u);
  EXPECT_EQ(got[0].relative, "c.txt");
  EXPECT_EQ(got[0].size, 2u);
  EXPECT_GT(got[0].mtime, 0);
}

TEST_F(WalkerTree, MissingInputIsAProblemNotAnException) {
  std::vector<hv::WalkProblem> problems;
  const auto r = rels({t / L"does-not-exist"}, {}, &problems);
  EXPECT_TRUE(r.empty());
  ASSERT_EQ(problems.size(), 1u);
  EXPECT_FALSE(problems[0].message.empty());
}

TEST_F(WalkerTree, DuplicateInputsAreListedOnce) {
  const auto r = rels({t.path(), t / L"sub"}, {});
  EXPECT_EQ(std::count(r.begin(), r.end(), "sub/b.cpp") + std::count(r.begin(), r.end(), "b.cpp"), 1);
}

TEST(Storage, ClassifiesSystemDrive) {
  wchar_t win[MAX_PATH];
  ::GetWindowsDirectoryW(win, MAX_PATH);
  EXPECT_EQ(hv::volume_root(win).substr(1), L":\\");
  const auto k = hv::classify_storage(win);
  EXPECT_GE(hv::file_concurrency_for(k), 1u);
  EXPECT_NE(std::string(hv::storage_kind_name(k)), "");
  EXPECT_EQ(hv::file_concurrency_for(hv::StorageKind::Rotational), 1u);
}
