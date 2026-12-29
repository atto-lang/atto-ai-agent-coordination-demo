// Native-host composition test. Links the existing llama adapter; stub mode only.
#include "inference-worker.h"
#include "llama_cpu_adapter.h"
#include <chrono>
#include <cstdlib>
#include <iostream>

static void check(bool ok) { if (!ok) std::abort(); }
struct Adapter {
  std::array<uint64_t,2> handles{};
  std::mutex mu; std::condition_variable cv;
  bool hold=false, entered=false, release=false;
  static Worker::Result decode(void* opaque,unsigned lane,int token) noexcept {
    auto& a=*static_cast<Adapter*>(opaque);
    int32_t next=-1;
    const int status=atto_llama_step(lane+1,a.handles[lane],token,&next);
    std::unique_lock<std::mutex> lock(a.mu);
    if(lane==0&&a.hold) {
      a.entered=true; a.cv.notify_all(); a.cv.wait(lock,[&]{return a.release;});
      a.hold=false;
    }
    return {status,next};
  }
};
static Worker::Phase await(Worker& w,unsigned lane,uint64_t ticket,Worker::Result& out) {
  const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(2);
  while(std::chrono::steady_clock::now()<deadline) {
    auto p=w.poll(lane,ticket,out);
    if(p==Worker::Done||p==Worker::Cancelled||p==Worker::Quarantined) return p;
    std::this_thread::yield();
  }
  std::abort();
}
int main() {
  check(atto_llama_load("stub",32)==ATTO_LLAMA_OK);
  Adapter a;
  check(atto_llama_open(1,&a.handles[0])==ATTO_LLAMA_OK);
  check(atto_llama_open(2,&a.handles[1])==ATTO_LLAMA_OK);
  {
    Worker w(Adapter::decode,&a);
    uint64_t x=0,y=0,z=99; Worker::Result out{-1,-1};
    check(w.submit(0,0,x)); check(await(w,0,x,out)==Worker::Done&&out.status==0&&out.token==0);
    check(w.submit(1,1,y)); check(await(w,1,y,out)==Worker::Done&&out.status==0&&out.token==1);
    { std::lock_guard<std::mutex> lock(a.mu); a.hold=true; }
    check(w.submit(0,0,x));
    { std::unique_lock<std::mutex> lock(a.mu); check(a.cv.wait_for(lock,std::chrono::seconds(2),[&]{return a.entered;})); }
    // Adapter already mutated context, but completion has not been published.
    out={-7,-7}; check(w.cancel(0,x));
    check(w.poll(0,x,out)==Worker::Cancelling&&out.status==-7&&out.token==-7);
    check(!w.submit(0,1,z)&&z==99&&!w.reset_after_retirement(0,x));
    check(w.submit(1,1,y));
    { std::lock_guard<std::mutex> lock(a.mu); a.release=true; } a.cv.notify_all();
    check(await(w,0,x,out)==Worker::Quarantined&&out.status==-7&&out.token==-7);
    check(!w.submit(0,1,z)&&z==99);
    const auto stale=a.handles[0];
    check(atto_llama_close(1,stale)==ATTO_LLAMA_OK);
    check(atto_llama_open(1,&a.handles[0])==ATTO_LLAMA_OK&&a.handles[0]!=stale);
    int32_t untouched=-9; check(atto_llama_step(1,stale,0,&untouched)==ATTO_LLAMA_INVALID&&untouched==-9);
    check(w.reset_after_retirement(0,x));
    check(await(w,1,y,out)==Worker::Done&&out.status==0&&out.token==1);
    check(w.submit(0,1,z)&&z!=x); check(!w.cancel(0,x));
    check(await(w,0,z,out)==Worker::Done&&out.status==0&&out.token==1);
    // Stub token 2 deliberately fails after changing context; no retry or token.
    check(w.submit(1,2,y)); out={-7,-7};
    check(await(w,1,y,out)==Worker::Done&&out.status==ATTO_LLAMA_ENGINE&&out.token==-7);
    check(!w.submit(1,0,z)); check(atto_llama_step(2,a.handles[1],0,&untouched)==ATTO_LLAMA_POISONED&&untouched==-9);
    check(atto_llama_close(2,a.handles[1])==ATTO_LLAMA_OK);
    check(w.reset_after_retirement(1,y));
    check(atto_llama_shutdown()==ATTO_LLAMA_CAPACITY);
  }
  check(atto_llama_close(1,a.handles[0])==ATTO_LLAMA_OK);
  check(atto_llama_shutdown()==ATTO_LLAMA_OK);
  std::cout<<"ATTO_WORKER_LLAMA_STUB_COMPOSITION_PASS\n";
}
