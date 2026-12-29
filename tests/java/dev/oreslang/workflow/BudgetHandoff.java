package dev.oreslang.workflow;
import java.nio.file.Path;
import static dev.oreslang.workflow.NativeWorkflowStore.*;

public final class BudgetHandoff {
    static final String T="tenant-a",R="run-1",V="a".repeat(40),D="b".repeat(64);
    static final class Host implements Policy {
        final String phase,outcome;
        Host(String p,String o){phase=p;outcome=o;}
        public boolean authorize(Call c){
            if(!T.equals(c.tenant())||!R.equals(c.run())||!V.equals(c.revision()))return false;
            return switch(c.action()){
                case "inspect_budget" -> true;
                case "create_run" -> phase.equals("claim");
                case "activate" -> !phase.equals("inspect");
                case "set_budget" -> phase.equals("claim")&&"5".equals(c.outcome());
                case "accept_budgeted_step" -> phase.equals("claim")&&"3".equals(c.outcome())&&"a".equals(c.step())&&"ma".equals(c.messageId())&&"ka".equals(c.effectKey())&&D.equals(c.digest());
                case "claim_dispatch" -> phase.equals("claim")&&"a".equals(c.step())&&"ka".equals(c.effectKey())&&D.equals(c.digest());
                case "reconcile" -> (phase.equals("settle")||phase.equals("race")||phase.equals("settle_pause"))&&"a".equals(c.step());
                default -> false;
            };
        }
        public boolean verifyReceipt(Receipt r){
            return (phase.equals("settle")||phase.equals("race")||phase.equals("settle_pause"))&&T.equals(r.tenant())&&R.equals(r.run())&&V.equals(r.revision())&&"a".equals(r.step())&&"ka".equals(r.effectKey())&&D.equals(r.digest())&&outcome.equals(r.outcome())&&"receipt-a".equals(r.receipt());
        }
    }
    static void require(boolean b){if(!b)throw new AssertionError("handoff invariant");}
    static void expect(int status,Runnable f){try{f.run();throw new AssertionError("expected denial");}catch(StorageException e){require(e.status==status);}}
    static void snapshot(NativeWorkflowStore s,long free,long held,long spent){require(s.inspectBudget(T,R,V).equals(new Budget(5,free,held,spent)));}
    public static void main(String[] a)throws Exception{
        String phase=a[0],outcome=a[2];require(outcome.equals("committed")||outcome.equals("not_applied"));
        try(var s=NativeWorkflowStore.open(Path.of(a[1]),new Host(phase,outcome))){
            if(phase.equals("claim")){
                s.createRun(T,R,V);var l=s.activate(T,R,V,0);
                long v=s.setBudget(T,R,V,l.epoch(),l.version(),5);
                v=s.acceptBudgetedStep(T,R,V,l.epoch(),v,"a","ma","ka",D,3);
                v=s.claimDispatch(T,R,V,l.epoch(),v,"a","ka",D);snapshot(s,2,3,0);
                System.out.println("CLAIMED "+l.epoch()+" "+v);System.out.flush();
                Thread.sleep(60000);throw new AssertionError("expected supervisor kill");
            }
            if(phase.equals("settle")||phase.equals("race")||phase.equals("activate_pause")||phase.equals("settle_pause")){
                long epoch=Long.parseLong(a[3]),version=Long.parseLong(a[4]);
                snapshot(s,2,3,0);
                boolean race=phase.equals("race");
                if(race){
                    System.out.println("READY");System.out.flush();
                    require("GO".equals(new java.io.BufferedReader(new java.io.InputStreamReader(System.in)).readLine()));
                }
                Lease l;
                try {l=s.activate(T,R,V,epoch);}
                catch(StorageException e){if(race&&e.status==FENCED){System.out.println("RACE_FENCED");return;}throw e;}
                require(l.epoch()==epoch+1);
                if(phase.equals("activate_pause")){
                    snapshot(s,2,3,0);System.out.println("ACTIVATED "+l.epoch()+" "+l.version());System.out.flush();
                    Thread.sleep(60000);throw new AssertionError("expected supervisor kill");
                }
                expect(UNAUTHORIZED,()->s.claimDispatch(T,R,V,l.epoch(),l.version(),"a","ka",D));
                expect(FENCED,()->s.reconcile(T,R,V,epoch,version,"a",outcome,"receipt-a"));
                expect(UNAUTHORIZED,()->s.reconcile(T,R,V,l.epoch(),l.version(),"a",outcome,"wrong-receipt"));
                snapshot(s,2,3,0);
                long n=s.reconcile(T,R,V,l.epoch(),l.version(),"a",outcome,"receipt-a");
                expect(FENCED,()->s.reconcile(T,R,V,l.epoch(),n,"a",outcome,"receipt-a"));
                if(phase.equals("settle_pause")){
                    snapshot(s,outcome.equals("committed")?2:5,0,outcome.equals("committed")?3:0);
                    System.out.println("SETTLED "+l.epoch()+" "+n);System.out.flush();
                    Thread.sleep(60000);throw new AssertionError("expected supervisor kill");
                }
            }else require(phase.equals("inspect"));
            snapshot(s,outcome.equals("committed")?2:5,0,outcome.equals("committed")?3:0);
            System.out.println("HANDOFF_"+phase.toUpperCase(java.util.Locale.ROOT)+"_PASS "+outcome);
        }
    }
}
