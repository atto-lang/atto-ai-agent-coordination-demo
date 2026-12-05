// Native host prototype: bounded dedicated worker; not Atto guest or real engine evidence.
#include "inference-worker.h"
#include <cstdlib>
#include <iostream>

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
