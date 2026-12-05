// Host-only finite-state model; not compiled Atto guest evidence.
// Limits: 3 distinct IDs, 2 simultaneous reservations, capacity 3 units.
// Models atomic turns, trusted scope/evidence inputs and no restart.
// Run: node tests/inference-reservation-model.mjs
function explore(mutation = "none") {
  // Bounded abstraction of the reservation ledger. Scope and evidence are
  // trusted adapter inputs, not authentication performed by the guest actor.
  const MAX_ACTIVE = 2, CAPACITY = 3, IDS = 3;
  const initial = { phase: 1, generation: 1, active: 0, units: 0, entries: [] };
  const clone = s => ({...s, entries:s.entries.map(e=>({...e}))});
  const key = s => JSON.stringify(s);
  const require = (condition, message) => { if (!condition) throw new Error(message); };
  function step(s, a) {
    const t = clone(s);
    if (!a.scope || (!a.fresh && mutation !== "stale_generation")) return s;
    if (a.kind === "reserve") {
      if (s.phase !== 1 || s.active >= MAX_ACTIVE || s.entries.length >= IDS ||
          (mutation !== "over_capacity" && a.units > CAPACITY - s.units) ||
          (mutation !== "duplicate_id" && s.entries.some(e=>e.id===a.id))) return s;
      t.entries.push({id:a.id, units:a.units, live:true});
      t.active++; t.units+=a.units;
    } else if (a.kind === "release") {
      const e = t.entries[a.ticket];
      if ((!a.proven && mutation !== "unverified_release") || !e ||
          (mutation !== "wrong_ticket" && e.id !== a.id) ||
          (!e.live && mutation !== "double_refund")) return s;
      e.live=false; t.active--; t.units-=e.units;
    } else if (a.kind === "stop") {
      if(s.phase!==1) return s;
      t.phase=2;
      if(mutation==="early_refund") {
        t.active=0; t.units=0; for(const e of t.entries) e.live=false;
      }
    } else {
      // A logical cancellation never proves that physical work has stopped.
      return s;
    }
    t.generation++;
    return t;
  }
  function should_accept(s,a) {
    if (!a.scope || !a.fresh) return false;
    if (a.kind==="stop") return s.phase===1;
    if (a.kind==="reserve") {
      const live=s.entries.filter(e=>e.live);
      return s.phase===1 && live.length+1<=MAX_ACTIVE &&
        live.reduce((sum,e)=>sum+e.units,a.units)<=CAPACITY &&
        s.entries.length<IDS && !s.entries.some(e=>e.id===a.id);
    }
    if(a.kind==="release"){
      const e=s.entries[a.ticket];
      return a.proven && !!e && e.live && e.id===a.id;
    }
    return false;
  }
  function invariant(s) {
    const live=s.entries.filter(e=>e.live);
    require(s.active===live.length, "active count conservation");
    require(s.units===live.reduce((n,e)=>n+e.units,0), "capacity conservation");
    require(s.active>=0&&s.active<=MAX_ACTIVE&&s.units>=0&&s.units<=CAPACITY,"capacity bound");
    require(new Set(s.entries.map(e=>e.id)).size===s.entries.length,"unique tombstones");
    require(s.entries.length<=IDS,"tombstone bound");
    require(s.phase===1||s.phase===2,"phase bound");
    require(s.generation===1+s.entries.length+s.entries.filter(e=>!e.live).length+(s.phase===2?1:0),"generation conservation");
  }
  const actions=[];
  for(const scope of [true,false]) for(const fresh of [true,false]) {
    actions.push({kind:"stop",scope,fresh},{kind:"cancel",scope,fresh});
    for(let id=0;id<IDS;id++){
      for(const units of [1,2,3])actions.push({kind:"reserve",scope,fresh,id,units});
      for(let ticket=-1;ticket<=IDS;ticket++)for(const proven of [true,false])
        actions.push({kind:"release",scope,fresh,id,ticket,proven});
    }
  }
  const queue=[initial], seen=new Set([key(initial)]);
  let transitions=0, accepted=0;
  for(let i=0;i<queue.length;i++){
    const s=queue[i]; invariant(s);
    for(const a of actions){
      const before=key(s), t=step(s,a); transitions++;
      const changed=key(t)!==before;
      require(key(s)===before,"input state mutated");
      require(changed===should_accept(s,a),"admission/refund mismatch: "+a.kind);
      invariant(t);
      if(changed){
        accepted++;
        require(t.generation===s.generation+1,"generation step");
        if(a.kind==="stop")require(t.active===s.active&&t.units===s.units&&JSON.stringify(t.entries)===JSON.stringify(s.entries),"stop discarded physical reservations");
        if(a.kind==="release")require(t.entries.every((e,j)=>j===a.ticket||JSON.stringify(e)===JSON.stringify(s.entries[j])),"unrelated reservation changed");
        if(a.kind==="reserve")require(t.entries.slice(0,-1).every((e,j)=>JSON.stringify(e)===JSON.stringify(s.entries[j])),"existing reservation changed");
      }
      require(s.phase!==2||t.phase===2,"drain reopened");
      const k=key(t); if(!seen.has(k)){seen.add(k);queue.push(t);}
    }
  }
  return {states:seen.size,transitions,accepted};
}

function run() {
  const baseline=explore();
  const mutations=["stale_generation","over_capacity","duplicate_id","unverified_release","wrong_ticket","double_refund","early_refund"];
  const killed=[];
  for(const m of mutations) {
    let failure;
    try{explore(m);}catch(e){failure=String(e.message);}
    if(!failure)throw new Error("surviving mutant: "+m);
    killed.push({mutation:m,reason:failure});
  }
  return {baseline,killed};
}

console.log(JSON.stringify(run(), null, 2));
