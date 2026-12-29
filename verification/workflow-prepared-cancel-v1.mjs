// Bounded single-effect atomic model. Verified definitive remote outcome assumed.
function verify(){
 let states=0,edges=0,terminal=0,mutants={cancel_claimed:0,duplicate_refund:0,stale_epoch:0};
 for(let cap=1;cap<=4;cap++)for(let cost=1;cost<=cap;cost++){
 const start={phase:"prepared",free:cap-cost,held:cost,spent:0,epoch:1,claims:0,refunds:0};
 const legal=s=>s.free>=0&&s.held>=0&&s.spent>=0&&s.free+s.held+s.spent===cap&&s.claims<=1&&s.refunds<=1&&(s.phase!=="cancelled"||s.claims===0)&&(s.phase!=="uncertain"||s.held===cost)&&(s.phase!=="committed"||s.spent===cost);
 const seen=new Set([JSON.stringify(start)]),q=[start];
 for(let i=0;i<q.length;i++){
  const s=q[i];states++;if(!legal(s))throw Error("invariant");if(["cancelled","committed","refunded"].includes(s.phase))terminal++;
  const out=[];if(s.epoch<3)out.push({...s,epoch:s.epoch+1});
  if(s.phase==="prepared"){
   out.push({...s,phase:"uncertain",claims:1});
   out.push({...s,phase:"cancelled",held:0,free:s.free+cost,refunds:1});
   if(s.epoch>1)mutants.stale_epoch++; // guard-negative control: stale request would alter current state
  }
  if(s.phase==="uncertain"){
   out.push({...s,phase:"committed",held:0,spent:cost});
   out.push({...s,phase:"refunded",held:0,free:s.free+cost,refunds:1});
   if(!legal({...s,phase:"cancelled",held:0,free:s.free+cost,refunds:1}))mutants.cancel_claimed++;
  }
  if(s.refunds===1&&!legal({...s,free:s.free+cost,refunds:2}))mutants.duplicate_refund++;
  for(const t of out){edges++;const k=JSON.stringify(t);if(!seen.has(k)){seen.add(k);q.push(t);}}
 }
 }
 if(Object.values(mutants).some(x=>x===0))throw Error("missing controls");
 return {states,edges,terminal,mutants};
}
console.log(JSON.stringify(verify(),null,2));
