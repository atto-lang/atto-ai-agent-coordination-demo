// Test-only reference ledger. No production API, external effects or authorization.
#include <sqlite3.h>
#include <sys/wait.h>
#include <unistd.h>
#include <signal.h>
#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

#define CHECK(x) do { if (!(x)) throw std::runtime_error("check failed: " #x); } while (0)
using S = std::string;
struct Db {
 sqlite3 *db=nullptr;
 explicit Db(const S& path) {
   if(sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READWRITE|SQLITE_OPEN_CREATE, nullptr)!=SQLITE_OK) {
     if(db) { sqlite3_close(db); }
     throw std::runtime_error("open");
   }
   sqlite3_busy_timeout(db,5000);
   exec("PRAGMA synchronous=FULL");
 }
 ~Db(){sqlite3_close(db);}
 Db(const Db&)=delete;
 void exec(const S& sql) {
   char *err=nullptr;
   int rc=sqlite3_exec(db,sql.c_str(),nullptr,nullptr,&err);
   if(rc!=SQLITE_OK){S msg=err?err:"sqlite error";sqlite3_free(err);throw std::runtime_error(msg);}
 }
 int64_t scalar(const S& sql) {
   sqlite3_stmt *stmt=nullptr;
   CHECK(sqlite3_prepare_v2(db,sql.c_str(),-1,&stmt,nullptr)==SQLITE_OK);
   if(sqlite3_step(stmt)!=SQLITE_ROW){sqlite3_finalize(stmt);throw std::runtime_error("missing row");}
   int64_t val=sqlite3_column_int64(stmt,0);CHECK(sqlite3_finalize(stmt)==SQLITE_OK);return val;
 }
 int changes(){return sqlite3_changes(db);}
};
struct Tmp {
 S dir;
 Tmp(){char p[]="/tmp/atto-budget-refinement-XXXXXX";char *d=mkdtemp(p);CHECK(d);dir=d;}
 ~Tmp(){std::error_code e;std::filesystem::remove_all(dir,e);}
 S path() const{return dir+"/ledger.db";}
};
enum Crash { none, before_commit, after_commit };
static void boundary(Db& d,Crash crash){
 if(crash==before_commit){kill(getpid(),SIGKILL);_exit(99);}
 d.exec("COMMIT");
 if(crash==after_commit){kill(getpid(),SIGKILL);_exit(99);}
}
static void seed(const S& path){
 Db d(path);
 d.exec("PRAGMA journal_mode=WAL");
 d.exec("CREATE TABLE account(id INTEGER PRIMARY KEY CHECK(id=1), free INTEGER NOT NULL CHECK(free>=0 AND typeof(free)='integer'), epoch INTEGER NOT NULL CHECK(epoch>0));"
        "INSERT INTO account VALUES(1,3,1);"
        "CREATE TABLE hold(id INTEGER PRIMARY KEY, amount INTEGER NOT NULL CHECK(amount>0 AND typeof(amount)='integer'), phase TEXT NOT NULL CHECK(phase IN ('held','refunded')));");
}
// Numeric values are fixed harness inputs, never external strings.
static bool reserve(const S& path,int id,int amount,int epoch,Crash crash=none){
 CHECK(id>0&&amount>0&&epoch>0);
 Db d(path);d.exec("BEGIN IMMEDIATE");
 if(d.scalar("SELECT count(*) FROM hold WHERE id="+std::to_string(id))!=0){d.exec("ROLLBACK");return false;}
 d.exec("UPDATE account SET free=free-"+std::to_string(amount)+" WHERE id=1 AND epoch="+std::to_string(epoch)+" AND free>="+std::to_string(amount));
 if(d.changes()!=1){d.exec("ROLLBACK");return false;}
 d.exec("INSERT INTO hold VALUES("+std::to_string(id)+","+std::to_string(amount)+",'held')");
 boundary(d,crash);return true;
}
// Definitive refund is a trusted test event; no provider receipt verification.
static bool refund(const S& path,int id,int epoch,Crash crash=none){
 CHECK(id>0&&epoch>0);
 Db d(path);d.exec("BEGIN IMMEDIATE");
 if(d.scalar("SELECT epoch FROM account WHERE id=1")!=epoch ||
    d.scalar("SELECT count(*) FROM hold WHERE phase='held' AND id="+std::to_string(id))!=1){d.exec("ROLLBACK");return false;}
 auto n=d.scalar("SELECT amount FROM hold WHERE id="+std::to_string(id));
 d.exec("UPDATE hold SET phase='refunded' WHERE phase='held' AND id="+std::to_string(id));CHECK(d.changes()==1);
 d.exec("UPDATE account SET free=free+"+std::to_string(n)+" WHERE id=1 AND epoch="+std::to_string(epoch));CHECK(d.changes()==1);
 boundary(d,crash);return true;
}
static void inspect(const S& path,int free,int held,int refunded,int epoch){
 Db d(path);d.exec("BEGIN");
 CHECK(d.scalar("SELECT free FROM account")==free);
 CHECK(d.scalar("SELECT epoch FROM account")==epoch);
 CHECK(d.scalar("SELECT coalesce(sum(amount),0) FROM hold WHERE phase='held'")==held);
 CHECK(d.scalar("SELECT count(*) FROM hold WHERE phase='refunded'")==refunded);
 CHECK(free+held==3);
 d.exec("COMMIT");
}
template<class F> static void killed(F operation){
 pid_t pid=fork();CHECK(pid>=0);
 if(pid==0){try{operation();}catch(...){_exit(98);} _exit(99);}
 int st=0;CHECK(waitpid(pid,&st,0)==pid);
 CHECK(WIFSIGNALED(st)&&WTERMSIG(st)==SIGKILL);
}
static void crash_reserve(){
 Tmp t;auto p=t.path();seed(p);
 killed([&]{reserve(p,1,2,1,before_commit);});inspect(p,3,0,0,1);
 killed([&]{reserve(p,1,2,1,after_commit);});inspect(p,1,2,0,1);
 CHECK(!reserve(p,1,2,1));inspect(p,1,2,0,1);
}
static void crash_refund(){
 Tmp t;auto p=t.path();seed(p);CHECK(reserve(p,1,2,1));
 killed([&]{refund(p,1,1,before_commit);});inspect(p,1,2,0,1);
 killed([&]{refund(p,1,1,after_commit);});inspect(p,3,0,1,1);
 CHECK(!refund(p,1,1));CHECK(!reserve(p,1,2,1));inspect(p,3,0,1,1);
}
static void epoch_fence(){
 Tmp t;auto p=t.path();seed(p);CHECK(reserve(p,1,2,1));
 {Db d(p);d.exec("BEGIN IMMEDIATE");d.exec("UPDATE account SET epoch=2 WHERE epoch=1");CHECK(d.changes()==1);d.exec("COMMIT");}
 CHECK(!refund(p,1,1));CHECK(!reserve(p,2,1,1));inspect(p,1,2,0,2);
 CHECK(refund(p,1,2));inspect(p,3,0,1,2);
}
template<class F> static int race(F op){
 int gate[2];CHECK(pipe(gate)==0);pid_t kids[2];
 for(int i=0;i<2;i++){kids[i]=fork();CHECK(kids[i]>=0);if(kids[i]==0){
   close(gate[1]);char c; if(read(gate[0],&c,1)!=1)_exit(99);close(gate[0]);
   try{_exit(op(i)?0:7);}catch(...){_exit(98);}
 }}
 close(gate[0]);CHECK(write(gate[1],"xx",2)==2);close(gate[1]);
 int accepted=0;
 for(pid_t k:kids){int s;CHECK(waitpid(k,&s,0)==k&&WIFEXITED(s));int rc=WEXITSTATUS(s);CHECK(rc==0||rc==7);accepted+=rc==0;}
 return accepted;
}
static void competing_reservations(){
 Tmp t;auto p=t.path();seed(p);
 CHECK(race([&](int i){return reserve(p,i+1,2,1);})==1);inspect(p,1,2,0,1);
}
static void competing_refunds(){
 Tmp t;auto p=t.path();seed(p);CHECK(reserve(p,1,2,1));
 CHECK(race([&](int){return refund(p,1,1);})==1);inspect(p,3,0,1,1);
}
int main(){try{
 crash_reserve();crash_refund();epoch_fence();
 for(int i=0;i<16;i++){competing_reservations();competing_refunds();}
 std::cout<<"DURABLE_BUDGET_REFERENCE_PASS crash_boundaries=4 replay_fencing=pass races=32\n";
 }catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}}
