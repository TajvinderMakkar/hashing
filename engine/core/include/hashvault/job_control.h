#pragma once
// Cooperative pause / resume / cancel shared by every long-running operation.
#include <atomic>
#include <condition_variable>
#include <mutex>

#include "hashvault/error.h"

namespace hv {

class JobControl {
 public:
  void pause() {
    std::lock_guard lk(m_);
    paused_ = true;
  }
  void resume() {
    {
      std::lock_guard lk(m_);
      paused_ = false;
    }
    cv_.notify_all();
  }
  void cancel() {
    {
      std::lock_guard lk(m_);
      cancelled_.store(true);
      paused_ = false;
    }
    cv_.notify_all();
  }
  bool cancelled() const noexcept { return cancelled_.load(std::memory_order_relaxed); }
  bool paused() const {
    std::lock_guard lk(m_);
    return paused_;
  }

  // Called between units of work (e.g. every chunk). Blocks while paused,
  // throws Error(Cancelled) once cancelled.
  void checkpoint() {
    if (cancelled()) throw Error(ErrorCode::Cancelled, "Cancelled");
    std::unique_lock lk(m_);
    cv_.wait(lk, [&] { return !paused_ || cancelled_.load(); });
    if (cancelled_.load()) throw Error(ErrorCode::Cancelled, "Cancelled");
  }

 private:
  mutable std::mutex m_;
  std::condition_variable cv_;
  bool paused_ = false;
  std::atomic<bool> cancelled_{false};
};

}  // namespace hv
