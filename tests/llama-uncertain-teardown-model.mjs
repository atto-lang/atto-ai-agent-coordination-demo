// Bounded host abstraction: two slots, two epochs, uncertain creation/retirement.
// Not a refinement proof of the native library; outcome inputs are abstract.
// Run: node tests/llama-uncertain-teardown-model.mjs
function explore(mutant="none"){
  // Two fixed slots, two epochs, one engine; abstract uncertain physical state.
  const initial={phase:"ready",slots:[{epoch:0,state:"empty"},{epoch:0,state:"empty"}]};
  const key=s=>JSON.stringify(s), assert=(ok,msg)=>{if(!ok)throw Error(msg)};
  const actions=[{op:"shutdown"}];
  for(let i=0;i<2;i++)for(let epoch=0;epoch<=2;epoch++){
    for(const op of ["open","step","close"])for(const outcome of ["ok","error","uncertain"])actions.push({op,i,epoch,outcome});
  }
  function step(s,a){
    if(s.phase==="terminal")return s;
    if(s.phase==="uncertain"&&mutant!=="allow_after_uncertain")return s;
    const t={phase:s.phase,slots:s.slots.map(x=>({...x}))};
    if(a.op==="shutdown"){
      if(s.slots.some(x=>x.state!=="empty")&&mutant!=="unload_live")return s;
      t.phase="terminal";return t;
    }
    const x=t.slots[a.i];
    if(a.op==="open"){
      if(x.state!=="empty"||x.epoch===2)return s;
      if(a.outcome==="error")return s;
      if(a.outcome==="uncertain"){if(mutant==="ignore_open_failure")return s;t.phase="uncertain";return t;}
      x.epoch++;x.state="live";return t;
    }
    if(x.state==="empty"||a.epoch!==x.epoch)return s;
    if(a.op==="step"){
      if(x.state!=="live")return s;
      if(a.outcome!=="ok")x.state="poisoned";
      return t;
    }
    if(a.op==="close"){
      if(a.outcome!=="ok"){
        if(mutant==="refund_uncertain")x.state="empty";
        else if(mutant!=="retry_close")t.phase="uncertain";
        return t;
      }
      x.state="empty";return t;
    }
    throw Error("unknown");
  }
  const q=[initial],seen=new Set([key(initial)]);let transitions=0,changes=0;
  for(let j=0;j<q.length;j++){
    const s=q[j];
    for(const a of actions){
      const t=step(s,a);transitions++;const changed=key(t)!==key(s);
      assert(key(s)!==undefined,"state exists");
      if(s.phase!=="ready")assert(!changed,"terminal/uncertain engine changed");
      if(t.phase==="terminal")assert(t.slots.every(x=>x.state==="empty"),"unload with live slot");
      if(s.phase==="ready"&&a.i!==undefined){
        const old=s.slots[a.i],next=t.slots[a.i];
        assert(key(s.slots[1-a.i])===key(t.slots[1-a.i]),"unrelated slot changed");
        if(a.op==="open"&&a.outcome==="uncertain"&&old.state==="empty"&&old.epoch<2)assert(t.phase==="uncertain","uncertain creation not fenced");
        if(a.op==="close"&&old.state!=="empty"&&old.epoch===a.epoch&&a.outcome!=="ok")assert(t.phase==="uncertain"&&next.state===old.state,"uncertain close refunded or retryable");
      }
      if(changed)changes++;
      const k=key(t);if(!seen.has(k)){seen.add(k);q.push(t);}
    }
  }
  return {states:seen.size,transitions,changes};
}

function qualify(){
  const baseline=explore();
  const mutations=["allow_after_uncertain","unload_live","ignore_open_failure","refund_uncertain","retry_close"];
  return {baseline,killed:mutations.map(m=>{let reason;try{explore(m)}catch(e){reason=e.message;}if(!reason)throw Error("surviving mutant "+m);return {m,reason};})};
}

console.log(JSON.stringify(qualify(),null,2));
