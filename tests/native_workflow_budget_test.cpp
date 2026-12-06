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

static void activation_version_bounds(){
 constexpr int64_t cap=2147483646;
 struct Case {int64_t epoch,version;int status;};
 const Case cases[]={
  {1,cap-2,WF_OK},{1,cap-1,WF_FENCED},{1,cap,WF_FENCED},{1,cap+1,WF_FENCED},
  {1,-1,WF_FENCED},{1,std::numeric_limits<int64_t>::max(),WF_FENCED},
  {cap-2,cap-2,WF_OK},{cap,cap-1,WF_INVALID}
 };
 for(const auto &x:cases){
  Fixture f(5);
  // Negative versions are an out-of-band legacy corruption fixture. Disable
  // only the mirror trigger while constructing it; runtime checks remain live.
  if(x.version<0)inject(f,"DROP TRIGGER recovery_ledger_workflow_update");
  // Trusted test-only fixture positioning; no operational database edits.
  const auto sql="UPDATE workflow SET epoch="+std::to_string(x.epoch)+",version="+std::to_string(x.version);
  inject(f,sql.c_str());f.e=x.epoch;f.v=x.version;
  int64_t e=-77,v=-88;
  CHECK(wf_activate(f.s,"tenant","run",rev,x.epoch,&e,&v)==x.status);
  if(x.status==WF_OK){CHECK(e==x.epoch+1&&v==x.version+1);f.e=e;f.v=v;}
  else CHECK(e==-77&&v==-88);
  f.reopen();f.snapshot(5,5,0,0);effect_snapshot(f,0,0,0,0,0);
  if(x.status==WF_OK){
   e=-77;v=-88;
   CHECK(wf_activate(f.s,"tenant","run",rev,f.e,&e,&v)!=WF_OK);
   CHECK(e==-77&&v==-88);f.reopen();effect_snapshot(f,0,0,0,0,0);
  }
 }
 std::cout<<"NATIVE_ACTIVATION_VERSION_BOUNDS_PASS cases=8\n";
}

 // A legacy database may have INTEGER affinity without storage-class checks.
 // These fixtures deliberately set malformed values via the trusted test connection.
 static std::string counter_bytes(Fixture& f){
  sqlite3* db=nullptr; sqlite3_stmt* stmt=nullptr;
  const auto path=f.dir+"/workflow-native.sqlite";
  int rc=sqlite3_open_v2(path.c_str(),&db,SQLITE_OPEN_READONLY,nullptr);
  if(rc!=SQLITE_OK){if(db)sqlite3_close(db);throw std::runtime_error("counter read open");}
  std::string result;
  rc=sqlite3_prepare_v2(db,"SELECT typeof(epoch)||':'||quote(epoch)||':'||typeof(version)||':'||quote(version) FROM workflow",-1,&stmt,nullptr);
  if(rc==SQLITE_OK && sqlite3_step(stmt)==SQLITE_ROW){const auto* value=sqlite3_column_text(stmt,0);if(value)result=reinterpret_cast<const char*>(value);}
  sqlite3_finalize(stmt);sqlite3_close(db);CHECK(!result.empty());return result;
 }
 static void counter_storage_classes(){
  struct Case {const char* expr;int64_t epoch,version;};
  const Case cases[]={
    {"epoch=1,version=2.5",1,2},
    {"epoch=1,version='2x'",1,2},
    {"epoch=1.5,version=2",1,2},
    {"epoch='1x',version=2",1,2},
    {"epoch=3,version=2",3,2},
    {"epoch=2147483647,version=2",2147483647,2}
  };
  for(const auto& x:cases){
   Fixture f(5);inject(f,"DROP TRIGGER recovery_ledger_workflow_update");const auto sql=std::string("UPDATE workflow SET ")+x.expr;inject(f,sql.c_str());
   const auto original=counter_bytes(f);f.e=x.epoch;f.v=x.version;
   CHECK(f.reserve("a","ma","ka",3)==WF_FENCED);CHECK(f.v==x.version);
   int64_t e=-77,v=-88;
   CHECK(wf_activate(f.s,"tenant","run",rev,x.epoch,&e,&v)!=WF_OK);CHECK(e==-77&&v==-88);
   f.reopen();CHECK(counter_bytes(f)==original);f.snapshot(5,5,0,0);
  }
  // Formerly admitted a reservation at cap-1 and stranded it at cap.
  Fixture f(5);inject(f,"UPDATE workflow SET epoch=1,version=2147483645");
  f.e=1;f.v=2147483645;CHECK(f.reserve("a","ma","ka",3)==WF_FENCED);CHECK(f.v==2147483645);
  f.reopen();f.snapshot(5,5,0,0);effect_snapshot(f,0,0,0,0,0);
  std::cout<<"NATIVE_COUNTER_STORAGE_CLASSES_PASS malformed=6 stranded_admission_denied=1\n";
 }

