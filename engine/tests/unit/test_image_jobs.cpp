// Image jobs and similarity RPCs end to end: real files, real engine service, real database.
#include <gtest/gtest.h>

#include <fstream>

#include "hashvault/rpc.h"
#include "hashvault/service.h"
#include "hashvault/text.h"
#include "image_test_util.h"
#include "test_util.h"

using json = nlohmann::json;

namespace {

class ImageJobs : public ::testing::Test {
 protected:
  ImageJobs() : svc(hv::ServiceConfig{t / L"data", "test"}, rpc) {}

  json call(const std::string& method, const json& params) {
    bool n = false;
    return rpc.handle_line(json{{"jsonrpc", "2.0"}, {"id", ++id}, {"method", method}, {"params", params}}.dump(), &n);
  }
  json ok(const std::string& method, const json& params) {
    const auto r = call(method, params);
    EXPECT_FALSE(r.contains("error")) << method << ": " << r.dump();
    return r.value("result", json());
  }
  json run(const std::string& kind, const json& params) {
    const auto started = ok("job.start", {{"kind", kind}, {"params", params}});
    const int64_t job = started.at("id").get<int64_t>();
    EXPECT_TRUE(hvtest::wait_until([&] {
      const auto s = ok("job.get", {{"jobId", job}}).at("state").get<std::string>();
      return s == "completed" || s == "failed" || s == "cancelled";
    }));
    return ok("job.get", {{"jobId", job}});
  }
  json items(int64_t job) { return ok("job.results", {{"jobId", job}, {"offset", 0}, {"limit", 1000}}).at("items"); }
  json item_by_name(const json& its, const std::string& name) {
    for (const auto& it : its)
      if (it.at("path").get<std::string>().ends_with(name)) return it;
    ADD_FAILURE() << "no item " << name;
    return json();
  }
  void copy_fixture(const std::string& name, const std::filesystem::path& to) {
    std::filesystem::create_directories(to.parent_path());
    std::filesystem::copy_file(hvtest::image_fixture(name), to, std::filesystem::copy_options::overwrite_existing);
  }
  std::string u8(const std::filesystem::path& p) { return hv::path_to_utf8(p); }
  std::string expected_pixel(const std::string& key) {
    std::ifstream f(hvtest::image_fixture("expected.json"));
    return json::parse(f)[key]["pixelSha256"];
  }

  hvtest::TempDir t;
  hv::RpcServer rpc;
  hv::Service svc;
  int id = 0;
};

}  // namespace

