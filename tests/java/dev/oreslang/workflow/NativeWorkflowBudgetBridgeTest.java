package dev.oreslang.workflow;
import java.nio.file.Files;
import java.nio.file.Path;
import static dev.oreslang.workflow.NativeWorkflowStore.*;

public final class NativeWorkflowBudgetBridgeTest {
    static final String T="tenant-a",R="run-1",V="a".repeat(40),D="b".repeat(64);
    static final class Host implements Policy {
        String amount="";
        boolean receipt=false, rejectDispatch=false, reenter=false;
        NativeWorkflowStore store;
        public boolean authorize(Call c) {
            if(reenter && c.action().equals("inspect_budget")) { store.close(); }
            if(!T.equals(c.tenant())||!R.equals(c.run())||!V.equals(c.revision())) return false;
            if(c.action().equals("set_budget")||c.action().equals("accept_budgeted_step")) return amount.equals(c.outcome());
            return !rejectDispatch||!c.action().equals("claim_dispatch");
        }
        public boolean verifyReceipt(Receipt r) {
            return receipt && T.equals(r.tenant())&&R.equals(r.run())&&V.equals(r.revision())&&
              "a".equals(r.step())&&"ka".equals(r.effectKey())&&D.equals(r.digest())&&
              "not_applied".equals(r.outcome())&&"ra".equals(r.receipt());
        }
    }
    static void check(boolean b){if(!b)throw new AssertionError();}
    static void expect(int status,Runnable r){try{r.run();throw new AssertionError("expected denial");}catch(StorageException e){check(e.status==status);}}
    static void snapshot(NativeWorkflowStore s,long cap,long free,long held,long spent){check(s.inspectBudget(T,R,V).equals(new Budget(cap,free,held,spent)));}
    public static void main(String[] args)throws Exception {
        Path dir=Files.createTempDirectory("atto-jni-budget-");
        Host p=new Host();long cap=Long.MAX_VALUE;
        long epoch,version;
        try(var s=NativeWorkflowStore.open(dir,p)){
            p.store=s;s.createRun(T,R,V);var lease=s.activate(T,R,V,0);epoch=lease.epoch();
            p.amount=Long.toString(cap);long v=s.setBudget(T,R,V,epoch,lease.version(),cap);
            snapshot(s,cap,cap,0,0);
            p.amount="1";
            expect(UNAUTHORIZED,()->s.acceptBudgetedStep(T,R,V,epoch,v,"a","ma","ka",D,cap));
            p.amount=Long.toString(cap);long reserved=s.acceptBudgetedStep(T,R,V,epoch,v,"a","ma","ka",D,cap);
            snapshot(s,cap,0,cap,0);
            p.amount="1";expect(BUDGET_EXHAUSTED,()->s.acceptBudgetedStep(T,R,V,epoch,reserved,"b","mb","kb",D,1));
            version=s.claimDispatch(T,R,V,epoch,reserved,"a","ka",D);
            expect(UNAUTHORIZED,()->s.reconcile(T,R,V,epoch,version,"a","not_applied","ra"));
            p.reenter=true;expect(UNAUTHORIZED,()->s.inspectBudget(T,R,V));p.reenter=false;
            snapshot(s,cap,0,cap,0);
        }
        try(var s=NativeWorkflowStore.open(dir,p)){
            p.store=s;snapshot(s,cap,0,cap,0);var next=s.activate(T,R,V,epoch);
            p.rejectDispatch=true;p.receipt=true;
            expect(UNAUTHORIZED,()->s.claimDispatch(T,R,V,next.epoch(),next.version(),"a","ka",D));
            expect(FENCED,()->s.reconcile(T,R,V,epoch,version,"a","not_applied","ra"));
            long v=s.reconcile(T,R,V,next.epoch(),next.version(),"a","not_applied","ra");
            snapshot(s,cap,cap,0,0);
            expect(FENCED,()->s.reconcile(T,R,V,next.epoch(),v,"a","not_applied","ra"));
        }
        try(var s=NativeWorkflowStore.open(dir,p)){snapshot(s,cap,cap,0,0);}
        System.out.println("JNI_BUDGET_BRIDGE_PASS max_i64=1 epoch=1 refund=1 recursive_close_denied=1 reopen=1");
    }
}
