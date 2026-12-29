// Real-engine differential smoke: use a trusted, digest-pinned GGUF and valid token IDs.
#include <array>
#include <charconv>
#include <cstdint>
#include <cstring>
#include <iostream>
extern "C" int atto_llama_load(const char*,uint32_t) noexcept;
extern "C" int atto_llama_open(uint64_t,uint64_t*) noexcept;
extern "C" int atto_llama_step(uint64_t,uint64_t,int32_t,int32_t*) noexcept;
extern "C" int atto_llama_close(uint64_t,uint64_t) noexcept;
extern "C" int atto_llama_shutdown() noexcept;
static bool token(const char* s,int32_t& t){const auto* end=s+std::strlen(s);auto r=std::from_chars(s,end,t);return r.ec==std::errc{}&&r.ptr==end&&t>=0;}
int main(int argc,char** argv){
  int32_t t0=-1,t1=-1;
  if(argc!=4||!token(argv[2],t0)||!token(argv[3],t1)||t0==t1)return 64;
  if(atto_llama_load(argv[1],128)!=0)return 1;
  uint64_t a=0,b=0,c=0;int status=0;
  auto open=[&](uint64_t owner,uint64_t& h){return atto_llama_open(owner,&h)==0;};
  auto close=[&](uint64_t owner,uint64_t& h){if(!h)return true;if(atto_llama_close(owner,h)!=0)return false;h=0;return true;};
  auto step=[](uint64_t owner,uint64_t h,int32_t input,int32_t& output){return atto_llama_step(owner,h,input,&output)==0;};
  std::array<int32_t,4> inputs{t0,t1,t0,t1},actual{},replay{};
  if(!open(1,a)||!open(2,b))status=2;
  if(!status){
    for(unsigned i=0;i<inputs.size();++i){int32_t distractor=-1;if(!step(1,a,inputs[i],actual[i])||!step(2,b,inputs[inputs.size()-1-i],distractor)){status=3;break;}}
  }
  const auto stale=a;
  const bool closed_a=close(1,a),closed_b=close(2,b);if(!closed_a||!closed_b)status=4;
  if(!status){
    if(!open(1,c)||c==stale)status=5;
    int32_t untouched=-1;
    if(!status&&(atto_llama_step(1,stale,t0,&untouched)!=1||untouched!=-1))status=6;
    if(!status){for(unsigned i=0;i<inputs.size();++i)if(!step(1,c,inputs[i],replay[i])){status=7;break;}}
    if(!status&&actual!=replay)status=8;
  }
  if(!close(1,c))status=9;
  if(atto_llama_shutdown()!=0)status=10;
  if(!status)std::cout<<"ATTO_LLAMA_REAL_ENGINE_REPLAY_PASS\n";
  return status;
}