// Test-only positioning in the existing fixture; all subsequent changes use
// the production API, including actual SQLite commit/reopen and receipt checks.
static void drain_headroom_bounds(){
 constexpr int64_t cap=2147483646;
 for(bool committed:{false,true}){
  Fixture f(5);
  inject(f,"UPDATE workflow SET version=2147483641");f.v=cap-5;
  const char* step=committed?"b":"a",*msg=committed?"mb":"ma",*key=committed?"kb":"ka";
  CHECK(f.reserve(step,msg,key,3)==WF_OK);CHECK(f.v==cap-4);
  f.snapshot(5,2,3,0);effect_snapshot(f,1,0,0,0,1);
  const auto other=committed?"a":"b";
  CHECK(f.reserve(other,committed?"ma":"mb",committed?"ka":"kb",1)==WF_FENCED);
  CHECK(f.v==cap-4);
  int64_t olde=f.e,oldv=f.v;
  CHECK(wf_activate(f.s,"tenant","run",rev,olde,&f.e,&f.v)==WF_OK);CHECK(f.e==olde+1&&f.v==cap-3);
  int64_t e=-77,v=-88;
  CHECK(wf_activate(f.s,"tenant","run",rev,f.e,&e,&v)==WF_FENCED);CHECK(e==-77&&v==-88);
  CHECK(wf_claim_dispatch(f.s,"tenant","run",rev,olde,oldv,step,key,digest,&v)==WF_FENCED);CHECK(v==-88);
  f.reopen();effect_snapshot(f,1,0,0,0,1);
  CHECK(f.claim(step,key)==WF_OK);CHECK(f.v==cap-2);
  CHECK(wf_activate(f.s,"tenant","run",rev,f.e,&e,&v)==WF_FENCED);
  CHECK(f.settle(step,committed?"committed":"not_applied",committed?"rb":"ra")==WF_OK);CHECK(f.v==cap-1);
  f.reopen();f.snapshot(5,committed?2:5,0,committed?3:0);
  effect_snapshot(f,0,0,committed?1:0,committed?0:1,1);
  CHECK(wf_finish(f.s,"tenant","run",rev,f.e,f.v,&v)==(committed?WF_OK:WF_FENCED));
  if(committed){CHECK(v==cap);f.v=v;}else CHECK(v==-88);
  f.reopen();effect_snapshot(f,0,0,committed?1:0,committed?0:1,1);
 }
 // Unbudgeted admissions share the same guard; no budget debit needed.
 {
  Fixture f(5);
  CHECK(wf_create_run(f.s,"tenant","unbudgeted",rev)==WF_OK);
  int64_t e=0,v=0;CHECK(wf_activate(f.s,"tenant","unbudgeted",rev,0,&e,&v)==WF_OK);
  inject(f,"UPDATE workflow SET version=2147483642 WHERE run='unbudgeted'");v=cap-4;
  int64_t n=-88;
  CHECK(wf_accept_step(f.s,"tenant","unbudgeted",rev,e,v,"a","ma","ka",digest,&n)==WF_FENCED);CHECK(n==-88);
  inject(f,"UPDATE workflow SET version=2147483641 WHERE run='unbudgeted'");v=cap-5;
  CHECK(wf_accept_step(f.s,"tenant","unbudgeted",rev,e,v,"a","ma","ka",digest,&n)==WF_OK);CHECK(n==cap-4);
  // Same tenant, different run: its pending effect must not charge this run.
  inject(f,"UPDATE workflow SET version=2147483641 WHERE run='run'");f.v=cap-5;
  CHECK(f.reserve("b","mb","kb",3)==WF_OK);CHECK(f.v==cap-4);
 }
 // Legacy overcommitted row: no new admission or activation; existing drain
 // operations remain available to the extent the original cap permits.
 {
  Fixture f(5);CHECK(f.reserve("a","ma","ka",3)==WF_OK);
  inject(f,"UPDATE workflow SET version=2147483644");f.v=cap-2;
  CHECK(f.reserve("b","mb","kb",1)==WF_FENCED);
  int64_t e=-77,v=-88;CHECK(wf_activate(f.s,"tenant","run",rev,f.e,&e,&v)==WF_FENCED);CHECK(e==-77&&v==-88);
  CHECK(f.claim("a","ka")==WF_OK);CHECK(f.settle("a","not_applied","ra")==WF_OK);CHECK(f.v==cap);
  f.reopen();f.snapshot(5,5,0,0);effect_snapshot(f,0,0,0,1,1);
 }
 std::cout<<"NATIVE_DRAIN_HEADROOM_PASS cases=4\n";
}

