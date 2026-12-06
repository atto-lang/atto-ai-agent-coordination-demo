# Trusted test harness; independent processes, one private local database per case.
import os, pathlib, re, selectors, signal, subprocess, sys, tempfile

def run():
    java = [sys.argv[1], "-Xcheck:jni", "-Djava.library.path="+sys.argv[2], "-cp", sys.argv[3], "dev.oreslang.workflow.BudgetHandoff"]
    net = [sys.argv[4]]
    for first,second,tag in [(java,net,"java-to-nativeaot"),(net,java,"nativeaot-to-java")]:
        for outcome in ("committed","not_applied"):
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
                result=subprocess.run(second+["settle",directory,outcome,*match.groups()],check=True,capture_output=True,text=True,timeout=30)
                if result.stdout.strip()!="HANDOFF_SETTLE_PASS "+outcome: raise AssertionError(result.stdout)
                result=subprocess.run(first+["inspect",directory,outcome],check=True,capture_output=True,text=True,timeout=30)
                if result.stdout.strip()!="HANDOFF_INSPECT_PASS "+outcome: raise AssertionError(result.stdout)
                print("CROSS_RUNTIME_HANDOFF_PASS",tag,outcome,flush=True)
    print("CROSS_RUNTIME_HANDOFF_TOTAL cases=4 kills=4 settle=4 reopen=4")
if __name__=="__main__":run()
