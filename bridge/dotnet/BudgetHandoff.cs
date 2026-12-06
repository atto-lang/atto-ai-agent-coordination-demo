using Atto.Workflow;
using static Atto.Workflow.BudgetStore;
static class BudgetHandoff {
    const string T="tenant-a",R="run-1";static readonly string V=new('a',40),D=new('b',64);
    sealed class Host(string phase,string outcome):IPolicy {
        public bool Authorize(Call c){
            if(c.Tenant!=T||c.Run!=R||c.Revision!=V)return false;
            return c.Action switch {
                "inspect_budget"=>true,
                "create_run"=>phase=="claim",
                "activate"=>phase!="inspect",
                "set_budget"=>phase=="claim"&&c.Outcome=="5",
                "accept_budgeted_step"=>phase=="claim"&&c.Outcome=="3"&&c.Step=="a"&&c.Message=="ma"&&c.Key=="ka"&&c.Digest==D,
                "claim_dispatch"=>phase=="claim"&&c.Step=="a"&&c.Key=="ka"&&c.Digest==D,
                "reconcile"=>(phase=="settle"||phase=="race"||phase=="settle_pause")&&c.Step=="a",
                _=>false
            };
        }
        public bool Verify(Call r)=>(phase=="settle"||phase=="race"||phase=="settle_pause")&&r.Tenant==T&&r.Run==R&&r.Revision==V&&r.Step=="a"&&r.Key=="ka"&&r.Digest==D&&r.Outcome==outcome&&r.Receipt=="receipt-a";
    }
    static void Require(bool b){if(!b)throw new Exception("handoff invariant");}
    static void Expect(int status,Action f){try{f();throw new Exception("expected denial");}catch(Failure e){Require(e.Status==status);}}
    static void Snapshot(BudgetStore s,long free,long held,long spent){Require(s.Inspect(T,R,V)==new Budget(5,free,held,spent));}
    public static void Run(string[] a){
        string phase=a[0],outcome=a[2];Require(outcome=="committed"||outcome=="not_applied");
        using var s=BudgetStore.Open(a[1],new Host(phase,outcome));
        if(phase=="claim"){
            s.Create(T,R,V);var l=s.Activate(T,R,V,0);
            long v=s.SetBudget(T,R,V,l.Epoch,l.Version,5);
            v=s.Reserve(T,R,V,l.Epoch,v,"a","ma","ka",D,3);
            v=s.Claim(T,R,V,l.Epoch,v,"a","ka",D);Snapshot(s,2,3,0);
            Console.WriteLine($"CLAIMED {l.Epoch} {v}");Console.Out.Flush();
            Thread.Sleep(60000);throw new Exception("expected supervisor kill");
        }
        if(phase=="settle"||phase=="race"||phase=="activate_pause"||phase=="settle_pause"){
            long epoch=long.Parse(a[3]),version=long.Parse(a[4]);Snapshot(s,2,3,0);
            bool race=phase=="race";
            if(race){Console.WriteLine("READY");Console.Out.Flush();Require(Console.ReadLine()=="GO");}
            (long Epoch,long Version) l;
            try{l=s.Activate(T,R,V,epoch);}
            catch(Failure e) when(race&&e.Status==Fenced){Console.WriteLine("RACE_FENCED");return;}
            Require(l.Epoch==epoch+1);
            if(phase=="activate_pause"){
                Snapshot(s,2,3,0); Console.WriteLine($"ACTIVATED {l.Epoch} {l.Version}"); Console.Out.Flush();
                Thread.Sleep(60000);throw new Exception("expected supervisor kill");
            }
            Expect(Unauthorized,()=>s.Claim(T,R,V,l.Epoch,l.Version,"a","ka",D));
            Expect(Fenced,()=>s.Reconcile(T,R,V,epoch,version,"a",outcome,"receipt-a"));
            Expect(Unauthorized,()=>s.Reconcile(T,R,V,l.Epoch,l.Version,"a",outcome,"wrong-receipt"));
            Snapshot(s,2,3,0);
            long n=s.Reconcile(T,R,V,l.Epoch,l.Version,"a",outcome,"receipt-a");
            Expect(Fenced,()=>s.Reconcile(T,R,V,l.Epoch,n,"a",outcome,"receipt-a"));
            if(phase=="settle_pause"){
                Snapshot(s,outcome=="committed"?2:5,0,outcome=="committed"?3:0);
                Console.WriteLine($"SETTLED {l.Epoch} {n}"); Console.Out.Flush();
                Thread.Sleep(60000);throw new Exception("expected supervisor kill");
            }
        }else Require(phase=="inspect");
        Snapshot(s,outcome=="committed"?2:5,0,outcome=="committed"?3:0);
        Console.WriteLine("HANDOFF_"+phase.ToUpperInvariant()+"_PASS "+outcome);
    }
}
