#include "workflow_sqlite.h"
#include <sqlite3.h>
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
#include <cstring>
#include <cstdlib>
#include <string>
#include <memory>
#include <limits>
#include <mutex>

struct wf_store {
  sqlite3 *db = nullptr;
  wf_authorize_fn authorize = nullptr;
  wf_verify_receipt_fn verify = nullptr;
  void *context = nullptr;
  std::mutex mutex;
};
namespace {
using S = std::unique_ptr<sqlite3_stmt,decltype(&sqlite3_finalize)>;
constexpr int64_t limit = 2147483646;
int safe(const char *s, size_t size=96) {
  if (!s) return 0;
  size_t n=strnlen(s,size+1);
  if (!n || n>size) return 0;
  for (size_t i=0;i<n;i++) if (!((s[i]>='a'&&s[i]<='z') ||
    (s[i]>='A'&&s[i]<='Z') || (s[i]>='0'&&s[i]<='9') ||
    s[i]=='_' || s[i]=='-')) return 0;
  return 1;
}
int hex(const char *s, size_t n) {
  if (!s || strnlen(s,n+1)!=n) return 0;
  for (size_t i=0;i<n;i++) if (!((s[i]>='a'&&s[i]<='f') ||
    (s[i]>='0'&&s[i]<='9'))) return 0;
  return 1;
}
int receipt_valid(const char *s) {
  if(!s) return 0;
  size_t n=strnlen(s,161);
  if(!n || n>160) return 0;
  for(size_t i=0;i<n;i++) if(!((s[i]>='a'&&s[i]<='z') ||
    (s[i]>='A'&&s[i]<='Z') || (s[i]>='0'&&s[i]<='9') ||
    s[i]=='_' || s[i]=='-' || s[i]=='.' || s[i]==':'))return 0;
  return 1;
}
int run_id(const char *t,const char *r,const char *rev) {
  return safe(t) && safe(r) && hex(rev,40);
}
int auth(wf_store *s,const char *act,const char *t,const char *r,
 const char *rev,int64_t epoch,int64_t version,const char *step=nullptr,
 const char *key=nullptr,const char *digest=nullptr,
 const char *message_id=nullptr,const char *outcome=nullptr,const char *receipt=nullptr) {
  if(!s||!s->authorize) return WF_UNAUTHORIZED;
  return s->authorize(s->context,act,t,r,rev,epoch,version,step,key,digest,message_id,outcome,receipt)==1 ? WF_OK : WF_UNAUTHORIZED;
}
S prepare(wf_store *s, const char *sql) {
  sqlite3_stmt *raw=nullptr;
  if(sqlite3_prepare_v2(s->db,sql,-1,&raw,nullptr)!=SQLITE_OK) return S(nullptr,sqlite3_finalize);
  return S(raw,sqlite3_finalize);
}
void bind(sqlite3_stmt *p,int i,const char *v) { sqlite3_bind_text(p,i,v,-1,SQLITE_TRANSIENT); }
void bind(sqlite3_stmt *p,int i,int64_t v) { sqlite3_bind_int64(p,i,v); }
int step_done(sqlite3_stmt *p) {
  int rc=sqlite3_step(p);
  if(rc==SQLITE_CONSTRAINT || (rc & 0xff)==SQLITE_CONSTRAINT) return WF_DUPLICATE;
  return rc==SQLITE_DONE ? WF_OK : WF_STORAGE_ERROR;
}
struct Tx {
  wf_store *s; bool active=false;
  explicit Tx(wf_store *store,bool immediate=true):s(store) {
    active=sqlite3_exec(s->db,immediate?"BEGIN IMMEDIATE":"BEGIN",nullptr,nullptr,nullptr)==SQLITE_OK;
  }
  ~Tx(){if(active)sqlite3_exec(s->db,"ROLLBACK",nullptr,nullptr,nullptr);}
  bool commit() {if(!active)return false; if(sqlite3_exec(s->db,"COMMIT",nullptr,nullptr,nullptr)!=SQLITE_OK)return false;active=false;return true;}
};
int fenced(wf_store *s,const char *t,const char *r,const char *rev,
  int64_t epoch,int64_t ver) {
  auto p=prepare(s,"SELECT epoch,version,phase FROM workflow WHERE tenant=? AND run=? AND revision=?");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,rev);
  int rc=sqlite3_step(p.get());
  if(rc==SQLITE_DONE) return WF_FENCED;
  if(rc!=SQLITE_ROW)return WF_STORAGE_ERROR;
  return (sqlite3_column_int64(p.get(),0)==epoch && sqlite3_column_int64(p.get(),1)==ver &&
      strcmp((const char*)sqlite3_column_text(p.get(),2),"running")==0 && ver<limit)
    ? WF_OK : WF_FENCED;
}
int bump(wf_store *s,const char *t,const char *r) {
  auto p=prepare(s,"UPDATE workflow SET version=version+1 WHERE tenant=? AND run=?");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);return step_done(p.get());
}
int ensure_private(const char *dir,std::string &path) {
  if(!dir||strnlen(dir,4097)>4096)return WF_INVALID;
  struct stat st{};
  if(lstat(dir,&st)!=0 || !S_ISDIR(st.st_mode) || (st.st_mode & 077)!=0 || st.st_uid!=geteuid())return WF_INVALID;
  path=std::string(dir)+"/workflow-native.sqlite";
  // Existing file must not be a symlink or hardlink to another target.
  int fd=open(path.c_str(),O_CREAT|O_EXCL|O_RDWR|O_CLOEXEC|O_NOFOLLOW,0600);
  if(fd<0){
    if(errno!=EEXIST)return WF_STORAGE_ERROR;
    if(lstat(path.c_str(),&st)!=0 || !S_ISREG(st.st_mode) || st.st_nlink!=1 ||
       (st.st_mode & 077)!=0 || st.st_uid!=geteuid())return WF_INVALID;
  } else close(fd);
  return WF_OK;
}
}
extern "C" {
int wf_open(const char *directory,wf_authorize_fn authorize,wf_verify_receipt_fn verify,
 void *context,wf_store **out) {
  if(out)*out=nullptr;
  if(!out||!authorize||!verify)return WF_INVALID;
  std::string path;
  int ok=ensure_private(directory,path); if(ok!=WF_OK)return ok;
  std::unique_ptr<wf_store> s(new wf_store);
  s->authorize=authorize;s->verify=verify;s->context=context;
  if(sqlite3_open_v2(path.c_str(),&s->db,SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE|SQLITE_OPEN_FULLMUTEX,nullptr)!=SQLITE_OK){
    if(s->db) sqlite3_close(s->db);
    return WF_STORAGE_ERROR;
  }
  sqlite3_busy_timeout(s->db,5000);
  // journal_mode=WAL is required for concurrent processes.
  auto jm=prepare(s.get(),"PRAGMA journal_mode");
  if(!jm || sqlite3_step(jm.get())!=SQLITE_ROW){sqlite3_close(s->db);return WF_STORAGE_ERROR;}
  std::string mode=(const char*)sqlite3_column_text(jm.get(),0);jm.reset();
  if(mode!="wal" && sqlite3_exec(s->db,"PRAGMA journal_mode=WAL",nullptr,nullptr,nullptr)!=SQLITE_OK){sqlite3_close(s->db);return WF_STORAGE_ERROR;}
  if(sqlite3_exec(s->db,"PRAGMA synchronous=FULL; PRAGMA foreign_keys=ON;",nullptr,nullptr,nullptr)!=SQLITE_OK){sqlite3_close(s->db);return WF_STORAGE_ERROR;}
  const char *schema=R"SQL(
   CREATE TABLE IF NOT EXISTS workflow(tenant TEXT NOT NULL,run TEXT NOT NULL,
    revision TEXT NOT NULL,epoch INTEGER NOT NULL DEFAULT 0,version INTEGER NOT NULL DEFAULT 0,
    phase TEXT NOT NULL DEFAULT 'running',PRIMARY KEY(tenant,run));
   CREATE TABLE IF NOT EXISTS effects(tenant TEXT NOT NULL,run TEXT NOT NULL,step TEXT NOT NULL,
    effect_key TEXT NOT NULL UNIQUE,digest TEXT NOT NULL,state TEXT NOT NULL,
    receipt TEXT UNIQUE,PRIMARY KEY(tenant,run,step),
    FOREIGN KEY(tenant,run) REFERENCES workflow(tenant,run));
   CREATE TABLE IF NOT EXISTS budget(tenant TEXT NOT NULL,run TEXT NOT NULL,
    capacity INTEGER NOT NULL CHECK(typeof(capacity)='integer' AND capacity>=0),
    free INTEGER NOT NULL CHECK(typeof(free)='integer' AND free>=0 AND free<=capacity),
    PRIMARY KEY(tenant,run),FOREIGN KEY(tenant,run) REFERENCES workflow(tenant,run));
   CREATE TABLE IF NOT EXISTS budget_delegation(tenant TEXT NOT NULL,parent TEXT NOT NULL,child TEXT NOT NULL,
    amount INTEGER NOT NULL CHECK(typeof(amount)='integer' AND amount>0),
    CHECK(parent<>child),PRIMARY KEY(tenant,child),
    FOREIGN KEY(tenant,parent) REFERENCES budget(tenant,run),
    FOREIGN KEY(tenant,child) REFERENCES budget(tenant,run));
   CREATE TABLE IF NOT EXISTS budget_retirement(tenant TEXT NOT NULL,child TEXT NOT NULL,
    PRIMARY KEY(tenant,child),FOREIGN KEY(tenant,child) REFERENCES budget_delegation(tenant,child));
   CREATE TABLE IF NOT EXISTS budget_retired_spend(tenant TEXT NOT NULL,child TEXT NOT NULL,
    spent INTEGER NOT NULL CHECK(typeof(spent)='integer' AND spent>0),
    PRIMARY KEY(tenant,child),FOREIGN KEY(tenant,child) REFERENCES budget_retirement(tenant,child));
   CREATE TABLE IF NOT EXISTS budget_hold(tenant TEXT NOT NULL,run TEXT NOT NULL,step TEXT NOT NULL,
    amount INTEGER NOT NULL CHECK(typeof(amount)='integer' AND amount>0),
    PRIMARY KEY(tenant,run,step),FOREIGN KEY(tenant,run,step) REFERENCES effects(tenant,run,step),
    FOREIGN KEY(tenant,run) REFERENCES budget(tenant,run));
   CREATE TABLE IF NOT EXISTS inbox(tenant TEXT NOT NULL,run TEXT NOT NULL,
    message_id TEXT NOT NULL,step TEXT NOT NULL,effect_key TEXT NOT NULL,
    digest TEXT NOT NULL,state TEXT NOT NULL DEFAULT 'accepted',
    PRIMARY KEY(tenant,run,message_id),UNIQUE(tenant,run,step),
    FOREIGN KEY(tenant,run) REFERENCES workflow(tenant,run),
    FOREIGN KEY(effect_key) REFERENCES effects(effect_key));
  )SQL";
  if(sqlite3_exec(s->db,schema,nullptr,nullptr,nullptr)!=SQLITE_OK){sqlite3_close(s->db);return WF_STORAGE_ERROR;}
  *out=s.release();return WF_OK;
}
void wf_close(wf_store *s) {if(s){sqlite3_close(s->db);delete s;}}
int wf_create_run(wf_store *s,const char *t,const char *r,const char *rev) {
  if(!run_id(t,r,rev))return WF_INVALID;
  int a=auth(s,"create_run",t,r,rev,0,0);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  auto p=prepare(s,"INSERT INTO workflow(tenant,run,revision) VALUES(?,?,?)");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,rev);
  int rc=step_done(p.get());p.reset();if(rc)return rc;
  return tx.commit()?WF_OK:WF_STORAGE_ERROR;
}
int wf_activate(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t expected,int64_t *epoch,int64_t *version) {
  if(!run_id(t,r,rev)||expected<0||expected>=limit||!epoch||!version)return WF_INVALID;
  int a=auth(s,"activate",t,r,rev,expected,0);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  auto p=prepare(s,"UPDATE workflow SET epoch=epoch+1,version=version+1 WHERE tenant=? AND run=? AND revision=? AND epoch=? AND epoch<? AND phase='running'");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,rev);bind(p.get(),4,expected);bind(p.get(),5,limit);
  if(step_done(p.get()))return WF_STORAGE_ERROR;
  if(sqlite3_changes(s->db)!=1)return WF_FENCED;
  p.reset();
  auto q=prepare(s,"SELECT epoch,version FROM workflow WHERE tenant=? AND run=?");
  if(!q)return WF_STORAGE_ERROR;
  bind(q.get(),1,t);bind(q.get(),2,r);
  if(sqlite3_step(q.get())!=SQLITE_ROW)return WF_STORAGE_ERROR;
  int64_t e=sqlite3_column_int64(q.get(),0),v=sqlite3_column_int64(q.get(),1);
  q.reset();if(!tx.commit())return WF_STORAGE_ERROR;
  *epoch=e;*version=v;return WF_OK;
}
int wf_set_budget(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,int64_t capacity,int64_t *new_version) {
  if(!run_id(t,r,rev)||epoch<1||version<1||capacity<0||!new_version)return WF_INVALID;
  const auto amount=std::to_string(capacity);
  int a=auth(s,"set_budget",t,r,rev,epoch,version,nullptr,nullptr,nullptr,nullptr,amount.c_str());if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,r,rev,epoch,version);if(f)return f;
  auto p=prepare(s,"INSERT INTO budget(tenant,run,capacity,free) SELECT ?,?,?,? WHERE NOT EXISTS(SELECT 1 FROM effects WHERE tenant=? AND run=?)");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,capacity);bind(p.get(),4,capacity);bind(p.get(),5,t);bind(p.get(),6,r);
  int rc=step_done(p.get());if(rc)return rc;
  if(sqlite3_changes(s->db)!=1)return WF_FENCED;
  p.reset();if(bump(s,t,r))return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *new_version=version+1;return WF_OK;
}
// One-way allocation to an activated, never-budgeted child in the same tenant.
// Both activation/version fences and the complete authorization tuple must match.
int wf_delegate_budget(wf_store *s,const char *t,const char *parent,const char *prev,
 int64_t pe,int64_t pv,const char *child,const char *crev,int64_t ce,int64_t cv,
 int64_t amount,int64_t *next_parent,int64_t *next_child) {
  if(!run_id(t,parent,prev)||!run_id(t,child,crev)||strcmp(parent,child)==0||
     pe<1||pv<1||ce<1||cv<1||amount<=0||!next_parent||!next_child||next_parent==next_child)return WF_INVALID;
  const auto n=std::to_string(amount),e=std::to_string(ce),v=std::to_string(cv);
  int a=auth(s,"delegate_budget",t,parent,prev,pe,pv,child,nullptr,crev,e.c_str(),n.c_str(),v.c_str());if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,parent,prev,pe,pv);if(f)return f;
  f=fenced(s,t,child,crev,ce,cv);if(f)return f;
  auto debit=prepare(s,"UPDATE budget SET free=free-? WHERE tenant=? AND run=? AND free>=?");
  if(!debit)return WF_STORAGE_ERROR;
  bind(debit.get(),1,amount);bind(debit.get(),2,t);bind(debit.get(),3,parent);bind(debit.get(),4,amount);
  if(step_done(debit.get()))return WF_STORAGE_ERROR;
  if(sqlite3_changes(s->db)!=1)return WF_BUDGET_EXHAUSTED;
  debit.reset();
  auto init=prepare(s,"INSERT INTO budget(tenant,run,capacity,free) SELECT ?,?,?,? WHERE NOT EXISTS(SELECT 1 FROM effects WHERE tenant=? AND run=?)");
  if(!init)return WF_STORAGE_ERROR;
  bind(init.get(),1,t);bind(init.get(),2,child);bind(init.get(),3,amount);bind(init.get(),4,amount);bind(init.get(),5,t);bind(init.get(),6,child);
  int rc=step_done(init.get());if(rc)return rc;
  if(sqlite3_changes(s->db)!=1)return WF_FENCED;
  init.reset();
  auto edge=prepare(s,"INSERT INTO budget_delegation(tenant,parent,child,amount) VALUES(?,?,?,?)");
  if(!edge)return WF_STORAGE_ERROR;
  bind(edge.get(),1,t);bind(edge.get(),2,parent);bind(edge.get(),3,child);bind(edge.get(),4,amount);
  if(step_done(edge.get()))return WF_STORAGE_ERROR;
  edge.reset();
  if(bump(s,t,parent)||bump(s,t,child))return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *next_parent=pv+1;*next_child=cv+1;return WF_OK;
}
// Retire only a completely unused allocation, bottom-up. A terminal
// workflow and retained allocation/retirement identities prevent replay.
static int retire_budget_impl(wf_store *s,const char *t,const char *parent,const char *prev,
 int64_t pe,int64_t pv,const char *child,const char *crev,int64_t ce,int64_t cv,
 int64_t amount,int64_t *next_parent,int64_t *next_child,bool allow_spent) {
  if(!run_id(t,parent,prev)||!run_id(t,child,crev)||strcmp(parent,child)==0||
     pe<1||pv<1||ce<1||cv<1||amount<=0||!next_parent||!next_child||next_parent==next_child)return WF_INVALID;
  const auto n=std::to_string(amount),e=std::to_string(ce),v=std::to_string(cv);
  int a=auth(s,allow_spent?"retire_drained_budget":"retire_unused_budget",t,parent,prev,pe,pv,child,nullptr,crev,e.c_str(),n.c_str(),v.c_str());if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,parent,prev,pe,pv);if(f)return f;
  f=fenced(s,t,child,crev,ce,cv);if(f)return f;
  auto edge=prepare(s,"SELECT b.free,b.capacity-b.free FROM budget_delegation d JOIN budget b ON b.tenant=d.tenant AND b.run=d.child WHERE d.tenant=? AND d.parent=? AND d.child=? AND d.amount=? AND b.capacity=d.amount AND NOT EXISTS(SELECT 1 FROM budget_retirement x WHERE x.tenant=d.tenant AND x.child=d.child) AND NOT EXISTS(SELECT 1 FROM budget_delegation k WHERE k.tenant=d.tenant AND k.parent=d.child AND NOT EXISTS(SELECT 1 FROM budget_retirement x WHERE x.tenant=k.tenant AND x.child=k.child)) AND NOT EXISTS(SELECT 1 FROM effects e WHERE e.tenant=d.tenant AND e.run=d.child AND e.state NOT IN ('not_applied','committed'))");
  if(!edge)return WF_STORAGE_ERROR;
  bind(edge.get(),1,t);bind(edge.get(),2,parent);bind(edge.get(),3,child);bind(edge.get(),4,amount);
  int rc=sqlite3_step(edge.get());if(rc==SQLITE_DONE)return WF_FENCED;if(rc!=SQLITE_ROW)return WF_STORAGE_ERROR;
  const int64_t returned=sqlite3_column_int64(edge.get(),0),spent=sqlite3_column_int64(edge.get(),1);
  if(!allow_spent&&spent!=0)return WF_FENCED;
  edge.reset();
  auto mark=prepare(s,"INSERT INTO budget_retirement(tenant,child) VALUES(?,?)");
  if(!mark)return WF_STORAGE_ERROR;
  bind(mark.get(),1,t);bind(mark.get(),2,child);
  if(step_done(mark.get()))return WF_STORAGE_ERROR;
  mark.reset();
  if(spent>0){
    auto record=prepare(s,"INSERT INTO budget_retired_spend VALUES(?,?,?)");
    if(!record)return WF_STORAGE_ERROR;
    bind(record.get(),1,t);bind(record.get(),2,child);bind(record.get(),3,spent);
    if(step_done(record.get()))return WF_STORAGE_ERROR;
  }
  auto zero=prepare(s,"UPDATE budget SET capacity=?,free=0 WHERE tenant=? AND run=? AND capacity=? AND free=?");
  if(!zero)return WF_STORAGE_ERROR;
  bind(zero.get(),1,spent);bind(zero.get(),2,t);bind(zero.get(),3,child);bind(zero.get(),4,amount);bind(zero.get(),5,returned);
  if(step_done(zero.get())||sqlite3_changes(s->db)!=1)return WF_STORAGE_ERROR;
  zero.reset();
  auto credit=prepare(s,"UPDATE budget SET free=free+? WHERE tenant=? AND run=? AND ?<=capacity-free");
  if(!credit)return WF_STORAGE_ERROR;
  bind(credit.get(),1,returned);bind(credit.get(),2,t);bind(credit.get(),3,parent);bind(credit.get(),4,returned);
  if(step_done(credit.get())||sqlite3_changes(s->db)!=1)return WF_STORAGE_ERROR;
  credit.reset();
  auto close=prepare(s,"UPDATE workflow SET phase='retired',version=version+1 WHERE tenant=? AND run=? AND phase='running'");
  if(!close)return WF_STORAGE_ERROR;
  bind(close.get(),1,t);bind(close.get(),2,child);
  if(step_done(close.get())||sqlite3_changes(s->db)!=1)return WF_STORAGE_ERROR;
  close.reset();
  if(bump(s,t,parent))return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *next_parent=pv+1;*next_child=cv+1;return WF_OK;
}
int wf_retire_unused_budget(wf_store *s,const char *t,const char *parent,const char *prev,
 int64_t pe,int64_t pv,const char *child,const char *crev,int64_t ce,int64_t cv,
 int64_t amount,int64_t *next_parent,int64_t *next_child) {
 return retire_budget_impl(s,t,parent,prev,pe,pv,child,crev,ce,cv,amount,next_parent,next_child,false);
}
int wf_retire_drained_budget(wf_store *s,const char *t,const char *parent,const char *prev,
 int64_t pe,int64_t pv,const char *child,const char *crev,int64_t ce,int64_t cv,
 int64_t amount,int64_t *next_parent,int64_t *next_child) {
 return retire_budget_impl(s,t,parent,prev,pe,pv,child,crev,ce,cv,amount,next_parent,next_child,true);
}
static int accept_impl(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,const char *step,const char *msg,const char *key,
 const char *digest,int64_t cost,int64_t *new_version) {
  if(!run_id(t,r,rev)||!safe(step)||!safe(msg)||!safe(key)||!hex(digest,64)||
     epoch<1||version<1||!new_version)return WF_INVALID;
  if(cost<0)return WF_INVALID;
  const auto amount=std::to_string(cost);
  int a=auth(s,cost?"accept_budgeted_step":"accept_step",t,r,rev,epoch,version,step,key,digest,msg,cost?amount.c_str():nullptr);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,r,rev,epoch,version);if(f)return f;
  auto budget=prepare(s,"SELECT free FROM budget WHERE tenant=? AND run=?");
  if(!budget)return WF_STORAGE_ERROR;
  bind(budget.get(),1,t);bind(budget.get(),2,r);
  int brc=sqlite3_step(budget.get());
  if(brc!=SQLITE_ROW&&brc!=SQLITE_DONE)return WF_STORAGE_ERROR;
  if((brc==SQLITE_ROW)!=(cost>0))return WF_FENCED;
  budget.reset();
  if(cost>0){
    auto debit=prepare(s,"UPDATE budget SET free=free-? WHERE tenant=? AND run=? AND free>=?");
    if(!debit)return WF_STORAGE_ERROR;
    bind(debit.get(),1,cost);bind(debit.get(),2,t);bind(debit.get(),3,r);bind(debit.get(),4,cost);
    if(step_done(debit.get()))return WF_STORAGE_ERROR;
    if(sqlite3_changes(s->db)!=1)return WF_BUDGET_EXHAUSTED;
  }
  auto p=prepare(s,"INSERT INTO effects(tenant,run,step,effect_key,digest,state) VALUES(?,?,?,?,?,'prepared')");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,step);bind(p.get(),4,key);bind(p.get(),5,digest);
  int rc=step_done(p.get());p.reset();if(rc)return rc;
  auto q=prepare(s,"INSERT INTO inbox(tenant,run,message_id,step,effect_key,digest) VALUES(?,?,?,?,?,?)");
  if(!q)return WF_STORAGE_ERROR;
  bind(q.get(),1,t);bind(q.get(),2,r);bind(q.get(),3,msg);bind(q.get(),4,step);bind(q.get(),5,key);bind(q.get(),6,digest);
  rc=step_done(q.get());q.reset();if(rc)return rc;
  if(cost>0){
    auto hold=prepare(s,"INSERT INTO budget_hold VALUES(?,?,?,?)");
    if(!hold)return WF_STORAGE_ERROR;
    bind(hold.get(),1,t);bind(hold.get(),2,r);bind(hold.get(),3,step);bind(hold.get(),4,cost);
    if(step_done(hold.get()))return WF_STORAGE_ERROR;
  }
  if(bump(s,t,r))return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *new_version=version+1;return WF_OK;
}
int wf_accept_step(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,const char *step,const char *msg,const char *key,
 const char *digest,int64_t *new_version) {
  return accept_impl(s,t,r,rev,epoch,version,step,msg,key,digest,0,new_version);
}
int wf_accept_budgeted_step(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,const char *step,const char *msg,const char *key,
 const char *digest,int64_t cost,int64_t *new_version) {
  if(cost<=0)return WF_INVALID;
  return accept_impl(s,t,r,rev,epoch,version,step,msg,key,digest,cost,new_version);
}
// Local cancellation is permitted only before any durable dispatch claim.
// Preserve the effect identity as a terminal tombstone; no remote receipt is
// manufactured. The existing not_applied count includes this local outcome.
int wf_cancel_prepared_budgeted_step(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,const char *step,const char *key,const char *digest,
 int64_t *new_version) {
  if(!run_id(t,r,rev)||!safe(step)||!safe(key)||!hex(digest,64)||
     epoch<1||version<1||!new_version)return WF_INVALID;
  int a=auth(s,"cancel_prepared_budgeted_step",t,r,rev,epoch,version,step,key,digest);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,r,rev,epoch,version);if(f)return f;
  auto p=prepare(s,"UPDATE effects SET state='not_applied' WHERE tenant=? AND run=? AND step=? AND effect_key=? AND digest=? AND state='prepared' AND receipt IS NULL AND EXISTS(SELECT 1 FROM budget_hold h WHERE h.tenant=effects.tenant AND h.run=effects.run AND h.step=effects.step)");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,step);bind(p.get(),4,key);bind(p.get(),5,digest);
  if(step_done(p.get()))return WF_STORAGE_ERROR;
  if(sqlite3_changes(s->db)!=1)return WF_FENCED;
  p.reset();
  auto in=prepare(s,"UPDATE inbox SET state='not_applied' WHERE tenant=? AND run=? AND step=? AND state='accepted'");
  if(!in)return WF_STORAGE_ERROR;
  bind(in.get(),1,t);bind(in.get(),2,r);bind(in.get(),3,step);
  if(step_done(in.get())||sqlite3_changes(s->db)!=1)return WF_STORAGE_ERROR;
  in.reset();
  auto refund=prepare(s,"UPDATE budget SET free=free+(SELECT amount FROM budget_hold WHERE tenant=? AND run=? AND step=?) WHERE tenant=? AND run=?");
  if(!refund)return WF_STORAGE_ERROR;
  bind(refund.get(),1,t);bind(refund.get(),2,r);bind(refund.get(),3,step);bind(refund.get(),4,t);bind(refund.get(),5,r);
  if(step_done(refund.get())||sqlite3_changes(s->db)!=1)return WF_STORAGE_ERROR;
  refund.reset();
  if(bump(s,t,r))return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *new_version=version+1;return WF_OK;
}
int wf_claim_dispatch(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,const char *step,const char *key,const char *digest,
 int64_t *new_version) {
  if(!run_id(t,r,rev)||!safe(step)||!safe(key)||!hex(digest,64)||
    epoch<1||version<1||!new_version)return WF_INVALID;
  int a=auth(s,"claim_dispatch",t,r,rev,epoch,version,step,key,digest);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,r,rev,epoch,version);if(f)return f;
  auto p=prepare(s,"UPDATE effects SET state='in_doubt' WHERE tenant=? AND run=? AND step=? AND effect_key=? AND digest=? AND state='prepared'");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,step);bind(p.get(),4,key);bind(p.get(),5,digest);
  if(step_done(p.get()))return WF_STORAGE_ERROR;
  if(sqlite3_changes(s->db)!=1)return WF_FENCED;
  p.reset();if(bump(s,t,r))return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *new_version=version+1;return WF_OK;
}
int wf_reconcile(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,const char *step,const char *outcome,
 const char *receipt,int64_t *new_version) {
  if(!run_id(t,r,rev)||!safe(step)||!receipt_valid(receipt)||
     !outcome || (strcmp(outcome,"committed")!=0 && strcmp(outcome,"not_applied")!=0) ||
     epoch<1||version<1||!new_version)return WF_INVALID;
  int a=auth(s,"reconcile",t,r,rev,epoch,version,step,nullptr,nullptr,nullptr,outcome,receipt);if(a)return a;
  // Lookup, then verify externally WITHOUT holding any transaction lock.
  std::string key,digest;
  {
  std::lock_guard<std::mutex> lock(s->mutex);
  int f=fenced(s,t,r,rev,epoch,version);if(f)return f;
  auto q=prepare(s,"SELECT effect_key,digest FROM effects WHERE tenant=? AND run=? AND step=? AND state='in_doubt'");
  if(!q)return WF_STORAGE_ERROR;
  bind(q.get(),1,t);bind(q.get(),2,r);bind(q.get(),3,step);
  if(sqlite3_step(q.get())!=SQLITE_ROW)return WF_FENCED;
  key=(const char*)sqlite3_column_text(q.get(),0);
  digest=(const char*)sqlite3_column_text(q.get(),1);
  } // Release connection lock and statement BEFORE external verification.
  if(s->verify(s->context,t,r,rev,step,key.c_str(),digest.c_str(),outcome,receipt)!=1)return WF_UNAUTHORIZED;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,r,rev,epoch,version);if(f)return f;
  auto p=prepare(s,"UPDATE effects SET state=?,receipt=? WHERE tenant=? AND run=? AND step=? AND effect_key=? AND digest=? AND state='in_doubt'");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,outcome);bind(p.get(),2,receipt);bind(p.get(),3,t);bind(p.get(),4,r);bind(p.get(),5,step);bind(p.get(),6,key.c_str());bind(p.get(),7,digest.c_str());
  int rc=step_done(p.get());if(rc)return rc;
  if(sqlite3_changes(s->db)!=1)return WF_FENCED;
  p.reset();
  auto in=prepare(s,"UPDATE inbox SET state=? WHERE tenant=? AND run=? AND step=?");
  if(!in)return WF_STORAGE_ERROR;
  bind(in.get(),1,outcome);bind(in.get(),2,t);bind(in.get(),3,r);bind(in.get(),4,step);
  if(step_done(in.get()))return WF_STORAGE_ERROR;
  if(sqlite3_changes(s->db)!=1)return WF_STORAGE_ERROR;
  in.reset();
  if(strcmp(outcome,"not_applied")==0){
    auto refund=prepare(s,"UPDATE budget SET free=free+(SELECT amount FROM budget_hold WHERE tenant=? AND run=? AND step=?) WHERE tenant=? AND run=? AND EXISTS(SELECT 1 FROM budget_hold WHERE tenant=? AND run=? AND step=?)");
    if(!refund)return WF_STORAGE_ERROR;
    bind(refund.get(),1,t);bind(refund.get(),2,r);bind(refund.get(),3,step);
    bind(refund.get(),4,t);bind(refund.get(),5,r);
    bind(refund.get(),6,t);bind(refund.get(),7,r);bind(refund.get(),8,step);
    if(step_done(refund.get()))return WF_STORAGE_ERROR;
  }
  if(bump(s,t,r))return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *new_version=version+1;return WF_OK;
}
int wf_finish(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t epoch,int64_t version,int64_t *new_version) {
  if(!run_id(t,r,rev)||epoch<1||version<1||!new_version)return WF_INVALID;
  int a=auth(s,"finish",t,r,rev,epoch,version);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s);if(!tx.active)return WF_STORAGE_ERROR;
  int f=fenced(s,t,r,rev,epoch,version);if(f)return f;
  auto live=prepare(s,"SELECT 1 FROM budget_delegation d WHERE d.tenant=? AND (d.parent=? OR d.child=?) AND NOT EXISTS(SELECT 1 FROM budget_retirement x WHERE x.tenant=d.tenant AND x.child=d.child) LIMIT 1");
  if(!live)return WF_STORAGE_ERROR;
  bind(live.get(),1,t);bind(live.get(),2,r);bind(live.get(),3,r);
  int lr=sqlite3_step(live.get());if(lr==SQLITE_ROW)return WF_FENCED;if(lr!=SQLITE_DONE)return WF_STORAGE_ERROR;
  live.reset();
  auto c=prepare(s,"SELECT COUNT(*),SUM(CASE WHEN state='committed' THEN 1 ELSE 0 END) FROM effects WHERE tenant=? AND run=?");
  if(!c)return WF_STORAGE_ERROR;
  bind(c.get(),1,t);bind(c.get(),2,r);
  if(sqlite3_step(c.get())!=SQLITE_ROW)return WF_STORAGE_ERROR;
  int64_t all=sqlite3_column_int64(c.get(),0),done=sqlite3_column_int64(c.get(),1);
  c.reset();if(all<=0 || all!=done)return WF_FENCED;
  auto p=prepare(s,"UPDATE workflow SET phase='finished',version=version+1 WHERE tenant=? AND run=?");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);if(step_done(p.get()))return WF_STORAGE_ERROR;
  p.reset();if(!tx.commit())return WF_STORAGE_ERROR;
  *new_version=version+1;return WF_OK;
}
int wf_inspect_budget(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t *capacity,int64_t *free,int64_t *held,int64_t *spent) {
  if(!run_id(t,r,rev)||!capacity||!free||!held||!spent)return WF_INVALID;
  int a=auth(s,"inspect_budget",t,r,rev,0,0);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s,false);if(!tx.active)return WF_STORAGE_ERROR;
  auto q=prepare(s,"SELECT b.capacity,b.free,coalesce(sum(CASE WHEN e.state IN ('prepared','in_doubt') THEN h.amount ELSE 0 END),0)+coalesce((SELECT sum(d.amount) FROM budget_delegation d WHERE d.tenant=b.tenant AND d.parent=b.run AND NOT EXISTS(SELECT 1 FROM budget_retirement x WHERE x.tenant=d.tenant AND x.child=d.child)),0),coalesce(sum(CASE WHEN e.state='committed' THEN h.amount ELSE 0 END),0)+coalesce((SELECT sum(x.spent) FROM budget_retired_spend x JOIN budget_delegation d ON d.tenant=x.tenant AND d.child=x.child WHERE d.tenant=b.tenant AND d.parent=b.run),0) FROM budget b JOIN workflow w ON w.tenant=b.tenant AND w.run=b.run LEFT JOIN budget_hold h ON h.tenant=b.tenant AND h.run=b.run LEFT JOIN effects e ON e.tenant=h.tenant AND e.run=h.run AND e.step=h.step WHERE b.tenant=? AND b.run=? AND w.revision=? GROUP BY b.tenant,b.run");
  if(!q)return WF_STORAGE_ERROR;
  bind(q.get(),1,t);bind(q.get(),2,r);bind(q.get(),3,rev);
  int rc=sqlite3_step(q.get());if(rc==SQLITE_DONE)return WF_FENCED;if(rc!=SQLITE_ROW)return WF_STORAGE_ERROR;
  int64_t cap=sqlite3_column_int64(q.get(),0),f=sqlite3_column_int64(q.get(),1),h=sqlite3_column_int64(q.get(),2),sp=sqlite3_column_int64(q.get(),3);
  q.reset();
  if(cap<0||f<0||h<0||sp<0||f>cap||h>cap-f||sp!=cap-f-h)return WF_STORAGE_ERROR;
  if(!tx.commit())return WF_STORAGE_ERROR;
  *capacity=cap;*free=f;*held=h;*spent=sp;return WF_OK;
}
int wf_inspect(wf_store *s,const char *t,const char *r,const char *rev,
 int64_t *epoch,int64_t *version,int64_t *prepared,int64_t *in_doubt,
 int64_t *committed,int64_t *not_applied,int64_t *inbox_count) {
  if(!run_id(t,r,rev)||!epoch||!version||!prepared||!in_doubt||!committed||!not_applied||!inbox_count)return WF_INVALID;
  int a=auth(s,"inspect",t,r,rev,0,0);if(a)return a;
  std::lock_guard<std::mutex> lock(s->mutex);
  Tx tx(s,false);if(!tx.active)return WF_STORAGE_ERROR;
  auto p=prepare(s,"SELECT epoch,version FROM workflow WHERE tenant=? AND run=? AND revision=?");
  if(!p)return WF_STORAGE_ERROR;
  bind(p.get(),1,t);bind(p.get(),2,r);bind(p.get(),3,rev);
  if(sqlite3_step(p.get())!=SQLITE_ROW)return WF_FENCED;
  int64_t e=sqlite3_column_int64(p.get(),0),v=sqlite3_column_int64(p.get(),1);p.reset();
  auto q=prepare(s,"SELECT SUM(state='prepared'),SUM(state='in_doubt'),SUM(state='committed'),SUM(state='not_applied') FROM effects WHERE tenant=? AND run=?");
  if(!q)return WF_STORAGE_ERROR;
  bind(q.get(),1,t);bind(q.get(),2,r);
  if(sqlite3_step(q.get())!=SQLITE_ROW)return WF_STORAGE_ERROR;
  int64_t pcount=sqlite3_column_int64(q.get(),0),ucount=sqlite3_column_int64(q.get(),1),ccount=sqlite3_column_int64(q.get(),2),ncount=sqlite3_column_int64(q.get(),3);q.reset();
  auto in=prepare(s,"SELECT count(*) FROM inbox WHERE tenant=? AND run=?");
  if(!in)return WF_STORAGE_ERROR;
  bind(in.get(),1,t);bind(in.get(),2,r);if(sqlite3_step(in.get())!=SQLITE_ROW)return WF_STORAGE_ERROR;
  int64_t icount=sqlite3_column_int64(in.get(),0);in.reset();
  if(!tx.commit())return WF_STORAGE_ERROR;
  *epoch=e;*version=v;*prepared=pcount;*in_doubt=ucount;*committed=ccount;*not_applied=ncount;*inbox_count=icount;
  return WF_OK;
}
}