TEST_F(ImageJobs, ImageScanGroupsDuplicatesAndWritesThumbnails) {
  const auto dir = t / L"photos";
  copy_fixture("base.png", dir / L"base.png");
  copy_fixture("base.bmp", dir / L"copies/base.bmp");
  copy_fixture("base_lossless.webp", dir / L"copies/चित्र.webp");  // Unicode name
  copy_fixture("orient_6.png", dir / L"rotated.png");             // same picture after EXIF rotation
  copy_fixture("base_q95.jpg", dir / L"lossy.jpg");               // near duplicate (pHash)
  copy_fixture("pal.gif", dir / L"pal.gif");
  copy_fixture("base_q95.jpg", dir / L"renamed.dat");             // an image without an image extension
  hvtest::write_file(dir / L"notes.txt", "not an image");
  auto broken = hvtest::load_bytes(hvtest::image_fixture("base_q95.jpg"));
  broken.resize(broken.size() / 2);
  hvtest::write_file(dir / L"broken.jpg", std::string(broken.begin(), broken.end()));

  const auto job = run("image_scan", {{"inputs", {u8(dir)}}});
  ASSERT_EQ(job.at("state"), "completed") << job.dump();
  const auto its = items(job.at("id"));
  ASSERT_EQ(its.size(), 7u);  // by extension: notes.txt and renamed.dat are not scanned
  const auto s = job.at("summary").at("images");
  EXPECT_EQ(s.at("analysed"), 6);
  EXPECT_EQ(s.at("skippedByExtension"), 2);
  EXPECT_EQ(s.at("exactGroups"), 1);
  EXPECT_EQ(s.at("exactFiles"), 4);  // png, bmp, webp, rotated png
  EXPECT_EQ(s.at("similarGroups"), 1);
  EXPECT_EQ(s.at("similarFiles"), 5);  // the four above plus the JPEG
  const auto bad = item_by_name(its, "broken.jpg");
  EXPECT_EQ(bad.at("status"), "error");
  EXPECT_NE(bad.at("error").get<std::string>().find("truncated"), std::string::npos) << bad.dump();
  const auto png = ok("job.item", {{"itemId", item_by_name(its, "base.png").at("id")}});
  const auto& img = png.at("detail").at("image");
  EXPECT_EQ(img.at("pixelSha256"), expected_pixel("base"));
  EXPECT_EQ(img.at("format"), "PNG");
  EXPECT_FALSE(png.at("digests").at("sha256").get<std::string>().empty());
  ASSERT_TRUE(img.at("thumbnail").is_string());
  const std::string thumb = img.at("thumbnail");
  EXPECT_TRUE(std::filesystem::exists(t / L"data" / L"thumbs" / hv::utf8_to_wide(thumb.substr(0, 2)) / hv::utf8_to_wide(thumb + ".webp")));

  // Groups through the RPC, both exact and perceptual, with a tighter and a looser threshold.
  const auto exact = ok("similarity.groups", {{"scope", {{"jobId", job.at("id")}}}, {"algorithm", "pixel"}});
  ASSERT_EQ(exact.at("totalGroups"), 1);
  EXPECT_EQ(exact.at("groups")[0].at("size"), 4);
  const auto near = ok("similarity.groups", {{"scope", {{"jobId", job.at("id")}}}, {"algorithm", "phash"}});
  ASSERT_EQ(near.at("totalGroups"), 1);
  EXPECT_EQ(near.at("groups")[0].at("size"), 5);
  const auto zero = ok("similarity.groups", {{"scope", {{"jobId", job.at("id")}}}, {"algorithm", "phash"}, {"maxDistance", 0}});
  ASSERT_EQ(zero.at("totalGroups"), 1);  // identical pHash: the four lossless copies (a q95 JPEG may match too)
  EXPECT_GE(zero.at("groups")[0].at("size"), 4);
  EXPECT_EQ(zero.at("groups")[0].at("maxDistance"), 0);
  EXPECT_TRUE(call("similarity.groups", {{"algorithm", "md5"}}).contains("error"));
  EXPECT_TRUE(call("similarity.groups", {{"algorithm", "phash"}, {"maxDistance", 65}}).contains("error"));

  // Content detection picks up the renamed JPEG and skips the text file.
  const auto job2 = run("image_scan", {{"inputs", {u8(dir)}}, {"detectByContent", true}, {"thumbnails", false}});
  ASSERT_EQ(job2.at("state"), "completed");
  EXPECT_EQ(job2.at("summary").at("images").at("nonImages"), 1);
  const auto its2 = items(job2.at("id"));
  EXPECT_EQ(item_by_name(its2, "renamed.dat").at("status"), "ok");

  // CSV export carries the image analysis next to the file hashes.
  const auto csv_path = t / L"images.csv";
  ok("export.write", {{"jobId", job.at("id")}, {"format", "csv"}, {"path", u8(csv_path)}});
  const std::string csv = hvtest::read_file(csv_path);
  const auto header = csv.substr(3, csv.find("\r\n") - 3);  // after the BOM
  EXPECT_NE(header.find(",image_format,image_width,image_height,pixel_sha256,metadata_sha256,ahash,dhash,phash,whash,pdq,"
                        "pdq_quality,image_error"),
            std::string::npos)
      << header;
  const auto row_of = [&](const std::string& name) {
    const auto at = csv.find(name + ",");
    EXPECT_NE(at, std::string::npos) << name;
    const auto start = csv.rfind("\r\n", at) + 2;
    return csv.substr(start, csv.find("\r\n", at) - start);
  };
  const auto png_row = row_of("base.png");
  const auto& p = img.at("perceptual");
  EXPECT_NE(png_row.find(",PNG," + img.at("width").dump() + "," + img.at("height").dump() + "," + expected_pixel("base") + ","),
            std::string::npos)
      << png_row;
  for (const char* k : {"ahash", "dhash", "phash", "whash", "pdq"})
    EXPECT_NE(png_row.find("," + p.at(k).get<std::string>() + ","), std::string::npos) << k << ": " << png_row;
  const auto bad_row = row_of("broken.jpg");
  EXPECT_NE(bad_row.find("truncated"), std::string::npos) << bad_row;
}

