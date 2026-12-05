// Native host prototype: bounded dedicated worker; not Atto guest or real engine evidence.
#include <array>
#include <condition_variable>
#include <cstdint>
#include <cstdlib>
#include <iostream>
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

struct Gate {
  std::mutex mu; std::condition_variable cv; bool entered=false, release=false;
  unsigned calls=0;
  static Worker::Result decode(void* data,unsigned lane,int token) noexcept {
    auto& g=*static_cast<Gate*>(data);
    std::unique_lock<std::mutex> lock(g.mu); ++g.calls;
    if(token==10) { g.entered=true; g.cv.notify_all(); g.cv.wait(lock,[&]{return g.release;}); }
    return {token==99?3:0,static_cast<int>(lane)*100+token};
  }
};
static void check(bool ok) { if(!ok) std::abort(); }
static Worker::Phase await(Worker& w,unsigned lane,uint64_t t,Worker::Result& out) {
  for(unsigned n=0;n<1000000;++n) {
    auto p=w.poll(lane,t,out);
    if(p==Worker::Done||p==Worker::Cancelled||p==Worker::Quarantined) return p;
    std::this_thread::yield();
  }
  std::abort();
}
int main() {
  Gate g; Worker w(Gate::decode,&g); uint64_t a=0,b=0,c=99;
  Worker::Result out{-1,-1};
  check(w.submit(0,10,a));
  { std::unique_lock<std::mutex> lock(g.mu); g.cv.wait(lock,[&]{return g.entered;}); }
  check(w.submit(1,20,b)); check(!w.submit(1,21,c)&&c==99);
  check(w.cancel(1,b)); check(w.poll(1,b,out)==Worker::Cancelled&&out.token==-1);
  check(w.submit(1,30,c)&&c!=b); check(!w.cancel(1,b));
  check(w.cancel(0,a)); check(w.poll(0,a,out)==Worker::Cancelling&&out.token==-1);
  check(!w.submit(0,11,b)&&!w.reset_after_retirement(0,a));
  { std::lock_guard<std::mutex> lock(g.mu); g.release=true; } g.cv.notify_all();
  check(await(w,0,a,out)==Worker::Quarantined&&out.token==-1);
  check(!w.submit(0,11,b)); check(w.reset_after_retirement(0,a));
  check(await(w,1,c,out)==Worker::Done&&out.status==0&&out.token==130);
  check(w.submit(0,99,b)&&b!=a); check(!w.cancel(0,a));
  check(await(w,0,b,out)==Worker::Done&&out.status==3&&out.token==130);
  check(!w.submit(0,1,c)); check(w.reset_after_retirement(0,b));
  check(w.submit(0,1,c)); check(await(w,0,c,out)==Worker::Done&&out.token==1);
  { std::lock_guard<std::mutex> lock(g.mu); check(g.calls==4); }
  std::cout<<"ATTO_INFERENCE_WORKER_HOST_PASS\n";
}
