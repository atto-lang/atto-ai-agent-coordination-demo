#include "workflow_sqlite.h"
#include <sqlite3.h>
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
struct Ctx { bool allow=true,verify=true; std::string amount="",child="",child_epoch="",child_version=""; };
static int auth(void *ptr,const char *act,const char *,const char *,const char *,int64_t,int64_t,const char *step,const char *,const char *d,const char *msg,const char *out,const char *receipt) {
 auto &c=*static_cast<Ctx*>(ptr);
 if(!c.allow)return 0;
 if(!strcmp(act,"delegate_budget")||!strcmp(act,"retire_unused_budget")||!strcmp(act,"retire_drained_budget"))return step&&d&&msg&&out&&receipt&&c.child==step&&!strcmp(d,rev)&&c.child_epoch==msg&&c.amount==out&&c.child_version==receipt;
 if(!strcmp(act,"set_budget")||!strcmp(act,"accept_budgeted_step"))return out&&c.amount==out;
 return 1;
}
static int verify(void *ptr,const char *t,const char *r,const char *v,const char *step,const char *key,const char *d,const char *out,const char *receipt){
 auto &c=*static_cast<Ctx*>(ptr);
 return c.verify&&!strcmp(t,"tenant")&&(!strcmp(r,"run")||!strcmp(r,"child")||!strcmp(r,"grandchild"))&&!strcmp(v,rev)&&!strcmp(d,digest)&&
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

 // Test-only fault injection from an independent trusted database connection.
 // Never enable these triggers on an operational workflow database.
static void inject(Fixture& f,const char* sql){
 sqlite3* db=nullptr;
 const auto path=f.dir+"/workflow-native.sqlite";
 int rc=sqlite3_open_v2(path.c_str(),&db,SQLITE_OPEN_READWRITE,nullptr);
 if(rc!=SQLITE_OK){if(db)sqlite3_close(db);throw std::runtime_error("inject open");}
 sqlite3_busy_timeout(db,5000);
 char* error=nullptr;
 rc=sqlite3_exec(db,sql,nullptr,nullptr,&error);
 std::string msg=error?error:"";
 sqlite3_free(error);
 int closed=sqlite3_close(db);
 if(rc!=SQLITE_OK||closed!=SQLITE_OK)throw std::runtime_error("inject SQL: "+msg);
}
static void effect_snapshot(Fixture& f,int64_t prepared,int64_t uncertain,int64_t committed,int64_t not_applied,int64_t inbox){
 int64_t e=-1,v=-1,a=-1,b=-1,c=-1,d=-1,i=-1;
 CHECK(wf_inspect(f.s,"tenant","run",rev,&e,&v,&a,&b,&c,&d,&i)==WF_OK);
 CHECK(e==f.e&&v==f.v&&a==prepared&&b==uncertain&&c==committed&&d==not_applied&&i==inbox);
}
static void admission_rollback(){
 const char* triggers[]={
  "CREATE TRIGGER test_abort BEFORE INSERT ON inbox BEGIN SELECT RAISE(ABORT,'test fault'); END",
  "CREATE TRIGGER test_abort BEFORE INSERT ON budget_hold BEGIN SELECT RAISE(ABORT,'test fault'); END",
  "CREATE TRIGGER test_abort BEFORE UPDATE OF version ON workflow BEGIN SELECT RAISE(ABORT,'test fault'); END"
 };
 for(const char* trigger:triggers){
  Fixture f(3);
  inject(f,trigger);
  int64_t v=f.v;
  CHECK(f.reserve("a","ma","ka",2)!=WF_OK);CHECK(f.v==v);
  f.reopen();f.snapshot(3,3,0,0);effect_snapshot(f,0,0,0,0,0);
  inject(f,"DROP TRIGGER test_abort");
  CHECK(f.reserve("a","ma","ka",2)==WF_OK);CHECK(f.v==v+1);
  f.snapshot(3,1,2,0);effect_snapshot(f,1,0,0,0,1);
 }
}
static void reconciliation_rollback(){
 const char* triggers[]={
  "CREATE TRIGGER test_abort BEFORE UPDATE OF state ON inbox BEGIN SELECT RAISE(ABORT,'test fault'); END",
  "CREATE TRIGGER test_abort BEFORE UPDATE OF free ON budget WHEN NEW.free>OLD.free BEGIN SELECT RAISE(ABORT,'test fault'); END",
  "CREATE TRIGGER test_abort BEFORE UPDATE OF version ON workflow BEGIN SELECT RAISE(ABORT,'test fault'); END"
 };
 for(const char* trigger:triggers){
  Fixture f(3);
  CHECK(f.reserve("a","ma","ka",2)==WF_OK);CHECK(f.claim("a","ka")==WF_OK);
  inject(f,trigger);
  int64_t v=f.v;
  CHECK(f.settle("a","not_applied","ra")!=WF_OK);CHECK(f.v==v);
  f.reopen();f.snapshot(3,1,2,0);effect_snapshot(f,0,1,0,0,1);
  inject(f,"DROP TRIGGER test_abort");
  CHECK(f.settle("a","not_applied","ra")==WF_OK);CHECK(f.v==v+1);
  f.snapshot(3,3,0,0);effect_snapshot(f,0,0,0,1,1);
  CHECK(f.settle("a","not_applied","ra")==WF_FENCED);
 }
}
template<class Op> static int race(Fixture& f,Op op){
 f.close();
 int gate[2];CHECK(pipe(gate)==0);
 pid_t children[2];
 for(int i=0;i<2;i++){
  children[i]=fork();CHECK(children[i]>=0);
  if(children[i]==0){
   close(gate[1]);char c;
   if(read(gate[0],&c,1)!=1)_exit(99);
   close(gate[0]);
   try{f.reopen();int rc=op(i);f.close();_exit(rc==WF_OK?0:rc==WF_FENCED?7:98);}
   catch(...){_exit(99);}
  }
 }
 close(gate[0]);CHECK(write(gate[1],"xx",2)==2);close(gate[1]);
 int winner=-1;
 for(int i=0;i<2;i++){
  int st=0;CHECK(waitpid(children[i],&st,0)==children[i]&&WIFEXITED(st));
  int rc=WEXITSTATUS(st);CHECK(rc==0||rc==7);
  if(rc==0){CHECK(winner==-1);winner=i;}
 }
 CHECK(winner!=-1);
 f.reopen();f.v++;
 return winner;
}
static void competing_admission(){
 Fixture f(3);
 int winner=race(f,[&](int i){return i?f.reserve("b","mb","kb",2):f.reserve("a","ma","ka",2);});
 f.snapshot(3,1,2,0);effect_snapshot(f,1,0,0,0,1);
 CHECK((winner?f.reserve("a","ma","ka",2):f.reserve("b","mb","kb",2))==WF_BUDGET_EXHAUSTED);
 f.snapshot(3,1,2,0);effect_snapshot(f,1,0,0,0,1);
}
static void competing_refund(){
 Fixture f(3);
 CHECK(f.reserve("a","ma","ka",2)==WF_OK);CHECK(f.claim("a","ka")==WF_OK);
 race(f,[&](int){return f.settle("a","not_applied","ra");});
 f.snapshot(3,3,0,0);effect_snapshot(f,0,0,0,1,1);
 CHECK(f.settle("a","not_applied","ra")==WF_FENCED);
}

static int cancel(Fixture& f){return wf_cancel_prepared_budgeted_step(f.s,"tenant","run",rev,f.e,f.v,"a","ka",digest,&f.v);}
static void cancellation(){
 Fixture f(3);CHECK(f.reserve("a","ma","ka",2)==WF_OK);
 f.c.allow=false;CHECK(cancel(f)==WF_UNAUTHORIZED);f.c.allow=true;
 CHECK(wf_cancel_prepared_budgeted_step(f.s,"tenant","run",rev,f.e,f.v,"a","kb",digest,&f.v)==WF_FENCED);
 f.snapshot(3,1,2,0);
 int64_t olde=f.e,oldv=f.v;CHECK(wf_activate(f.s,"tenant","run",rev,olde,&f.e,&f.v)==WF_OK);
 CHECK(wf_cancel_prepared_budgeted_step(f.s,"tenant","run",rev,olde,oldv,"a","ka",digest,&oldv)==WF_FENCED);
 f.c.verify=false;CHECK(cancel(f)==WF_OK);f.reopen();
 f.snapshot(3,3,0,0);effect_snapshot(f,0,0,0,1,1);
 CHECK(cancel(f)==WF_FENCED);CHECK(f.claim("a","ka")==WF_FENCED);
 CHECK(f.reserve("a","ma","ka",2)==WF_DUPLICATE);
 CHECK(f.reserve("b","mb","kb",3)==WF_OK);f.snapshot(3,0,3,0);
}
static void cancellation_rollback(){
 const char* triggers[]={
  "CREATE TRIGGER test_abort BEFORE UPDATE OF state ON inbox BEGIN SELECT RAISE(ABORT,'test fault'); END",
  "CREATE TRIGGER test_abort BEFORE UPDATE OF free ON budget WHEN NEW.free>OLD.free BEGIN SELECT RAISE(ABORT,'test fault'); END",
  "CREATE TRIGGER test_abort BEFORE UPDATE OF version ON workflow BEGIN SELECT RAISE(ABORT,'test fault'); END"
 };
 for(const char* trigger:triggers){
  Fixture f(3);CHECK(f.reserve("a","ma","ka",2)==WF_OK);
  inject(f,trigger);int64_t old=f.v;
  CHECK(cancel(f)!=WF_OK);CHECK(f.v==old);
  f.reopen();f.snapshot(3,1,2,0);effect_snapshot(f,1,0,0,0,1);
  inject(f,"DROP TRIGGER test_abort");
  CHECK(cancel(f)==WF_OK);f.snapshot(3,3,0,0);effect_snapshot(f,0,0,0,1,1);
 }
}
static void cancel_claim_race(){
 Fixture f(3);CHECK(f.reserve("a","ma","ka",2)==WF_OK);
 int winner=race(f,[&](int i){return i?f.claim("a","ka"):cancel(f);});
 if(winner==0){f.snapshot(3,3,0,0);effect_snapshot(f,0,0,0,1,1);CHECK(f.claim("a","ka")==WF_FENCED);}
 else{f.snapshot(3,1,2,0);effect_snapshot(f,0,1,0,0,1);CHECK(cancel(f)==WF_FENCED);}
}
static void cancel_claimed(){
 Fixture f(3);CHECK(f.reserve("a","ma","ka",3)==WF_OK);CHECK(f.claim("a","ka")==WF_OK);
 f.reopen();CHECK(cancel(f)==WF_FENCED);f.snapshot(3,0,3,0);
 f.c.verify=false;CHECK(f.settle("a","not_applied","ra")==WF_UNAUTHORIZED);
 f.snapshot(3,0,3,0);
}

static void child_snapshot(Fixture& f,const char* child,int64_t cap,int64_t free,int64_t held,int64_t spent){
 int64_t a,b,c,d;
 CHECK(wf_inspect_budget(f.s,"tenant",child,rev,&a,&b,&c,&d)==WF_OK);
 CHECK(a==cap&&b==free&&c==held&&d==spent);
}
static void create_child(Fixture& f,const char* child,int64_t& e,int64_t& v){
 CHECK(wf_create_run(f.s,"tenant",child,rev)==WF_OK);
 CHECK(wf_activate(f.s,"tenant",child,rev,0,&e,&v)==WF_OK);
}
static int delegate(Fixture& f,const char* parent,int64_t pe,int64_t& pv,const char* child,int64_t ce,int64_t& cv,int64_t amount){
 f.c.amount=std::to_string(amount);f.c.child=child;f.c.child_epoch=std::to_string(ce);f.c.child_version=std::to_string(cv);
 return wf_delegate_budget(f.s,"tenant",parent,rev,pe,pv,child,rev,ce,cv,amount,&pv,&cv);
}
static void delegation(){
 Fixture f(5);int64_t ce=0,cv=0,ge=0,gv=0,se=0,sv=0;
 create_child(f,"child",ce,cv);create_child(f,"grandchild",ge,gv);create_child(f,"sibling",se,sv);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,4)==WF_OK);
 f.snapshot(5,1,4,0);child_snapshot(f,"child",4,4,0,0);
 CHECK(delegate(f,"run",f.e,f.v,"sibling",se,sv,2)==WF_BUDGET_EXHAUSTED);
 CHECK(delegate(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_OK);
 child_snapshot(f,"child",4,1,3,0);child_snapshot(f,"grandchild",3,3,0,0);
 CHECK(delegate(f,"grandchild",ge,gv,"child",ce,cv,1)==WF_DUPLICATE);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,1)==WF_DUPLICATE);
 f.reopen();f.snapshot(5,1,4,0);child_snapshot(f,"child",4,1,3,0);child_snapshot(f,"grandchild",3,3,0,0);
 f.c.amount="3";CHECK(wf_accept_budgeted_step(f.s,"tenant","grandchild",rev,ge,gv,"a","ma","ka",digest,3,&gv)==WF_OK);
 child_snapshot(f,"grandchild",3,0,3,0);f.snapshot(5,1,4,0);
 CHECK(wf_cancel_prepared_budgeted_step(f.s,"tenant","grandchild",rev,ge,gv,"a","ka",digest,&gv)==WF_OK);
 child_snapshot(f,"grandchild",3,3,0,0);
}
static void delegation_rollback(){
 Fixture f(3);int64_t ce=0,cv=0;create_child(f,"child",ce,cv);
 const char* triggers[]={
 "CREATE TRIGGER test_abort BEFORE INSERT ON budget_delegation BEGIN SELECT RAISE(ABORT,'test fault'); END",
 "CREATE TRIGGER test_abort BEFORE UPDATE OF version ON workflow WHEN NEW.run='child' BEGIN SELECT RAISE(ABORT,'test fault'); END"
 };
 for(const char* trigger:triggers){
  inject(f,trigger);auto pv=f.v,old=cv;
  CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,2)!=WF_OK);
  CHECK(f.v==pv&&cv==old);f.reopen();f.snapshot(3,3,0,0);
  int64_t a,b,c,d;CHECK(wf_inspect_budget(f.s,"tenant","child",rev,&a,&b,&c,&d)==WF_FENCED);
  inject(f,"DROP TRIGGER test_abort");
 }
 f.c.allow=false;CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,2)==WF_UNAUTHORIZED);f.c.allow=true;
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,2)==WF_OK);
 f.snapshot(3,1,2,0);child_snapshot(f,"child",2,2,0,0);
}

