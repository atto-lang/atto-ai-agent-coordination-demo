// Host-only bounded model: two lanes, two nonwrapping tickets per lane.
// Failed completion abstracts directly to quarantine; native prototype first exposes error status.
// Fairness bound counts dispatches, not time; requires continued dispatch and finite callbacks.
// Run: node tests/inference-worker-model.mjs
function explore(mutant="none"){
  const E=0,Q=1,R=2,C=3,D=4,X=5,Z=6;
  const init={lanes:[[E,0,0],[E,0,0]],cursor:0,active:-1};
  const key=s=>JSON.stringify(s);
  const assert=(x,m)=>{if(!x)throw Error(m)};
  const actions=[{op:"dispatch"},{op:"complete",ok:true},{op:"complete",ok:false}];
  for(let i=0;i<2;i++)for(let t=0;t<=2;t++)for(const op of ["submit","cancel","poll","reset"])actions.push({op,i,t});
  function step(s,a){
    const n={lanes:s.lanes.map(x=>x.slice()),cursor:s.cursor,active:s.active};
    if(a.op==="dispatch"){
      if(s.active!==-1)return s;
      let i=mutant==="fixed_priority"?0:s.cursor;
      if(s.lanes[i][0]!==Q)i=1-i;
      if(s.lanes[i][0]!==Q)return s;
      n.active=i;n.cursor=1-i;n.lanes[i][0]=R;n.lanes[i][2]=0;
      if(n.lanes[1-i][0]===Q)n.lanes[1-i][2]++;
      return n;
    }
    if(a.op==="complete"){
      if(s.active<0)return s;
      const l=n.lanes[s.active];
      l[0]=l[0]===C&&mutant!=="publish_cancelled"?Z:a.ok?D:Z;
      n.active=-1;return n;
    }
    const l=n.lanes[a.i];
    if(a.op==="submit"){
      if(l[0]!==E||l[1]>=2)return s;
      l[0]=Q;l[1]++;l[2]=0;return n;
    }
    if(a.t===0||(a.t!==l[1]&&mutant!=="stale_ticket"))return s;
    if(a.op==="cancel"){
      if(l[0]===Q){l[0]=X;l[2]=0;}
      else if(l[0]===R){l[0]=mutant==="early_refund"?X:C;if(mutant==="early_refund")n.active=-1;}
      else return s;
    }else if(a.op==="poll"){
      if(l[0]===D||l[0]===X)l[0]=E;else return s;
    }else if(a.op==="reset"){
      if(l[0]!==Z&&!(mutant==="reset_running"&&l[0]===C))return s;
      l[0]=E;
    }
    return n;
  }
  const q=[init],seen=new Set([key(init)]);let transitions=0,changes=0;
  for(let j=0;j<q.length;j++){
    const s=q[j];
    const inv=n=>{
      const active=n.lanes.flatMap((l,i)=>l[0]===R||l[0]===C?[i]:[]);
      assert(active.length<=1&&((active[0]??-1)===n.active),"physical worker ownership");
      for(const l of n.lanes){assert(l[1]>=0&&l[1]<=2,"ticket bound");assert(l[2]<=1,"queued lane overtaken twice");}
    };
    inv(s);
    for(const a of actions){
      const n=step(s,a);transitions++;inv(n);
      const changed=key(s)!==key(n);
      if(a.i!==undefined&&a.op!=="submit"&&a.t!==s.lanes[a.i][1])assert(!changed,"stale request affected state");
      if(a.op==="cancel"&&s.active===a.i&&changed)assert(n.active===s.active&&n.lanes[a.i][0]===C,"physical cancellation refunded");
      if(a.op==="complete"&&s.active>=0&&s.lanes[s.active][0]===C)assert(n.lanes[s.active][0]===Z,"cancelled result published");
      if(changed)changes++;
      const k=key(n);if(!seen.has(k)){seen.add(k);q.push(n);}
    }
  }
  return {states:seen.size,transitions,changes};
}

function qualify(){
 const baseline=explore();
 const mutants=["fixed_priority","publish_cancelled","stale_ticket","early_refund","reset_running"];
 const killed=mutants.map(m=>{let reason;try{explore(m)}catch(e){reason=e.message;}if(!reason)throw Error("surviving mutant "+m);return {m,reason};});
 return {baseline,killed};
}

console.log(JSON.stringify(qualify(),null,2));
