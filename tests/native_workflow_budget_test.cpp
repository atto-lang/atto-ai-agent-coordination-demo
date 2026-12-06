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
int main(){try{lifecycle();maximum();kill_after_claim();std::cout<<"NATIVE_WORKFLOW_BUDGET_PASS cases=3\n";}catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