static int retire(Fixture& f,const char* parent,int64_t pe,int64_t& pv,const char* child,int64_t ce,int64_t& cv,int64_t amount){
 f.c.amount=std::to_string(amount);f.c.child=child;f.c.child_epoch=std::to_string(ce);f.c.child_version=std::to_string(cv);
 return wf_retire_unused_budget(f.s,"tenant",parent,rev,pe,pv,child,rev,ce,cv,amount,&pv,&cv);
}
static void retirement(){
 Fixture f(5);int64_t ce=0,cv=0,ge=0,gv=0;
 create_child(f,"child",ce,cv);create_child(f,"grandchild",ge,gv);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,4)==WF_OK);
 CHECK(delegate(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_OK);
 CHECK(retire(f,"run",f.e,f.v,"child",ce,cv,4)==WF_FENCED);
 f.c.amount="3";CHECK(wf_accept_budgeted_step(f.s,"tenant","grandchild",rev,ge,gv,"a","ma","ka",digest,3,&gv)==WF_OK);
 CHECK(retire(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_FENCED);
 CHECK(wf_cancel_prepared_budgeted_step(f.s,"tenant","grandchild",rev,ge,gv,"a","ka",digest,&gv)==WF_OK);
 CHECK(retire(f,"child",ce,cv,"grandchild",ge,gv,2)==WF_FENCED);
 f.c.allow=false;CHECK(retire(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_UNAUTHORIZED);f.c.allow=true;
 CHECK(retire(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_OK);
 child_snapshot(f,"grandchild",0,0,0,0);child_snapshot(f,"child",4,4,0,0);
 CHECK(retire(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_FENCED);
 CHECK(wf_activate(f.s,"tenant","grandchild",rev,ge,&ge,&gv)==WF_FENCED);
 CHECK(retire(f,"run",f.e,f.v,"child",ce,cv,4)==WF_OK);
 f.reopen();f.snapshot(5,5,0,0);child_snapshot(f,"child",0,0,0,0);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,4)==WF_FENCED);
}
static void retire_rollback(){
 Fixture f(3);int64_t ce=0,cv=0;create_child(f,"child",ce,cv);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,3)==WF_OK);
 const char* triggers[]={
 "CREATE TRIGGER test_abort BEFORE UPDATE OF free ON budget WHEN NEW.run='run' BEGIN SELECT RAISE(ABORT,'test fault'); END",
 "CREATE TRIGGER test_abort BEFORE UPDATE OF phase ON workflow WHEN NEW.run='child' BEGIN SELECT RAISE(ABORT,'test fault'); END",
 "CREATE TRIGGER test_abort BEFORE UPDATE OF version ON workflow WHEN NEW.run='run' BEGIN SELECT RAISE(ABORT,'test fault'); END"
 };
 for(const char* trigger:triggers){
  inject(f,trigger);auto pv=f.v,old=cv;
  CHECK(retire(f,"run",f.e,f.v,"child",ce,cv,3)!=WF_OK);
  CHECK(f.v==pv&&cv==old);f.reopen();f.snapshot(3,0,3,0);child_snapshot(f,"child",3,3,0,0);
  inject(f,"DROP TRIGGER test_abort");
 }
 CHECK(retire(f,"run",f.e,f.v,"child",ce,cv,3)==WF_OK);
 f.snapshot(3,3,0,0);child_snapshot(f,"child",0,0,0,0);
}

