// Host-only synthetic CPU inference fixture; not Atto guest or pretrained LLM.
// All calls are serialized by the trusted caller. Owner IDs are not credentials.
#include <array>
#include <cstdint>
#include <cstdlib>
#include <iostream>
#include <limits>

namespace {
constexpr int vocabulary=3, max_tokens=8, slots=2;
constexpr int weights[vocabulary][2]={{2,0},{0,2},{-1,-1}};
struct Session {
  uint64_t epoch=0, owner=0;
  int count=0, h0=0, h1=0;
  bool live=false;
};
std::array<Session,slots> sessions{};
Session* lookup(uint64_t owner,uint64_t handle) {
  const uint64_t index=handle&1u, epoch=handle>>1;
  auto& s=sessions[index];
  return owner&&epoch&&s.live&&s.owner==owner&&s.epoch==epoch?&s:nullptr;
}
int predict(const Session& s) {
  int best=0, score=weights[0][0]*s.h0+weights[0][1]*s.h1;
  for(int t=1;t<vocabulary;++t){
    const int next=weights[t][0]*s.h0+weights[t][1]*s.h1;
    if(next>score){best=t;score=next;}
  }
  return best;
}
void check(bool ok){if(!ok)std::abort();}
}
extern "C" int atto_fixture_open(uint64_t owner,uint64_t* out){
  if(!owner||!out)return 1;
  for(unsigned i=0;i<slots;++i){
    auto& s=sessions[i];
    if(s.live||s.epoch==(std::numeric_limits<uint64_t>::max()>>1))continue;
    const auto epoch=s.epoch+1;
    s={epoch,owner,0,0,0,true};
    *out=(epoch<<1)|i;return 0;
  }
  return 2;
}
extern "C" int atto_fixture_step(uint64_t owner,uint64_t handle,int token,int* next){
  auto* s=lookup(owner,handle);
  if(!s||!next||token<0||token>=vocabulary)return 1;
  if(s->count>=max_tokens)return 2;
  Session candidate=*s;
  ++candidate.count;
  candidate.h0+=weights[token][0];candidate.h1+=weights[token][1];
  const int result=predict(candidate);
  *s=candidate;*next=result;return 0;
}
extern "C" int atto_fixture_close(uint64_t owner,uint64_t handle){
  auto* s=lookup(owner,handle);if(!s)return 1;
  const auto epoch=s->epoch;*s={};s->epoch=epoch;return 0;
}
// Enumerate every prompt of length 0..8; compare each incremental step
// with an independent token-count oracle. Fresh session for each prompt.
uint64_t exhaustive(){
  uint64_t checked=0;
  unsigned limit=1;
  for(int length=1;length<=max_tokens;++length){
    limit*=vocabulary;
    for(unsigned code=0;code<limit;++code){
      uint64_t h=0;check(atto_fixture_open(44,&h)==0);
      unsigned digits=code;int counts[vocabulary]={};
      for(int pos=0;pos<length;++pos){
        const int token=digits%vocabulary;digits/=vocabulary;++counts[token];
        const int scores[vocabulary]={4*counts[0]-2*counts[2],4*counts[1]-2*counts[2],2*counts[2]-2*counts[0]-2*counts[1]};
        const int expected=scores[0]>=scores[1]&&scores[0]>=scores[2]?0:scores[1]>=scores[2]?1:2;
        int actual=-1;check(atto_fixture_step(44,h,token,&actual)==0&&actual==expected);
        ++checked;
      }
      check(atto_fixture_close(44,h)==0);
    }
  }
  return checked;
}
int main(){
  uint64_t a=0,b=0,c=999;int next=-1;
  check(atto_fixture_open(0,&c)==1&&c==999);
  check(atto_fixture_open(11,&a)==0&&atto_fixture_open(22,&b)==0&&a!=b);
  check(atto_fixture_open(33,&c)==2&&c==999);
  check(atto_fixture_step(11,a,0,&next)==0&&next==0);
  check(atto_fixture_step(22,b,1,&next)==0&&next==1);
  next=-1;check(atto_fixture_step(22,a,1,&next)==1&&next==-1);
  check(atto_fixture_step(11,a,3,&next)==1&&next==-1);
  check(atto_fixture_step(11,a,1,&next)==0&&next==0); // tie; first token wins
  check(atto_fixture_step(22,b,1,&next)==0&&next==1); // independent context
  for(int i=2;i<max_tokens;++i)check(atto_fixture_step(11,a,0,&next)==0&&next==0);
  next=-1;check(atto_fixture_step(11,a,1,&next)==2&&next==-1);
  check(atto_fixture_close(22,a)==1&&atto_fixture_close(11,a)==0);
  check(atto_fixture_close(11,a)==1);
  check(atto_fixture_open(11,&c)==0&&c!=a);
  check(atto_fixture_step(11,a,0,&next)==1&&next==-1);
  check(atto_fixture_step(11,c,2,&next)==0&&next==2); // clean context
  check(atto_fixture_step(22,b,0,&next)==0&&next==1); // other context retained
  check(atto_fixture_close(11,c)==0&&atto_fixture_close(22,b)==0);
  const auto checked=exhaustive();check(checked==73812);
  std::cout<<"ATTO_TINY_CPU_HOST_PASS "<<checked<<"\n";
}
