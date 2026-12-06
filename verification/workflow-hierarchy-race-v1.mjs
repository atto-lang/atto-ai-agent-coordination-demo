// Finite three competing requests with the same captured version. Atomic transitions.
// Mutant counts include explicit stale-version contract violations, not only conservation failures.
function model(){
 let states=0,edges=0,complete=0,mutants={stale_admission:0,stale_delegation:0,stale_retire:0};
 for(let cap=1;cap<=4;cap++)for(let cost=1;cost<=cap;cost++)for(let grant=1;grant<=cap;grant++){
  const initial={pf:0,cf:cap,held:0,gf:0,retired:false,v:1,done:0};
  const valid=s=>s.pf>=0&&s.cf>=0&&s.held>=0&&s.gf>=0&&s.pf+s.cf+s.held+s.gf===cap&&(!s.retired||s.cf+s.held+s.gf===0);
  const seen=new Set(),q=[initial];seen.add(JSON.stringify(initial));
  for(let i=0;i<q.length;i++){
   const s=q[i];states++;if(!valid(s))throw Error("invariant");
   if(s.done===7)complete++;
   for(let op=0;op<3;op++){
    const bit=1<<op;if(s.done&bit)continue;
    const eligible=s.v===1&&!s.retired&&(op===0?s.held===0&&s.gf===0:op===1?s.cf>=cost:s.cf>=grant);
    const next={...s,done:s.done|bit};
    const apply=t=>op===0?{...t,pf:t.pf+t.cf,cf:0,retired:true,v:t.v+1}:op===1?{...t,cf:t.cf-cost,held:t.held+cost,v:t.v+1}:{...t,cf:t.cf-grant,gf:t.gf+grant,v:t.v+1};
    const t=eligible?apply(next):next;
    if(!eligible&&s.v!==1){
     const bad=apply(next);
     if(!valid(bad)||bad.v!==s.v)mutants[["stale_retire","stale_admission","stale_delegation"][op]]++;
    }
    edges++;if(!valid(t))throw Error("transition");const k=JSON.stringify(t);if(!seen.has(k)){seen.add(k);q.push(t);}
   }
  }
 }
 if(Object.values(mutants).some(x=>x===0))throw Error("controls absent");
 return {states,edges,complete,mutants};
}
console.log(JSON.stringify(model(),null,2));
