// Independent native-host enumerator; not a compiled Atto guest or GPU test.
#include <array>
#include <cstdint>
#include <iostream>
#include <set>
#include <vector>
#include <stdexcept>

enum Phase { Empty, Ready, Running, Cancelling, Done, Cancelled, Wiped };
struct Slot { int epoch=0; Phase phase=Empty; bool dirty=false, visible=false; };
struct State { int model=0; std::array<Slot,2> slots{}; }; // loaded, retiring, unloaded
static uint32_t pack(const State& s) {
  uint32_t k=s.model;
  for (const auto& x:s.slots) k=k*84+(((x.epoch*7+x.phase)*2+x.dirty)*2+x.visible);
  return k;
}
static void check(const State& s) {
  for(const auto& x:s.slots) {
    if(x.epoch<0||x.epoch>2|| (x.phase==Empty&&x.dirty) || (x.visible&&x.phase!=Done) || (s.model==2&&x.phase!=Empty)) throw std::logic_error("invariant");
  }
}
int main() {
  std::vector<State> q(1); std::set<uint32_t> seen{pack(q[0])};
  uint64_t transitions=0,changed=0,reads=0;
  for(size_t j=0;j<q.size();++j) {
    const auto s=q[j]; check(s);
    auto visit=[&](const State& t) { ++transitions;check(t);auto k=pack(t);changed+=(k!=pack(s));if(seen.insert(k).second)q.push_back(t); };
    auto t=s;if(s.model==0)t.model=1;visit(t);
    t=s;if(s.model==1&&s.slots[0].phase==Empty&&s.slots[1].phase==Empty)t.model=2;visit(t);
    for(int i=0;i<2;++i)for(int epoch=0;epoch<=2;++epoch)for(int op=0;op<8;++op)for(int caller=0;caller<2;++caller) {
      t=s; const auto x=s.slots[i];auto& y=t.slots[i];
      if(caller==i&&epoch==x.epoch) {
        switch(op) {
          case 0: if(s.model==0&&x.phase==Empty&&x.epoch<2)y={x.epoch+1,Ready,false,false};break;
          case 1: if(s.model==0&&x.phase==Ready)y={x.epoch,Running,true,false};break;
          case 2: if(x.phase==Ready||x.phase==Done)y={x.epoch,Cancelled,x.dirty,false};else if(x.phase==Running)y.phase=Cancelling;break;
          case 3: if(x.phase==Running)y.phase=Done;else if(x.phase==Cancelling)y.phase=Cancelled;break;
          case 4: if((x.phase==Done||x.phase==Cancelled)&&x.dirty)y={x.epoch,Wiped,false,false};break;
          case 5: if(!x.dirty&&(x.phase==Ready||x.phase==Wiped||x.phase==Cancelled||x.phase==Done))y={x.epoch,Empty,false,false};break;
          case 6: if(x.phase==Done)y.visible=true;break;
          case 7: reads+=(x.phase==Done&&x.visible);break;
        }
      }
      visit(t);
    }
  }
  std::cout<<seen.size()<<" "<<transitions<<" "<<changed<<" "<<reads<<"\n";
  return seen.size()==731&&transitions==71638&&changed==2498&&reads==152?0:1;
}
