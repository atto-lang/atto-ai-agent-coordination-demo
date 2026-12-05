#ifndef ATTO_INFERENCE_WORKER_H
#define ATTO_INFERENCE_WORKER_H
#include <array>
#include <condition_variable>
#include <cstdint>
#include <limits>
#include <mutex>
#include <thread>

class Worker {
public:
  enum Phase { Empty, Queued, Running, Cancelling, Done, Cancelled, Quarantined };
  struct Result { int status; int token; };
  using Decode = Result(*)(void*, unsigned, int) noexcept;
  Worker(Decode decode, void* data) : decode_(decode), data_(data), thread_([this]{ run(); }) {}
  ~Worker() { { std::lock_guard<std::mutex> lock(mu_); stop_=true; } cv_.notify_all(); thread_.join(); }
  Worker(const Worker&)=delete;
  Worker& operator=(const Worker&)=delete;
  // Lane ownership belongs to the trusted embedding caller. No engine call under mu_.
  bool submit(unsigned lane, int token, uint64_t& ticket) {
    std::lock_guard<std::mutex> lock(mu_);
    if(stop_||lane>=slots_.size()) return false;
    auto& s=slots_[lane];
    if(s.phase!=Empty||s.ticket==std::numeric_limits<uint64_t>::max()) return false;
    ++s.ticket; s.input=token; s.phase=Queued; ticket=s.ticket; cv_.notify_one(); return true;
  }
  bool cancel(unsigned lane, uint64_t ticket) {
    std::lock_guard<std::mutex> lock(mu_);
    if(!match(lane,ticket)) return false;
    auto& s=slots_[lane];
    if(s.phase==Queued) s.phase=Cancelled;
    else if(s.phase==Running) s.phase=Cancelling;
    else return false;
    cv_.notify_all(); return true;
  }
  // Polling does not wait for decode. An in-flight cancellation cannot refund a lane.
  Phase poll(unsigned lane, uint64_t ticket, Result& result) {
    std::lock_guard<std::mutex> lock(mu_);
    if(!match(lane,ticket)) return Empty;
    auto& s=slots_[lane];
    const auto p=s.phase;
    if(p==Done) { result.status=s.result.status; if(s.result.status==0) result.token=s.result.token; s.phase=s.result.status==0?Empty:Quarantined; }
    if(p==Cancelled) s.phase=Empty; // cancelled before engine entry
    return p;
  }
  // Called only after the trusted host has actually retired the old engine context.
  bool reset_after_retirement(unsigned lane, uint64_t ticket) {
    std::lock_guard<std::mutex> lock(mu_);
    if(!match(lane,ticket)||slots_[lane].phase!=Quarantined) return false;
    slots_[lane].phase=Empty; return true;
  }
private:
  struct Slot { Phase phase=Empty; uint64_t ticket=0; int input=0; Result result{}; };
  std::mutex mu_; std::condition_variable cv_; std::array<Slot,2> slots_{};
  unsigned cursor_=0; bool stop_=false; Decode decode_; void* data_; std::thread thread_;
  bool match(unsigned lane,uint64_t ticket) const {
    return lane<slots_.size()&&ticket!=0&&slots_[lane].ticket==ticket;
  }
  bool queued() const { return slots_[0].phase==Queued||slots_[1].phase==Queued; }
  void run() {
    std::unique_lock<std::mutex> lock(mu_);
    for(;;) {
      cv_.wait(lock,[&]{return stop_||queued();});
      if(!queued()&&stop_) return;
      unsigned lane=cursor_;
      if(slots_[lane].phase!=Queued) lane=1-lane;
      cursor_=1-lane;
      auto& s=slots_[lane]; const int token=s.input; s.phase=Running;
      lock.unlock(); const auto result=decode_(data_,lane,token); lock.lock();
      if(s.phase==Cancelling) s.phase=Quarantined; // may have mutated context; no result
      else { s.result=result; s.phase=Done; }
      cv_.notify_all();
    }
  }
};
#endif
