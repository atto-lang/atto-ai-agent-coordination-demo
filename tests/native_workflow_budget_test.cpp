#include "workflow_sqlite.h"
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>
#include <limits>
#include <thread>
#include <atomic>
#define CHECK(x) do { if(!(x)) throw std::runtime_error("failed: " #x); } while(0)
static const char *rev="aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
static const char *digest="bbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbbb";
struct Ctx { bool allow=true,verify=true; std::string amount=""; };
static int auth(void *ptr,const char *act,const char *,const char *,const char *,int64_t,int64_t,const char *,const char *,const char *,const char *,const char *out,const char *) {
 auto &c=*static_cast<Ctx*>(ptr);
 if(!c.allow)return 0;
 if(!strcmp(act,"set_budget")||!strcmp(act,"accept_budgeted_step"))return out&&c.amount==out;
 return 1;
}
static int verify(void *ptr,const char *t,const char *r,const char *v,const char *step,const char *key,const char *d,const char *out,const char *receipt){
 auto &c=*static_cast<Ctx*>(ptr);
 return c.verify&&!strcmp(t,"tenant")&&!strcmp(r,"run")&&!strcmp(v,rev)&&!strcmp(d,digest)&&
 ((!strcmp(step,"a")&&!strcmp(key,"ka")&&!strcmp(out,"not_applied")&&!strcmp(receipt,"ra"))||
 (!strcmp(step,"b")&&!strcmp(key,"kb")&&!strcmp(out,"committed")&&!strcmp(receipt,"rb")));
}
struct Fixture {
 std::string dir; Ctx c; wf_store *s=nullptr; int64_t e=0,v=0;
 explicit Fixture(int64_t capacity) {
  char name[]="/tmp/atto-native-budget-XXXXXX";auto d=mkdtemp(name);CHECK(d);dir=d;
  reopen();CHECK(wf_create_run(s,"tenant","run",rev)==WF_OK);
  CHECK(wf_activate(s,"tenant","run",rev,0,&e,&v)==WF_OK);
  c.amount=std::to_string(capacity);
  CHECK(wf_set_budget(s,"tenant","run",rev,e,v,capacity,&v)==WF_OK);
 }
 void close(){if(s){wf_close(s);s=nullptr;}}
 void reopen(){close();CHECK(wf_open(dir.c_str(),auth,verify,&c,&s)==WF_OK);}
 ~Fixture(){close();std::error_code err;std::filesystem::remove_all(dir,err);}
 void snapshot(int64_t cap,int64_t f,int64_t h,int64_t sp){
  int64_t a,b,c1,d;CHECK(wf_inspect_budget(s,"tenant","run",rev,&a,&b,&c1,&d)==WF_OK);
  CHECK(a==cap&&b==f&&c1==h&&d==sp);
 }
 int reserve(const char *step,const char *msg,const char *key,int64_t amount){
  c.amount=std::to_string(amount);
  return wf_accept_budgeted_step(s,"tenant","run",rev,e,v,step,msg,key,digest,amount,&v);
 }
 int claim(const char *step,const char *key){return wf_claim_dispatch(s,"tenant","run",rev,e,v,step,key,digest,&v);}
 int settle(const char *step,const char *out,const char *receipt){return wf_reconcile(s,"tenant","run",rev,e,v,step,out,receipt,&v);}
};
static void lifecycle(){
 Fixture f(5);f.snapshot(5,5,0,0);
 CHECK(wf_accept_step(f.s,"tenant","run",rev,f.e,f.v,"a","ma","ka",digest,&f.v)==WF_FENCED);
 f.c.amount="1";CHECK(wf_accept_budgeted_step(f.s,"tenant","run",rev,f.e,f.v,"a","ma","ka",digest,2,&f.v)==WF_UNAUTHORIZED);
 CHECK(f.reserve("a","ma","ka",3)==WF_OK);f.snapshot(5,2,3,0);
 CHECK(f.reserve("b","mb","kb",3)==WF_BUDGET_EXHAUSTED);
 CHECK(f.reserve("b","ma","kb",2)==WF_DUPLICATE);f.snapshot(5,2,3,0);
 CHECK(f.claim("a","ka")==WF_OK);f.snapshot(5,2,3,0);
 f.c.verify=false;CHECK(f.settle("a","not_applied","ra")==WF_UNAUTHORIZED);
 f.reopen();f.snapshot(5,2,3,0);f.c.verify=true;
 int64_t olde=f.e,oldv=f.v;CHECK(wf_activate(f.s,"tenant","run",rev,olde,&f.e,&f.v)==WF_OK);
 CHECK(wf_reconcile(f.s,"tenant","run",rev,olde,oldv,"a","not_applied","ra",&oldv)==WF_FENCED);
 CHECK(f.settle("a","not_applied","ra")==WF_OK);f.snapshot(5,5,0,0);
 CHECK(f.settle("a","not_applied","ra")==WF_FENCED);
 CHECK(f.reserve("b","mb","kb",5)==WF_OK);CHECK(f.claim("b","kb")==WF_OK);
 CHECK(f.settle("b","committed","rb")==WF_OK);f.snapshot(5,0,0,5);
 f.reopen();f.snapshot(5,0,0,5);
}
static void maximum(){
 auto max=std::numeric_limits<int64_t>::max();Fixture f(max);
 CHECK(f.reserve("a","ma","ka",max)==WF_OK);f.snapshot(max,0,max,0);
 CHECK(f.reserve("b","mb","kb",1)==WF_BUDGET_EXHAUSTED);
 CHECK(f.claim("a","ka")==WF_OK);CHECK(f.settle("a","not_applied","ra")==WF_OK);
 f.snapshot(max,max,0,0);
}
static void kill_after_claim(){
 Fixture f(3);CHECK(f.reserve("a","ma","ka",3)==WF_OK);f.close();
 pid_t pid=fork();CHECK(pid>=0);
 if(pid==0){try{f.reopen();CHECK(f.claim("a","ka")==WF_OK);kill(getpid(),SIGKILL);}catch(...){_exit(98);} _exit(99);}
 int st=0;CHECK(waitpid(pid,&st,0)==pid&&WIFSIGNALED(st)&&WTERMSIG(st)==SIGKILL);
 f.reopen();f.snapshot(3,0,3,0);
 CHECK(wf_activate(f.s,"tenant","run",rev,f.e,&f.e,&f.v)==WF_OK);
 CHECK(f.claim("a","ka")==WF_FENCED);
 CHECK(f.settle("a","not_applied","ra")==WF_OK);f.snapshot(3,3,0,0);
}
// Real adapter, two independent SQLite connections and one immutable epoch/version.
// Each round deliberately races two distinct budget admissions, then retries the
// losing caller with a fresh version. No receipt callback or database is forged.
static void competing_admissions(){
 for(int round=0;round<32;round++){
  Fixture f(5);Ctx other_ctx;other_ctx.amount="3";f.c.amount="3";
  wf_store *other=nullptr;CHECK(wf_open(f.dir.c_str(),auth,verify,&other_ctx,&other)==WF_OK);
  std::atomic<int> ready{0};int rc1=-1,rc2=-1;int64_t n1=-1,n2=-1;
  const auto epoch=f.e,version=f.v;
  auto gate=[&]{ready.fetch_add(1);while(ready.load()!=2)std::this_thread::yield();};
  std::thread a([&]{gate();rc1=wf_accept_budgeted_step(f.s,"tenant","run",rev,epoch,version,"a","ma","ka",digest,3,&n1);});
  std::thread b([&]{gate();rc2=wf_accept_budgeted_step(other,"tenant","run",rev,epoch,version,"b","mb","kb",digest,3,&n2);});
  a.join();b.join();
  CHECK((rc1==WF_OK&&rc2==WF_FENCED&&n1==version+1)||(rc2==WF_OK&&rc1==WF_FENCED&&n2==version+1));
  f.v=version+1;f.snapshot(5,2,3,0);
  const char *step=rc1==WF_OK?"b":"a",*msg=rc1==WF_OK?"mb":"ma",*key=rc1==WF_OK?"kb":"ka";
  int64_t retry=-1;
  CHECK(wf_accept_budgeted_step(other,"tenant","run",rev,epoch,f.v,step,msg,key,digest,3,&retry)==WF_BUDGET_EXHAUSTED);
  f.snapshot(5,2,3,0);wf_close(other);f.reopen();f.snapshot(5,2,3,0);
 }
 std::cout<<"NATIVE_BUDGET_COMPETING_ADMISSIONS_PASS rounds=32\n";
}
// Settlement and a fresh reservation race at the same version. If the reserve
// observes an exhausted budget first it may be denied; retry after refund must
// succeed. If refund wins, stale reserve must be fenced and likewise retry.
static void refund_admission_race(){
 for(int round=0;round<32;round++){
  Fixture f(5);CHECK(f.reserve("a","ma","ka",5)==WF_OK);CHECK(f.claim("a","ka")==WF_OK);
  Ctx other_ctx;other_ctx.amount="5";wf_store *other=nullptr;
  CHECK(wf_open(f.dir.c_str(),auth,verify,&other_ctx,&other)==WF_OK);
  const auto epoch=f.e,version=f.v;
  std::atomic<int> ready{0};int rr=-1,ar=-1;int64_t rn=-1,an=-1;
  auto gate=[&]{ready.fetch_add(1);while(ready.load()!=2)std::this_thread::yield();};
  std::thread a([&]{gate();rr=wf_reconcile(f.s,"tenant","run",rev,epoch,version,"a","not_applied","ra",&rn);});
  std::thread b([&]{gate();ar=wf_accept_budgeted_step(other,"tenant","run",rev,epoch,version,"b","mb","kb",digest,5,&an);});
  a.join();b.join();
  CHECK(rr==WF_OK&&rn==version+1);
  CHECK(ar==WF_FENCED||ar==WF_BUDGET_EXHAUSTED);
  f.v=rn;f.snapshot(5,5,0,0);
  CHECK(wf_accept_budgeted_step(other,"tenant","run",rev,epoch,f.v,"b","mb","kb",digest,5,&an)==WF_OK);
  CHECK(an==f.v+1);f.v=an;f.snapshot(5,0,5,0);
  CHECK(f.settle("a","not_applied","ra")==WF_FENCED);
  f.snapshot(5,0,5,0);wf_close(other);f.reopen();f.snapshot(5,0,5,0);
 }
 std::cout<<"NATIVE_BUDGET_REFUND_ADMISSION_RACE_PASS rounds=32\n";
}
int main(){try{lifecycle();maximum();kill_after_claim();competing_admissions();refund_admission_race();std::cout<<"NATIVE_WORKFLOW_BUDGET_PASS cases=5\n";}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
