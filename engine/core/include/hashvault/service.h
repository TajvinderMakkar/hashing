#pragma once
// The engine's RPC surface: owns the store and job manager and registers every method.
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "hashvault/jobs.h"
#include "hashvault/rpc.h"
#include "hashvault/store.h"

namespace hv {

struct ServiceConfig {
  std::filesystem::path data_dir;   // %LOCALAPPDATA%\HashVault by default
  std::string version;
};

class Service {
 public:
  Service(const ServiceConfig& cfg, RpcServer& rpc);
  ~Service();

  Store& store() { return *store_; }
  JobManager& jobs() { return *jobs_; }
  std::string actor();  // examiner name from Settings, else the Windows account's display name

 private:
  void register_methods();
  json engine_info();
  json compute_status();
  void apply_compute_settings();
  // Image records of a scope, cached until the store's image rows change.
  std::shared_ptr<const std::vector<ImageRecord>> image_records(const ImageScope& scope);

  ServiceConfig cfg_;
  std::mutex image_cache_m_;
  struct ImageCacheEntry {
    ImageScope scope;
    int64_t version = -1;
    std::shared_ptr<const std::vector<ImageRecord>> recs;
  };
  std::vector<ImageCacheEntry> image_cache_;  // most recent first, at most 4
  RpcServer& rpc_;
  std::unique_ptr<Store> store_;
  std::unique_ptr<JobManager> jobs_;
  int64_t started_ms_;
};

std::filesystem::path default_data_dir();
std::string windows_user_display_name();

}  // namespace hv