static int retire_drained(Fixture& f,const char* parent,int64_t pe,int64_t& pv,const char* child,int64_t ce,int64_t& cv,int64_t amount){
 f.c.amount=std::to_string(amount);f.c.child=child;f.c.child_epoch=std::to_string(ce);f.c.child_version=std::to_string(cv);
 return wf_retire_drained_budget(f.s,"tenant",parent,rev,pe,pv,child,rev,ce,cv,amount,&pv,&cv);
}
static void spent_retirement(){
 Fixture f(7);int64_t ce=0,cv=0,ge=0,gv=0;
 create_child(f,"child",ce,cv);create_child(f,"grandchild",ge,gv);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,6)==WF_OK);
 CHECK(delegate(f,"child",ce,cv,"grandchild",ge,gv,4)==WF_OK);
 f.c.amount="2";CHECK(wf_accept_budgeted_step(f.s,"tenant","grandchild",rev,ge,gv,"b","mb","kb",digest,2,&gv)==WF_OK);
 CHECK(retire_drained(f,"child",ce,cv,"grandchild",ge,gv,4)==WF_FENCED);
 CHECK(wf_claim_dispatch(f.s,"tenant","grandchild",rev,ge,gv,"b","kb",digest,&gv)==WF_OK);
 CHECK(retire_drained(f,"child",ce,cv,"grandchild",ge,gv,4)==WF_FENCED);
 CHECK(wf_reconcile(f.s,"tenant","grandchild",rev,ge,gv,"b","committed","rb",&gv)==WF_OK);
 CHECK(wf_finish(f.s,"tenant","grandchild",rev,ge,gv,&gv)==WF_FENCED);
 CHECK(retire(f,"child",ce,cv,"grandchild",ge,gv,4)==WF_FENCED);
 CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,6)==WF_FENCED);
 const char* trigger="CREATE TRIGGER test_abort BEFORE INSERT ON budget_retired_spend BEGIN SELECT RAISE(ABORT,'test fault'); END";
 inject(f,trigger);auto old=cv,oldg=gv;
 CHECK(retire_drained(f,"child",ce,cv,"grandchild",ge,gv,4)!=WF_OK);
 CHECK(cv==old&&gv==oldg);f.reopen();child_snapshot(f,"child",6,2,4,0);child_snapshot(f,"grandchild",4,2,0,2);
 inject(f,"DROP TRIGGER test_abort");
 CHECK(retire_drained(f,"child",ce,cv,"grandchild",ge,gv,4)==WF_OK);
 child_snapshot(f,"grandchild",2,0,0,2);child_snapshot(f,"child",6,4,0,2);
 CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,6)==WF_OK);
 f.reopen();f.snapshot(7,5,0,2);child_snapshot(f,"child",2,0,0,2);
 CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,6)==WF_FENCED);
}
static void finish_with_active_child(){
 Fixture f(5);int64_t ce=0,cv=0;create_child(f,"child",ce,cv);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,2)==WF_OK);
 CHECK(f.reserve("b","mb","kb",2)==WF_OK);CHECK(f.claim("b","kb")==WF_OK);CHECK(f.settle("b","committed","rb")==WF_OK);
 CHECK(wf_finish(f.s,"tenant","run",rev,f.e,f.v,&f.v)==WF_FENCED);
 CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,2)==WF_OK);
 CHECK(wf_finish(f.s,"tenant","run",rev,f.e,f.v,&f.v)==WF_OK);
 f.snapshot(5,3,0,2);
}

 // Two distinct connections/processes, each starts with the same child fence.
 // The original race helper increments the root version unconditionally;
 // these races have different affected runs, so inspect actual versions.
