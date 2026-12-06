# Trusted test harness; independent processes, one private local database per case.
import os, pathlib, re, selectors, signal, subprocess, sys, tempfile

def race_recover(java,net,directory,outcome,lease):
    children=[]
    try:
        for cmd in (java,net):
            child=subprocess.Popen(cmd+["race",directory,outcome,*lease],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
            children.append(child)
        for child in children:
            with selectors.DefaultSelector() as sel:
                sel.register(child.stdout,selectors.EVENT_READ)
                if not sel.select(30): raise AssertionError("race readiness timeout")
                if child.stdout.readline().strip()!="READY": raise AssertionError("not ready")
        for child in children:
            child.stdin.write("GO\n");child.stdin.flush()
        results=[]
        for child in children:
            output,_=child.communicate(timeout=30)
            if child.returncode!=0: raise AssertionError("race process failed")
            results.append(output.strip())
        if sorted(results)!=sorted(["RACE_FENCED","HANDOFF_RACE_PASS "+outcome]):
            raise AssertionError("not exactly one recovery winner: "+repr(results))
        return "java" if results[0].startswith("HANDOFF_RACE_PASS") else "nativeaot"
    finally:
        for child in children:
            if child.poll() is None: child.kill();child.wait(timeout=10)
            if child.stdin: child.stdin.close()
            if child.stdout: child.stdout.close()

def run():
    java = [sys.argv[1], "-Xcheck:jni", "-Djava.library.path="+sys.argv[2], "-cp", sys.argv[3], "dev.oreslang.workflow.BudgetHandoff"]
    net = [sys.argv[4]]
    wins={"java":0,"nativeaot":0}
    for first,second,tag in [(java,net,"java-to-nativeaot"),(net,java,"nativeaot-to-java")]:
        for outcome,round_id in ((o,i) for o in ("committed","not_applied") for i in range(9)):
            with tempfile.TemporaryDirectory(prefix="atto-handoff-") as directory:
                os.chmod(directory,0o700)
                with subprocess.Popen(first+["claim",directory,outcome],stdout=subprocess.PIPE,text=True) as child:
                    try:
                        with selectors.DefaultSelector() as sel:
                            sel.register(child.stdout,selectors.EVENT_READ)
                            if not sel.select(30): raise AssertionError("claim timeout")
                            line=child.stdout.readline().strip()
                        match=re.fullmatch(r"CLAIMED ([1-9][0-9]*) ([1-9][0-9]*)",line)
                        if not match: raise AssertionError("missing durable claim: "+line)
                        if child.poll() is not None: raise AssertionError("claimant exited before kill")
                        child.kill()
                        if child.wait(timeout=10)!=-signal.SIGKILL: raise AssertionError("not SIGKILL")
                    finally:
                        if child.poll() is None: child.kill();child.wait(timeout=10)
                if round_id==0:
                    result=subprocess.run(second+["settle",directory,outcome,*match.groups()],check=True,capture_output=True,text=True,timeout=30)
                    if result.stdout.strip()!="HANDOFF_SETTLE_PASS "+outcome: raise AssertionError(result.stdout)
                else:
                    winner=race_recover(java,net,directory,outcome,match.groups())
                    wins[winner]+=1
                    print("CROSS_RUNTIME_RECOVERY_RACE_PASS",tag,outcome,round_id,winner,flush=True)
                result=subprocess.run(first+["inspect",directory,outcome],check=True,capture_output=True,text=True,timeout=30)
                if result.stdout.strip()!="HANDOFF_INSPECT_PASS "+outcome: raise AssertionError(result.stdout)
                if round_id==0: print("CROSS_RUNTIME_HANDOFF_PASS",tag,outcome,flush=True)
    if sum(wins.values())!=32: raise AssertionError(wins)
    print("CROSS_RUNTIME_HANDOFF_TOTAL cases=4 kills=4 settle=4 reopen=4")
    print("CROSS_RUNTIME_RECOVERY_RACE_TOTAL races=32 kills=32 winners=32 fenced=32 reopen=32")
    print("RECOVERY_WIN_DISTRIBUTION",wins)
if __name__=="__main__":run()
