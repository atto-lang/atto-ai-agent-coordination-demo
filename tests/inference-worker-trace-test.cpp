// Exhaustive bounded host trace refinement against the synthetic llama adapter.
#include "inference-worker.h"
#include "llama_cpu_adapter.h"
#include <chrono>
#include <cstdlib>
#include <iostream>

static void check(bool ok) { if(!ok) std::abort(); }
struct Context {
  std::array<uint64_t,2> handles{};
  static Worker::Result decode(void* ptr,unsigned lane,int token) noexcept {
    auto& c=*static_cast<Context*>(ptr);
    int32_t next=-1;
    const auto status=atto_llama_step(lane+1,c.handles[lane],token,&next);
    return {status,next};
  }
};
static int consume(Worker& w,unsigned lane,uint64_t ticket) {
  const auto end=std::chrono::steady_clock::now()+std::chrono::seconds(2);
  Worker::Result out{-1,-1};
  while(std::chrono::steady_clock::now()<end) {
    const auto p=w.poll(lane,ticket,out);
    if(p==Worker::Done) { check(out.status==ATTO_LLAMA_OK); return out.token; }
    check(p==Worker::Queued||p==Worker::Running);
    std::this_thread::yield();
  }
  std::abort();
}
int main() {
  check(atto_llama_load("stub",32)==ATTO_LLAMA_OK);
  Context c;
  uint64_t traces=0,steps=0;
  {
    Worker w(Context::decode,&c);
    // Every pair of 3-token binary histories, every order-preserving shuffle.
    for(unsigned a=0;a<8;++a) for(unsigned b=0;b<8;++b) for(unsigned order=0;order<64;++order) {
      unsigned ones=0; for(unsigned j=0;j<6;++j) ones+=(order>>j)&1u;
      if(ones!=3) continue;
      check(atto_llama_open(1,&c.handles[0])==ATTO_LLAMA_OK);
      check(atto_llama_open(2,&c.handles[1])==ATTO_LLAMA_OK);
      const unsigned histories[]={a,b}; unsigned pos[]={0,0},zeros[]={0,0};
      for(unsigned j=0;j<6;++j) {
        const unsigned lane=(order>>j)&1u;
        const unsigned token=(histories[lane]>>pos[lane])&1u;
        ++pos[lane]; zeros[lane]+=token==0;
        uint64_t ticket=0;
        check(w.submit(lane,static_cast<int>(token),ticket));
        // Independent counting oracle: stub logits prefer 0 iff zeros >= ones.
        const int expected=zeros[lane]*2>=pos[lane]?0:1;
        check(consume(w,lane,ticket)==expected); ++steps;
      }
      check(atto_llama_close(1,c.handles[0])==ATTO_LLAMA_OK);
      check(atto_llama_close(2,c.handles[1])==ATTO_LLAMA_OK);
      ++traces;
    }
  }
  check(atto_llama_shutdown()==ATTO_LLAMA_OK);
  check(traces==1280&&steps==7680);
  std::cout<<"ATTO_WORKER_TRACE_PASS "<<traces<<" "<<steps<<"\n";
}