static int64_t observed_version(Fixture& f,const char* run,int64_t epoch){
 int64_t e=-1,v=-1,a,b,c,d,i;
 CHECK(wf_inspect(f.s,"tenant",run,rev,&e,&v,&a,&b,&c,&d,&i)==WF_OK);
 CHECK(e==epoch);return v;
}
static void retirement_admission_race(){
 Fixture f(5);int64_t ce=0,cv=0;create_child(f,"child",ce,cv);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,4)==WF_OK);
 const auto pv=f.v,old=cv;
 int winner=race(f,[&](int i){
  if(!i)return retire_drained(f,"run",f.e,f.v,"child",ce,cv,4);
  f.c.amount="2";return wf_accept_budgeted_step(f.s,"tenant","child",rev,ce,cv,"a","ma","ka",digest,2,&cv);
 });
 f.v=observed_version(f,"run",f.e);cv=observed_version(f,"child",ce);
 CHECK(cv==old+1);
 if(winner==0){
  CHECK(f.v==pv+1);f.snapshot(5,5,0,0);child_snapshot(f,"child",0,0,0,0);
  f.c.amount="2";CHECK(wf_accept_budgeted_step(f.s,"tenant","child",rev,ce,cv,"a","ma","ka",digest,2,&cv)==WF_FENCED);
 }else{
  CHECK(f.v==pv);f.snapshot(5,1,4,0);child_snapshot(f,"child",4,2,2,0);
  CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,4)==WF_FENCED);
  CHECK(wf_cancel_prepared_budgeted_step(f.s,"tenant","child",rev,ce,cv,"a","ka",digest,&cv)==WF_OK);
  CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,4)==WF_OK);
  f.snapshot(5,5,0,0);
 }
}
static void retirement_delegation_race(){
 Fixture f(5);int64_t ce=0,cv=0,ge=0,gv=0;
 create_child(f,"child",ce,cv);create_child(f,"grandchild",ge,gv);
 CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,4)==WF_OK);
 const auto pv=f.v,old=cv,oldg=gv;
 int winner=race(f,[&](int i){
  return i?delegate(f,"child",ce,cv,"grandchild",ge,gv,3):retire_drained(f,"run",f.e,f.v,"child",ce,cv,4);
 });
 f.v=observed_version(f,"run",f.e);cv=observed_version(f,"child",ce);gv=observed_version(f,"grandchild",ge);
 CHECK(cv==old+1);
 if(winner==0){
  CHECK(f.v==pv+1&&gv==oldg);f.snapshot(5,5,0,0);child_snapshot(f,"child",0,0,0,0);
  int64_t a,b,c,d;CHECK(wf_inspect_budget(f.s,"tenant","grandchild",rev,&a,&b,&c,&d)==WF_FENCED);
  CHECK(delegate(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_FENCED);
 }else{
  CHECK(f.v==pv&&gv==oldg+1);f.snapshot(5,1,4,0);child_snapshot(f,"child",4,1,3,0);child_snapshot(f,"grandchild",3,3,0,0);
  CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,4)==WF_FENCED);
  CHECK(retire_drained(f,"child",ce,cv,"grandchild",ge,gv,3)==WF_OK);
  CHECK(retire_drained(f,"run",f.e,f.v,"child",ce,cv,4)==WF_OK);
  f.snapshot(5,5,0,0);
 }
}
static void competing_sibling_delegation(){
 Fixture f(3);int64_t ce=0,cv=0,se=0,sv=0;
 create_child(f,"child",ce,cv);create_child(f,"sibling",se,sv);
 auto pv=f.v,oldc=cv,olds=sv;
 int winner=race(f,[&](int i){return i?delegate(f,"run",f.e,f.v,"sibling",se,sv,2):delegate(f,"run",f.e,f.v,"child",ce,cv,2);});
 CHECK(observed_version(f,"run",f.e)==pv+1);cv=observed_version(f,"child",ce);sv=observed_version(f,"sibling",se);
 CHECK(cv==oldc+(winner==0)&&sv==olds+(winner==1));f.snapshot(3,1,2,0);
 if(winner==0){child_snapshot(f,"child",2,2,0,0);CHECK(delegate(f,"run",f.e,f.v,"sibling",se,sv,2)==WF_BUDGET_EXHAUSTED);}
 else{child_snapshot(f,"sibling",2,2,0,0);CHECK(delegate(f,"run",f.e,f.v,"child",ce,cv,2)==WF_BUDGET_EXHAUSTED);}
 f.snapshot(3,1,2,0);
}
int main(){try{
 lifecycle();maximum();kill_after_claim();
 std::cout<<"NATIVE_WORKFLOW_BUDGET_PASS cases=3\n";
 admission_rollback();reconciliation_rollback();
 for(int i=0;i<16;i++){competing_admission();competing_refund();}
 std::cout<<"NATIVE_WORKFLOW_BUDGET_ATOMICITY_PASS rollback_boundaries=6 races=32\n";
 cancellation();cancellation_rollback();cancel_claimed();
 for(int i=0;i<16;i++)cancel_claim_race();
 std::cout<<"NATIVE_WORKFLOW_CANCEL_PASS rollback_boundaries=3 races=16\n";
 delegation();delegation_rollback();
 std::cout<<"NATIVE_WORKFLOW_DELEGATION_PASS rollback_boundaries=2 depth=2\n";
 retirement();retire_rollback();
 std::cout<<"NATIVE_WORKFLOW_RETIRE_PASS rollback_boundaries=3 depth=2\n";
 spent_retirement();finish_with_active_child();
 std::cout<<"NATIVE_WORKFLOW_SPENT_RETIRE_PASS rollback_boundaries=1 depth=2\n";
 for(int i=0;i<16;i++){retirement_admission_race();retirement_delegation_race();competing_sibling_delegation();}
 std::cout<<"NATIVE_WORKFLOW_HIERARCHY_RACE_PASS races=48\n";
 }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