static void drain_headroom_index_plan(){
 Fixture f(5);
 auto plan=[&](){
  sqlite3* db=nullptr;sqlite3_stmt* stmt=nullptr;
  const auto path=f.dir+"/workflow-native.sqlite";
  CHECK(sqlite3_open_v2(path.c_str(),&db,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
  const char* sql="EXPLAIN QUERY PLAN SELECT COUNT(CASE WHEN state='prepared' THEN 1 END),COUNT(CASE WHEN state='in_doubt' THEN 1 END) FROM effects WHERE tenant=? AND run=? AND state IN ('prepared','in_doubt')";
  CHECK(sqlite3_prepare_v2(db,sql,-1,&stmt,nullptr)==SQLITE_OK);
  CHECK(sqlite3_bind_text(stmt,1,"tenant",-1,SQLITE_STATIC)==SQLITE_OK);
  CHECK(sqlite3_bind_text(stmt,2,"run",-1,SQLITE_STATIC)==SQLITE_OK);
  bool used=false;int rc;
  while((rc=sqlite3_step(stmt))==SQLITE_ROW){
   const auto* detail=sqlite3_column_text(stmt,3);
   if(detail){
    const std::string value(reinterpret_cast<const char*>(detail));
    if(value.find("effects_drain_state_idx")!=std::string::npos&&value.find("COVERING INDEX")!=std::string::npos)used=true;
   }
  }
  CHECK(rc==SQLITE_DONE);CHECK(sqlite3_finalize(stmt)==SQLITE_OK);CHECK(sqlite3_close(db)==SQLITE_OK);
  return used;
 };
 CHECK(plan());
 inject(f,"DROP INDEX effects_drain_state_idx");
 CHECK(!plan());
 f.reopen();CHECK(plan());f.snapshot(5,5,0,0);
 std::cout<<"NATIVE_DRAIN_HEADROOM_INDEX_PASS covering=1 upgrade=1\n";
}

static void recovery_ledger_persists_and_migrates(){
 Fixture f(8);
 auto ledger=[&](Fixture& target,int64_t p,int64_t u,int64_t g,int64_t v,int64_t terminal){
  sqlite3* db=nullptr;sqlite3_stmt* q=nullptr;
  CHECK(sqlite3_open_v2((target.dir+"/workflow-native.sqlite").c_str(),&db,SQLITE_OPEN_READONLY,nullptr)==SQLITE_OK);
  CHECK(sqlite3_prepare_v2(db,"SELECT prepared_count,uncertain_count,generation,version,terminal_credits FROM recovery_ledger WHERE tenant='tenant' AND run='run'",-1,&q,nullptr)==SQLITE_OK);
  CHECK(sqlite3_step(q)==SQLITE_ROW);
  CHECK(sqlite3_column_int64(q,0)==p&&sqlite3_column_int64(q,1)==u&&sqlite3_column_int64(q,2)==g&&sqlite3_column_int64(q,3)==v&&sqlite3_column_int64(q,4)==terminal);
  CHECK(sqlite3_step(q)==SQLITE_DONE);sqlite3_finalize(q);sqlite3_close(db);
 };
 ledger(f,0,0,f.e,f.v,1);
 CHECK(f.reserve("a","ma","ka",2)==WF_OK);ledger(f,1,0,f.e,f.v,1);
 CHECK(f.claim("a","ka")==WF_OK);ledger(f,0,1,f.e,f.v,1);
 f.reopen();ledger(f,0,1,f.e,f.v,1);
 CHECK(f.settle("a","not_applied","ra")==WF_OK);ledger(f,0,0,f.e,f.v,1);
 // Drop the ledger and its triggers to emulate a pre-ledger database. Opening
 // must backfill exact counters from durable effect states in one schema pass.
 inject(f,"DROP TRIGGER recovery_ledger_workflow_insert; DROP TRIGGER recovery_ledger_workflow_update; DROP TRIGGER recovery_ledger_effect_insert; DROP TRIGGER recovery_ledger_effect_update; DROP TRIGGER recovery_ledger_effect_delete; DROP TABLE recovery_ledger;");
 f.reopen();ledger(f,0,0,f.e,f.v,1);
 CHECK(f.reserve("b","mb","kb",2)==WF_OK);CHECK(f.claim("b","kb")==WF_OK);
 f.reopen();ledger(f,0,1,f.e,f.v,1);
 // Detect unauthorized/torn ledger edits and fail closed without advancing.
 inject(f,"UPDATE recovery_ledger SET generation=generation+1 WHERE tenant='tenant' AND run='run'");
 int64_t before=f.v,out=-77;
 CHECK(wf_accept_step(f.s,"tenant","run",rev,f.e,f.v,"c","mc","kc",digest,&out)==WF_STORAGE_ERROR);
 CHECK(out==-77&&f.v==before);
 // Terminal credit is consumed exactly once when all effects are committed.
 {
  Fixture done(3);CHECK(done.reserve("a","ma","ka",1)==WF_OK);
  CHECK(done.claim("a","ka")==WF_OK);CHECK(done.settle("a","committed","rb")==WF_OK);
  int64_t result=-77;
  inject(done,"UPDATE recovery_ledger SET terminal_credits=0");
  CHECK(wf_finish(done.s,"tenant","run",rev,done.e,done.v,&result)==WF_STORAGE_ERROR);
  CHECK(result==-77);
  inject(done,"UPDATE recovery_ledger SET terminal_credits=1");
  inject(done,"DROP TRIGGER recovery_ledger_workflow_update");
  CHECK(wf_finish(done.s,"tenant","run",rev,done.e,done.v,&result)==WF_STORAGE_ERROR);
  CHECK(result==-77);
  // Recreate the production trigger and retry; failed finishes above rolled
  // back workflow.phase/version and did not consume the terminal slot.
  inject(done,"CREATE TRIGGER recovery_ledger_workflow_update AFTER UPDATE OF epoch,version,phase ON workflow BEGIN UPDATE recovery_ledger SET generation=NEW.epoch,version=NEW.version,terminal_credits=CASE WHEN NEW.phase='finished' AND OLD.phase<>'finished' THEN 0 ELSE terminal_credits END WHERE tenant=NEW.tenant AND run=NEW.run; END");
  CHECK(wf_finish(done.s,"tenant","run",rev,done.e,done.v,&result)==WF_OK);
  done.v=result;ledger(done,0,0,done.e,done.v,0);
  done.reopen();ledger(done,0,0,done.e,done.v,0);
  CHECK(wf_activate(done.s,"tenant","run",rev,done.e,&done.e,&done.v)==WF_FENCED);
 }
 std::cout<<"NATIVE_PERSISTENT_RECOVERY_LEDGER_PASS migration=1 persistence=1 tamper_denied=1 terminal_consumed=1 trigger_loss_denied=1\n";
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
int main(){try{
 lifecycle();maximum();kill_after_claim();activation_version_bounds();counter_storage_classes();drain_headroom_bounds();drain_headroom_index_plan();recovery_ledger_persists_and_migrates();
 std::cout<<"NATIVE_WORKFLOW_BUDGET_PASS cases=3\n";
 admission_rollback();reconciliation_rollback();
 for(int i=0;i<16;i++){competing_admission();competing_refund();}
 std::cout<<"NATIVE_WORKFLOW_BUDGET_ATOMICITY_PASS rollback_boundaries=6 races=32\n";
 competing_admissions();refund_admission_race();
 std::cout<<"NATIVE_WORKFLOW_BUDGET_CONSOLIDATED_PASS cases=5 rollback_boundaries=6 process_races=32 thread_races=64\n";
 }catch(const std::exception &e){std::cerr<<e.what()<<'\n';return 1;}}
