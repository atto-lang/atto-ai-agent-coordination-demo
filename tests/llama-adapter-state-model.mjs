// Bounded host abstraction: two slots, two epochs, two tokens, atomic serialized turns.
// Not a refinement proof of the C++ adapter or a real llama.cpp execution.
function explore(mut="none"){
  const initial={engine:0,slots:[{epoch:0,owner:0,count:0,poison:false},{epoch:0,owner:0,count:0,poison:false}]};
  const key=JSON.stringify,check=(v,m)=>{if(!v)throw Error(m)};
  const actions=[{op:"load"},{op:"badload"},{op:"shutdown"}];
  for(let slot=0;slot<2;slot++)for(let owner=1;owner<=2;owner++)for(let epoch=0;epoch<=2;epoch++)for(const op of ["open","step","fail","close"])actions.push({op,slot,owner,epoch});
  function step(s,a){
    const t={engine:s.engine,slots:s.slots.map(x=>({...x}))};
    if(a.op==="load"||a.op==="badload"){if(s.engine===0)t.engine=a.op==="load"?1:2;return t;}
    if(a.op==="shutdown"){if((s.engine===1||s.engine===2)&&(mut==="shutdown_live"||s.slots.every(x=>!x.owner)))t.engine=3;return t;}
    const x=s.slots[a.slot],y=t.slots[a.slot];
    if(a.op==="open"){if(s.engine!==1||x.owner||x.epoch===2)return s;Object.assign(y,{epoch:x.epoch+1,owner:a.owner,count:0,poison:false});return t;}
    if(!x.owner||(mut!=="foreign"&&x.owner!==a.owner)||(mut!=="stale"&&x.epoch!==a.epoch))return s;
    if(a.op==="close"){Object.assign(y,{owner:0,count:0,poison:false});return t;}
    if((x.poison&&mut!=="retry_poison")||(x.count===2&&mut!=="over_context"))return s;
    if(a.op==="fail"){y.poison=mut!=="fail_unpoisoned";return t;}
    y.count++;y.poison=false;return t;
  }
  const q=[initial],seen=new Set([key(initial)]);let transitions=0,changes=0;
  for(let j=0;j<q.length;j++){
    const s=q[j];
    for(const a of actions){
      const t=step(s,a);transitions++;const changed=key(t)!==key(s);
      check(t.engine!==3||t.slots.every(x=>!x.owner),"shutdown with live context");
      for(const x of t.slots){check(x.count<=2,"context overflow");check(x.owner||(!x.count&&!x.poison),"closed context retained state");}
      if(a.slot!==undefined){
        const x=s.slots[a.slot],y=t.slots[a.slot];
        check(key(s.slots[1-a.slot])===key(t.slots[1-a.slot]),"foreign slot changed");
        if(a.op!=="open"&&(!x.owner||x.owner!==a.owner||x.epoch!==a.epoch))check(!changed,"foreign/stale authority accepted");
        if((a.op==="step"||a.op==="fail")&&x.owner===a.owner&&x.epoch===a.epoch){
          if(x.poison||x.count===2)check(!changed,"poisoned/exhausted context advanced");
          else if(a.op==="fail")check(y.poison&&y.count===x.count,"decode failure not quarantined");
        }
      }
      if(changed)changes++;
      const k=key(t);if(!seen.has(k)){seen.add(k);q.push(t);}
    }
  }
  return {states:seen.size,transitions,changes};
}

function run(){const baseline=explore();const killed=["shutdown_live","foreign","stale","retry_poison","over_context","fail_unpoisoned"].map(m=>{let reason;try{explore(m)}catch(e){reason=e.message}if(!reason)throw Error("survived "+m);return {m,reason}});return {baseline,killed}}

console.log(JSON.stringify(run(), null, 2));
