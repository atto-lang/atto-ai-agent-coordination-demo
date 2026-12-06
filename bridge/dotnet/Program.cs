using Atto.Workflow;
using static Atto.Workflow.BudgetStore;
static class Program {
    const string T="tenant-a",R="run-1";static readonly string V=new('a',40),D=new('b',64);
    sealed class Policy:IPolicy {
        public string Amount="";public bool Receipt,RejectDispatch,Reenter;
        public BudgetStore? Store;
        public bool Authorize(Call c){
            if(Reenter&&c.Action=="inspect_budget")Store!.Dispose();
            if(c.Tenant!=T||c.Run!=R||c.Revision!=V)return false;
            if(c.Action=="set_budget"||c.Action=="accept_budgeted_step")return c.Outcome==Amount;
            return !RejectDispatch||c.Action!="claim_dispatch";
        }
        public bool Verify(Call c)=>Receipt&&c.Tenant==T&&c.Run==R&&c.Revision==V&&c.Step=="a"&&c.Key=="ka"&&c.Digest==D&&c.Outcome=="not_applied"&&c.Receipt=="ra";
    }
    static void Check(bool b){if(!b)throw new Exception("assertion failed");}
    static void Expect(int status,Action f){try{f();throw new Exception("expected denial");}catch(Failure e){Check(e.Status==status);}}
    static void Main(string[] args){
        if(args.Length!=0){BudgetHandoff.Run(args);return;}
        if(!OperatingSystem.IsLinux())throw new PlatformNotSupportedException();
        var dir=Directory.CreateTempSubdirectory("atto-dotnet-budget-").FullName;
        try{
            var p=new Policy();const long cap=long.MaxValue;long epoch,version;
            using(var s=BudgetStore.Open(dir,p)){
                p.Store=s;s.Create(T,R,V);var l=s.Activate(T,R,V,0);epoch=l.Epoch;
                p.Amount=cap.ToString(System.Globalization.CultureInfo.InvariantCulture);
                long v=s.SetBudget(T,R,V,epoch,l.Version,cap);
                Check(s.Inspect(T,R,V)==new Budget(cap,cap,0,0));
                p.Amount="1";Expect(Unauthorized,()=>s.Reserve(T,R,V,epoch,v,"a","ma","ka",D,cap));
                p.Amount=cap.ToString(System.Globalization.CultureInfo.InvariantCulture);
                long held=s.Reserve(T,R,V,epoch,v,"a","ma","ka",D,cap);
                Check(s.Inspect(T,R,V)==new Budget(cap,0,cap,0));
                p.Amount="1";Expect(Exhausted,()=>s.Reserve(T,R,V,epoch,held,"b","mb","kb",D,1));
                version=s.Claim(T,R,V,epoch,held,"a","ka",D);
                Expect(Unauthorized,()=>s.Reconcile(T,R,V,epoch,version,"a","not_applied","ra"));
                p.Reenter=true;Expect(Unauthorized,()=>s.Inspect(T,R,V));p.Reenter=false;
                Check(s.Inspect(T,R,V)==new Budget(cap,0,cap,0));
            }
            using(var s=BudgetStore.Open(dir,p)){
                p.Store=s;Check(s.Inspect(T,R,V)==new Budget(cap,0,cap,0));var l=s.Activate(T,R,V,epoch);
                p.Receipt=true;p.RejectDispatch=true;
                Expect(Unauthorized,()=>s.Claim(T,R,V,l.Epoch,l.Version,"a","ka",D));
                Expect(Fenced,()=>s.Reconcile(T,R,V,epoch,version,"a","not_applied","ra"));
                long n=s.Reconcile(T,R,V,l.Epoch,l.Version,"a","not_applied","ra");
                Check(s.Inspect(T,R,V)==new Budget(cap,cap,0,0));
                Expect(Fenced,()=>s.Reconcile(T,R,V,l.Epoch,n,"a","not_applied","ra"));
                try{s.Inspect(T+"\0suffix",R,V);throw new Exception("NUL accepted");}catch(ArgumentException){}
            }
            using(var s=BudgetStore.Open(dir,p)){Check(s.Inspect(T,R,V)==new Budget(cap,cap,0,0));s.Dispose();try{s.Inspect(T,R,V);throw new Exception("closed handle accepted");}catch(ObjectDisposedException){}}
            Console.WriteLine("DOTNET_BUDGET_BRIDGE_PASS max_i64=1 epoch=1 refund=1 recursive_close_denied=1 reopen=1 nul_denied=1 closed_denied=1");
        }finally{Directory.Delete(dir,true);}
    }
}
