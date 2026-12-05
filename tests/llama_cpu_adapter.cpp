// Draft CPU-only llama.cpp b6000 adapter. Real engine path requires pinned headers/library.
#include "llama_cpu_adapter.h"
#include <array>
#include <cmath>
#include <cstdint>
#include <mutex>
#include <limits>
#include <utility>
#ifdef ATTO_LLAMA_TEST_STUB
#include <new>
#include <cstring>
struct llama_model_params { int n_gpu_layers; };
struct llama_context_params { unsigned n_ctx,n_batch,n_ubatch,n_seq_max; int n_threads,n_threads_batch; bool offload_kqv,op_offload; };
struct llama_model { bool fail_vocab=false; bool fail_free=false; }; struct llama_vocab {}; using llama_token=int32_t;
struct llama_context { float logits[3]{}; int sum=0; bool fail=false; bool fail_free=false; };
struct llama_batch { llama_token* token; };
static void llama_backend_init(){} static void llama_backend_free(){}
static llama_model_params llama_model_default_params(){return {};}
static llama_context_params llama_context_default_params(){return {};}
static llama_model* llama_model_load_from_file(const char* p,llama_model_params){if(std::strcmp(p,"stub")==0)return new(std::nothrow) llama_model; if(std::strcmp(p,"stub-fail-vocab")==0)return new(std::nothrow) llama_model{true}; if(std::strcmp(p,"stub-fail-free")==0)return new(std::nothrow) llama_model{false,true}; return nullptr;}
static void llama_model_free(llama_model* p){delete p;}
static bool llama_model_has_encoder(const llama_model*){return false;}
static bool llama_model_has_decoder(const llama_model*){return true;}
static bool llama_model_is_recurrent(const llama_model*){return false;}
static const llama_vocab* llama_model_get_vocab(const llama_model* m){if(m->fail_vocab)throw 1;static llama_vocab v;return &v;}
static int llama_vocab_n_tokens(const llama_vocab*){return 3;}
static llama_context* llama_init_from_model(llama_model* m,llama_context_params){auto* c=new(std::nothrow) llama_context;if(c)c->fail_free=m->fail_free;return c;}
static void llama_free(llama_context* c){const bool fail=c->fail_free;delete c;if(fail)throw 1;}
static llama_batch llama_batch_get_one(llama_token* t,int){return {t};}
static int llama_decode(llama_context* c,llama_batch b){c->sum+=*b.token==0?1:-1;if(*b.token==2){c->fail=true;return -2;}c->logits[0]=float(c->sum);c->logits[1]=float(-c->sum);c->logits[2]=-100;return 0;}
static float* llama_get_logits_ith(llama_context* c,int){return c->logits;}
static void llama_synchronize(llama_context*){}
#else
#include <llama.h>
#endif
namespace {
// One trusted engine instance, two isolated contexts. Serialize engine calls.
// Caller identity and pointer validity are the embedding host's responsibility.
std::mutex mu; llama_model* model=nullptr; bool initialized=false, ready=false, terminal=false, uncertain=false;
int vocab_size=0; uint32_t context_limit=0;
struct Slot { llama_context* ctx=nullptr; uint64_t epoch=0,owner=0; uint32_t count=0; bool poisoned=false; };
std::array<Slot,2> slots{};
Slot* lookup(uint64_t owner,uint64_t handle){auto& s=slots[handle&1];return owner&&s.ctx&&s.owner==owner&&s.epoch==(handle>>1)?&s:nullptr;}
template<class F> int locked(F&& f) noexcept {try{std::lock_guard<std::mutex> lock(mu);return f();}catch(...){return 5;}}
}
// status: 0 ok, 1 invalid/state, 2 capacity, 3 engine failure, 4 poisoned, 5 exception.
extern "C" int atto_llama_load(const char* path,uint32_t limit) noexcept {return locked([&]{
  if(uncertain)return 4;
  if(!path||!*path||limit<32||limit>512||initialized||terminal)return 1;
  initialized=true; llama_backend_init();
  auto p=llama_model_default_params();p.n_gpu_layers=0;
  model=llama_model_load_from_file(path,p);
  if(!model)return 3;
  const auto* v=llama_model_get_vocab(model);vocab_size=v?llama_vocab_n_tokens(v):0;
  if(llama_model_has_encoder(model)||!llama_model_has_decoder(model)||llama_model_is_recurrent(model)||vocab_size<1||vocab_size>262144){return 3;}
  context_limit=limit;ready=true;return 0;
});}
extern "C" int atto_llama_open(uint64_t owner,uint64_t* out) noexcept {return locked([&]{
  if(uncertain)return 4;
  if(!ready||terminal||!model||!owner||!out)return 1;
  for(unsigned i=0;i<slots.size();++i){auto& s=slots[i];if(s.ctx||s.epoch==(std::numeric_limits<uint64_t>::max()>>1))continue;
    auto p=llama_context_default_params();p.n_ctx=context_limit;p.n_batch=1;p.n_ubatch=1;p.n_seq_max=1;p.n_threads=1;p.n_threads_batch=1;p.offload_kqv=false;p.op_offload=false;
    llama_context* ctx=nullptr;
    try { ctx=llama_init_from_model(model,p); } catch(...) { uncertain=true;ready=false;return 5; }
    if(!ctx)return 3;
    s={ctx,s.epoch+1,owner,0,false};*out=(s.epoch<<1)|i;return 0;
  }return 2;
});}
extern "C" int atto_llama_step(uint64_t owner,uint64_t handle,int32_t token,int32_t* next) noexcept {return locked([&]{
  if(uncertain)return 4;
  auto* s=lookup(owner,handle);if(!s||!next||token<0||token>=vocab_size)return 1;
  if(s->poisoned)return 4;
  if(s->count>=context_limit)return 2;
  // A failed decode may have modified engine memory. Never retry the same context.
  s->poisoned=true;
  llama_token t=token;const int rc=llama_decode(s->ctx,llama_batch_get_one(&t,1));
  llama_synchronize(s->ctx);if(rc!=0)return 3;
  const float* logits=llama_get_logits_ith(s->ctx,-1);if(!logits)return 3;
  int32_t best=0;for(int32_t i=0;i<vocab_size;++i){if(!std::isfinite(logits[i]))return 3;if(logits[i]>logits[best])best=i;}
  ++s->count;s->poisoned=false;*next=best;return 0;
});}
extern "C" int atto_llama_close(uint64_t owner,uint64_t handle) noexcept {return locked([&]{
  if(uncertain)return 4;
  auto* s=lookup(owner,handle);if(!s)return 1;
  s->poisoned=true;
  // A throwing teardown may already have destroyed the context. Freeze the
  // engine on uncertainty: do not retry, reuse the slot, or unload weights.
  try { llama_synchronize(s->ctx);llama_free(s->ctx); }
  catch(...) { uncertain=true;ready=false;return 5; }
  auto e=s->epoch;*s={};s->epoch=e;return 0;
});}
extern "C" int atto_llama_shutdown() noexcept {return locked([&]{
  if(uncertain)return 4;
  if(!initialized||terminal)return 1;
  for(const auto& s:slots)if(s.ctx)return 2;
  ready=false;terminal=true;if(model){llama_model_free(model);model=nullptr;}llama_backend_free();return 0;
});}
#if defined(ATTO_LLAMA_TEST_STUB) && !defined(ATTO_LLAMA_NO_STUB_MAIN)
#include <cstdlib>
#include <iostream>
#include <thread>
static void check(bool x){if(!x)std::abort();}
int main(){
  uint64_t a=0,b=0,c=99;int32_t v=-1;
  check(atto_llama_open(1,&c)==1&&c==99);check(atto_llama_load("stub",32)==0);
  check(atto_llama_open(1,&a)==0&&atto_llama_open(2,&b)==0);check(atto_llama_open(3,&c)==2&&c==99);
  check(atto_llama_shutdown()==2);check(atto_llama_step(2,a,0,&v)==1&&v==-1);
  std::thread x([&]{int32_t n=-1;for(int i=0;i<32;++i)check(atto_llama_step(1,a,0,&n)==0&&n==0);});
  std::thread y([&]{int32_t n=-1;for(int i=0;i<31;++i)check(atto_llama_step(2,b,1,&n)==0&&n==1);});x.join();y.join();
  check(atto_llama_step(1,a,0,&v)==2&&v==-1);check(atto_llama_step(2,b,2,&v)==3&&v==-1);check(atto_llama_step(2,b,0,&v)==4&&v==-1);
  check(atto_llama_close(1,a)==0&&atto_llama_close(2,b)==0);check(atto_llama_close(1,a)==1);
  check(atto_llama_open(1,&c)==0&&c!=a);check(atto_llama_step(1,a,0,&v)==1&&v==-1);check(atto_llama_step(1,c,1,&v)==0&&v==1);
  check(atto_llama_close(1,c)==0&&atto_llama_shutdown()==0&&atto_llama_load("stub",32)==1);
  std::cout<<"ATTO_LLAMA_STUB_PASS\n";
}
#endif
