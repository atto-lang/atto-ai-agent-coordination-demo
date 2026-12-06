# Trusted test harness; independent processes, one private local database per case.
import os, re, selectors, signal, subprocess, sys, tempfile, time

def read_control_line(stream, timeout=30, max_bytes=128):
    # A readable pipe can contain only a partial line. Bound the whole frame,
    # not merely the wait for its first byte. Never consume post-frame output.
    deadline=time.monotonic()+timeout
    data=bytearray()
    with selectors.DefaultSelector() as sel:
        sel.register(stream,selectors.EVENT_READ)
        while len(data)<max_bytes:
            remaining=deadline-time.monotonic()
            if remaining<=0 or not sel.select(remaining):
                raise AssertionError("control line timeout")
            part=os.read(stream.fileno(),1)
            if not part: raise AssertionError("incomplete control line")
            if part==b"\n":
                try: return data.decode("ascii").strip()
                except UnicodeDecodeError as e: raise AssertionError("non-ASCII control line") from e
            data.extend(part)
    raise AssertionError("oversized control line")

def race_recover(java,net,directory,outcome,lease,ordered=None):
    children=[]
    try:
        for cmd in (java,net):
            child=subprocess.Popen(cmd+["race",directory,outcome,*lease],stdin=subprocess.PIPE,stdout=subprocess.PIPE,text=True)
            children.append(child)
        for child in children:
            if read_control_line(child.stdout)!="READY": raise AssertionError("not ready")
        results=[None,None]
        def release(index):
            children[index].stdin.write("GO\n");children[index].stdin.flush()
        def collect(index):
            output,_=children[index].communicate(timeout=30)
            if children[index].returncode!=0: raise AssertionError("recovery process failed")
            results[index]=output.strip()
        if ordered is None:
            for index in (0,1): release(index)
            for index in (0,1): collect(index)
        else:
            # Both processes observed the held reservation before READY.
            # Force each winner in turn; this is an ordered control, not a race.
            release(ordered);collect(ordered)
            if results[ordered]!="HANDOFF_RACE_PASS "+outcome:
                raise AssertionError("ordered winner failed: "+repr(results))
            release(1-ordered);collect(1-ordered)
        if sorted(results)!=sorted(["RACE_FENCED","HANDOFF_RACE_PASS "+outcome]):
            raise AssertionError("not exactly one recovery winner: "+repr(results))
        return "java" if results[0].startswith("HANDOFF_RACE_PASS") else "nativeaot"
    finally:
        for child in children:
            if child.poll() is None: child.kill();child.wait(timeout=10)
            if child.stdin: child.stdin.close()
            if child.stdout: child.stdout.close()


def kill_at(cmd, phase, directory, outcome, marker, lease=()):
    with subprocess.Popen(cmd+[phase,directory,outcome,*lease],stdout=subprocess.PIPE,text=True) as child:
        try:
            line=read_control_line(child.stdout)
            match=re.fullmatch(marker+r" ([1-9][0-9]*) ([1-9][0-9]*)",line)
            if not match: raise AssertionError("missing committed boundary: "+line)
            if child.poll() is not None: raise AssertionError("boundary process already exited")
            child.kill()
            if child.wait(timeout=10)!=-signal.SIGKILL: raise AssertionError("not SIGKILL")
            return match.groups()
        finally:
            if child.poll() is None: child.kill();child.wait(timeout=10)

def additional_crash_windows(java,net):
    cases=0
    for first,second,tag in [(java,net,"java-to-nativeaot"),(net,java,"nativeaot-to-java")]:
        for outcome in ("committed","not_applied"):
            for phase,marker in (("activate_pause","ACTIVATED"),("settle_pause","SETTLED")):
                with tempfile.TemporaryDirectory(prefix="atto-handoff-boundary-") as directory:
                    os.chmod(directory,0o700)
                    old=kill_at(first,"claim",directory,outcome,"CLAIMED")
                    new=kill_at(second,phase,directory,outcome,marker,old)
                    if int(new[0])!=int(old[0])+1: raise AssertionError("wrong generation")
                    if phase=="activate_pause":
                        result=subprocess.run(first+["settle",directory,outcome,*new],check=True,capture_output=True,text=True,timeout=30)
                        if result.stdout.strip()!="HANDOFF_SETTLE_PASS "+outcome: raise AssertionError(result.stdout)
                    for cmd in (first,second):
                        result=subprocess.run(cmd+["inspect",directory,outcome],check=True,capture_output=True,text=True,timeout=30)
                        if result.stdout.strip()!="HANDOFF_INSPECT_PASS "+outcome: raise AssertionError(result.stdout)
                    cases+=1
                    print("CROSS_RUNTIME_CRASH_WINDOW_PASS",tag,outcome,phase,flush=True)
    if cases!=8: raise AssertionError(cases)
    print("CROSS_RUNTIME_CRASH_WINDOW_TOTAL cases=8 kills=16 reopen=16",flush=True)

def run():
    java = [sys.argv[1], "-Xcheck:jni", "-Djava.library.path="+sys.argv[2], "-cp", sys.argv[3], "dev.oreslang.workflow.BudgetHandoff"]
    net = [sys.argv[4]]
    wins={"java":0,"nativeaot":0}
    controlled={"java":0,"nativeaot":0}
    for first,second,tag in [(java,net,"java-to-nativeaot"),(net,java,"nativeaot-to-java")]:
        for outcome,round_id in ((o,i) for o in ("committed","not_applied") for i in range(11)):
            with tempfile.TemporaryDirectory(prefix="atto-handoff-") as directory:
                os.chmod(directory,0o700)
                with subprocess.Popen(first+["claim",directory,outcome],stdout=subprocess.PIPE,text=True) as child:
                    try:
                        line=read_control_line(child.stdout)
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
                elif round_id<9:
                    winner=race_recover(java,net,directory,outcome,match.groups())
                else:
                    order=round_id-9
                    winner=race_recover(java,net,directory,outcome,match.groups(),ordered=order)
                    if winner!=("java","nativeaot")[order]: raise AssertionError("wrong ordered winner")
                result=subprocess.run(first+["inspect",directory,outcome],check=True,capture_output=True,text=True,timeout=30)
                if result.stdout.strip()!="HANDOFF_INSPECT_PASS "+outcome: raise AssertionError(result.stdout)
                if round_id==0:
                    print("CROSS_RUNTIME_HANDOFF_PASS",tag,outcome,flush=True)
                elif round_id<9:
                    wins[winner]+=1
                    print("CROSS_RUNTIME_RECOVERY_RACE_PASS",tag,outcome,round_id,winner,flush=True)
                else:
                    controlled[winner]+=1
                    print("CROSS_RUNTIME_ORDERED_RECOVERY_PASS",tag,outcome,winner,flush=True)
    if sum(wins.values())!=32: raise AssertionError(wins)
    if controlled!={"java":4,"nativeaot":4}: raise AssertionError(controlled)
    print("CROSS_RUNTIME_HANDOFF_TOTAL cases=4 kills=4 settle=4 reopen=4")
    print("CROSS_RUNTIME_RECOVERY_RACE_TOTAL races=32 kills=32 winners=32 fenced=32 reopen=32")
    print("RECOVERY_WIN_DISTRIBUTION",wins)
    print("CROSS_RUNTIME_ORDERED_RECOVERY_TOTAL cases=8 java=4 nativeaot=4 fenced=8 kills=8 reopen=8")
    additional_crash_windows(java,net)
if __name__=="__main__":run()
