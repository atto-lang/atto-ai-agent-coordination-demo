// Bounded host reference, not actual GPU or Atto guest execution.
// Two isolated actor slots, two incarnations each, one shared immutable model.
// Device completion and wiping are abstract trusted events, not authenticated in this model.
// Run: node tests/inference-physical-lifetime-model.mjs
function verifyPhysicalLifetime(mutation="none") {
  const assert=(ok,msg)=>{if(!ok)throw Error(msg)};
  // Each slot has a fixed actor identity, one allocation, two bounded incarnations.
  // One common immutable model: one physical page per live slot, capacity two.
  const initial={model:"loaded",slots:[0,1].map(()=>({epoch:0,phase:"empty",charged:false,device:false,dirty:false,visible:false}))};
  const key=s=>JSON.stringify(s);
  const actions=[{op:"retire"},{op:"unload"}];
  for(let i=0;i<2;i++)for(let epoch=0;epoch<=2;epoch++){
    for(const op of ["open","start","cancel","complete","wipe","release","publish","read"]) {
      for(const caller of [0,1]) actions.push({op,i,epoch,caller});
    }
  }
  function step(s,a){
    const t={model:s.model,slots:s.slots.map(x=>({...x}))};
    if(a.op==="retire"){if(s.model==="loaded")t.model="retiring";return t;}
    if(a.op==="unload"){if(s.model==="retiring"&&(mutation==="unload_live"||s.slots.every(x=>!x.charged)))t.model="unloaded";return t;}
    const x=s.slots[a.i],y=t.slots[a.i];
    if(a.caller!==a.i&&mutation!=="foreign_actor")return s;
    if(a.epoch!==x.epoch&&mutation!=="stale_epoch")return s;
    switch(a.op){
      case "open":
        if(s.model!=="loaded"||x.phase!=="empty"||x.epoch===2)return s;
        Object.assign(y,{epoch:x.epoch+1,phase:"ready",charged:true,device:false,dirty:false,visible:false});break;
      case "start":
        if(s.model!=="loaded"||x.phase!=="ready")return s;
        Object.assign(y,{phase:"running",device:true,dirty:true});break;
      case "cancel":
        if(x.phase==="ready"||x.phase==="done")Object.assign(y,{phase:"cancelled",visible:false});
        else if(x.phase==="running")Object.assign(y,{phase:"cancelling",visible:false,...(mutation==="cancel_refund"?{charged:false}:{})});
        else return s;break;
      case "complete":
        if(x.phase==="running")Object.assign(y,{phase:"done",device:false});
        else if(x.phase==="cancelling")Object.assign(y,{phase:"cancelled",device:false});
        else return s;break;
      case "publish":
        if(x.phase!=="done"&&!(mutation==="publish_cancelled"&&x.phase==="cancelled"))return s;
        y.visible=true;break;
      case "wipe":
        if((x.device&&mutation!=="wipe_running")||!x.charged||!x.dirty||!["done","cancelled","cancelling","running"].includes(x.phase))return s;
        y.dirty=false;y.visible=false;y.phase="wiped";break;
      case "release":
        if(!x.charged||x.device||(x.dirty&&mutation!=="skip_wipe")||!["wiped","cancelled","ready","done"].includes(x.phase))return s;
        Object.assign(y,{phase:"empty",charged:false,device:false,dirty:mutation==="skip_wipe"?x.dirty:false,visible:false});break;
      case "read":
        // Observational reply: never exposes device buffers or another actor's context.
        return {state:s,read:x.visible&&x.phase==="done"?a.i:null};
      default:throw Error("unknown operation");
    }
    return t;
  }
  function inv(s){
    assert(s.slots.filter(x=>x.charged).length<=2,"physical capacity");
    for(const x of s.slots){
      assert(x.epoch>=0&&x.epoch<=2,"epoch bound");
      assert(!x.device||x.charged,"device use without reservation");
      assert(!x.dirty||x.charged,"dirty unowned buffer");
      assert(!x.device||["running","cancelling"].includes(x.phase),"wipe/reuse while device active");
      assert(!x.visible||x.phase==="done","stale publication");
      assert((x.phase==="empty")===!x.charged,"reservation conservation");
      assert(s.model!=="unloaded"||!x.charged,"model unload with live session");
    }
  }
  const seen=new Set([key(initial)]),queue=[initial];let transitions=0,changed=0,reads=0;
  for(let j=0;j<queue.length;j++){
    const s=queue[j];inv(s);
    for(const a of actions){
      const raw=step(s,a), t=raw.state??raw;transitions++;
      inv(t);
      if(a.i!==undefined){
        const x=s.slots[a.i],y=t.slots[a.i],valid=a.caller===a.i&&a.epoch===x.epoch;
        assert(key(s.slots[1-a.i])===key(t.slots[1-a.i]),"unrelated actor modified");
        if(!valid)assert(key(s)===key(t)&&raw.read==null,"foreign or stale authority");
        if(a.op==="read"){assert((raw.read??null)===(valid&&x.visible&&x.phase==="done"?a.i:null),"read isolation");if(raw.read!=null)reads++;}
        if(a.op==="cancel")assert(!x.device||y.device,"cancel pretended device completed");
        if(a.op==="release"&&x.charged&&!y.charged)assert(!x.device&&!x.dirty,"release before completion and wipe");
        if(y.epoch!==x.epoch)assert(a.op==="open"&&x.phase==="empty"&&!x.dirty&&y.epoch===x.epoch+1,"unsafe slot reuse");
      }
      if(s.model!=="loaded")assert(t.model!=="loaded","model resurrected");
      if(s.model==="retiring"&&t.model==="unloaded")assert(s.slots.every(x=>!x.charged),"unload before last session release");
      const k=key(t);if(k!==key(s))changed++;
      if(!seen.has(k)){seen.add(k);queue.push(t);}
    }
  }
  return {states:seen.size,transitions,changed,reads};
}

function qualify(){
  const baseline=verifyPhysicalLifetime();
  const mutations=["foreign_actor","stale_epoch","cancel_refund","publish_cancelled","wipe_running","skip_wipe","unload_live"];
  const killed=mutations.map(m=>{let reason;try{verifyPhysicalLifetime(m)}catch(e){reason=e.message}if(!reason)throw Error("surviving mutant "+m);return {m,reason}});
  return {baseline,killed};
}

console.log(JSON.stringify(qualify(), null, 2));