TEST_F(ImageJobs, FileHashImageOption) {
  const auto dir = t / L"mixed";
  copy_fixture("base_exif.png", dir / L"camera.png");
  hvtest::write_file(dir / L"readme.txt", "text");
  const auto job = run("file_hash", {{"inputs", {u8(dir)}}, {"algorithms", {"sha256"}},
                                     {"image", {{"pixel", true}, {"metadata", true}, {"perceptual", false}}}});
  ASSERT_EQ(job.at("state"), "completed");
  EXPECT_EQ(job.at("summary").at("images").at("analysed"), 1);
  const auto its = items(job.at("id"));
  const auto png = ok("job.item", {{"itemId", item_by_name(its, "camera.png").at("id")}});
  const auto& img = png.at("detail").at("image");
  EXPECT_EQ(img.at("pixelSha256"), expected_pixel("base"));
  EXPECT_TRUE(img.at("metadataSha256").is_string());
  EXPECT_EQ(img.at("exif").at("model"), "Fixture Cam");
  EXPECT_FALSE(img.contains("perceptual"));
  const auto txt = ok("job.item", {{"itemId", item_by_name(its, "readme.txt").at("id")}});
  EXPECT_FALSE(txt.at("detail").is_object() && txt.at("detail").contains("image"));

  // Image-only job (no cryptographic algorithm) is valid.
  const auto only = run("file_hash", {{"inputs", {u8(dir / L"camera.png")}}, {"algorithms", json::array()},
                                      {"image", {{"perceptual", true}}}});
  ASSERT_EQ(only.at("state"), "completed") << only.dump();
  EXPECT_TRUE(call("job.validate", {{"kind", "file_hash"}, {"params", {{"inputs", {"C:\\x"}}, {"algorithms", json::array()}}}}).contains("error"));
  EXPECT_TRUE(call("job.validate", {{"kind", "file_hash"}, {"params", {{"inputs", {"C:\\x"}}, {"image", "yes"}}}}).contains("error"));
}

TEST_F(ImageJobs, CompareTwoImages) {
  copy_fixture("base.png", t / L"a.png");
  copy_fixture("base.bmp", t / L"b.bmp");
  copy_fixture("base_q95.jpg", t / L"c.jpg");
  const auto same = run("compare", {{"a", u8(t / L"a.png")}, {"b", u8(t / L"b.bmp")}});
  ASSERT_EQ(same.at("state"), "completed");
  auto it = items(same.at("id"))[0];
  EXPECT_EQ(it.at("status"), "mismatch");  // different bytes...
  auto detail = ok("job.item", {{"itemId", it.at("id")}}).at("detail");
  EXPECT_TRUE(detail.at("image").at("pixelEqual").get<bool>());  // ...same picture
  EXPECT_EQ(detail.at("image").at("distances").at("phash"), 0);
  EXPECT_EQ(detail.at("image").at("distances").at("pdq"), 0);

  const auto lossy = run("compare", {{"a", u8(t / L"a.png")}, {"b", u8(t / L"c.jpg")}});
  detail = ok("job.item", {{"itemId", items(lossy.at("id"))[0].at("id")}}).at("detail");
  EXPECT_FALSE(detail.at("image").at("pixelEqual").get<bool>());
  EXPECT_LE(detail.at("image").at("distances").at("phash").get<int>(), 6);
  EXPECT_EQ(detail.at("image").at("thresholds").at("phash"), 10);
}

TEST_F(ImageJobs, SimilarityQuery) {
  const auto dir = t / L"set";
  copy_fixture("base.png", dir / L"one.png");
  copy_fixture("base_q95.jpg", dir / L"two.jpg");
  copy_fixture("pal.png", dir / L"other.png");
  const auto job = run("image_scan", {{"inputs", {u8(dir)}}});
  ASSERT_EQ(job.at("state"), "completed");
  const auto its = items(job.at("id"));
  const int64_t one = item_by_name(its, "one.png").at("id");

  // By result item: the JPEG is similar, the palette image is not, the query itself is excluded.
  auto q = ok("similarity.query", {{"itemId", one}, {"algorithm", "phash"}});
  ASSERT_EQ(q.at("hits").size(), 1u);
  EXPECT_TRUE(q.at("hits")[0].at("path").get<std::string>().ends_with("two.jpg"));
  EXPECT_EQ(q.at("searched"), 3);

  // By a file that was never scanned (here: the same picture in another format).
  copy_fixture("base_lossless.webp", t / L"probe.webp");
  q = ok("similarity.query", {{"path", u8(t / L"probe.webp")}, {"algorithm", "pixel"}});
  ASSERT_EQ(q.at("hits").size(), 1u);
  EXPECT_TRUE(q.at("hits")[0].at("path").get<std::string>().ends_with("one.png"));
  EXPECT_EQ(q.at("query").at("image").at("format"), "WebP");

  // By hash value.
  const auto detail = ok("job.item", {{"itemId", one}}).at("detail").at("image");
  q = ok("similarity.query", {{"hash", detail.at("perceptual").at("pdq")}, {"algorithm", "pdq"}});
  EXPECT_EQ(q.at("found"), 2);  // one.png itself (distance 0) and the JPEG
  EXPECT_EQ(q.at("hits")[0].at("distance"), 0);
  EXPECT_TRUE(call("similarity.query", {{"hash", "abc"}, {"algorithm", "phash"}}).contains("error"));
  EXPECT_TRUE(call("similarity.query", {{"algorithm", "phash"}}).contains("error"));

  // Deleting the job removes its images from the index.
  ok("job.delete", {{"jobId", job.at("id")}});
  q = ok("similarity.groups", {{"algorithm", "pixel"}});
  EXPECT_EQ(q.at("images"), 0);
}
