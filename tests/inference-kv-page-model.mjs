// Host-only bounded model, NOT Atto guest or GPU qualification.
// Two actors, two pages, one authorized immutable prefix; no restart or liveness claim.
// Physical completion and successful wipe are abstract trusted events.
// Run: node tests/inference-kv-page-model.mjs
function explorePages(mutant="none"){
  // Two actors, two physical pages. Prefix is immutable and public within
  // one already authorized sharing domain. Private pages never cross actors.
  const FREE=0, PREFIX=1, PRIVATE_A=2, PRIVATE_B=3, QUARANTINE=4;
  const initial={pages:[[FREE,0,0,0],[FREE,0,0,0]],actors:[[0,0,0],[0,0,0]]};
  const key=s=>JSON.stringify(s), bit=i=>1<<i, has=(mask,i)=>(mask&bit(i))!==0;
  const assert=(x,m)=>{if(!x)throw Error(m)};
  const actions=[];
  for(let i=0;i<2;i++){
    for(const op of ["start","cancel","complete"])actions.push({i,op,p:0});
    for(let p=0;p<2;p++)for(const op of ["seed","attach","allocate","detach","cow","evict","wipe"])actions.push({i,p,op});
  }
  function step(s,{i,p,op}){
    const t={pages:s.pages.map(x=>x.slice()),actors:s.actors.map(x=>x.slice())};
    const a=t.actors[i], b=t.pages[p], mask=bit(p), who=bit(i);
    function attach(n){a[0]|=bit(n);t.pages[n][1]|=who;}
    function detach(n){a[0]&=~bit(n);if(mutant!=="lost_ref_update")t.pages[n][1]&=~who;}
    switch(op){
      case "seed":
        if(b[0]!==FREE||t.pages.some(x=>x[0]===PREFIX))return s;
        b[0]=PREFIX;b[3]=1;break;
      case "attach":
        if((b[0]!==PREFIX&&!(mutant==="private_alias"&&b[0]>=PRIVATE_A&&b[0]<=PRIVATE_B))||has(a[0],p))return s;
        attach(p);break;
      case "allocate":
        if(b[0]!==FREE)return s;
        b[0]=PRIVATE_A+i;b[3]=1;attach(p);break;
      case "detach":
        if(!has(a[0],p))return s;
        detach(p);break;
      case "cow":{
        if(b[0]!==PREFIX||!has(a[0],p))return s;
        const n=t.pages.findIndex(x=>x[0]===FREE);
        if(n<0){if(mutant==="partial_cow"){detach(p);return t;}return s;}
        if(mutant==="inplace_cow"){b[0]=PRIVATE_A+i;return t;}
        detach(p);t.pages[n][0]=PRIVATE_A+i;t.pages[n][3]=1;attach(n);break;
      }
      case "start":
        if(a[1]||!a[0])return s;
        a[1]=a[0];a[2]=0;
        for(let n=0;n<2;n++)if(has(a[1],n))t.pages[n][2]|=who;
        break;
      case "cancel":
        if(!a[1]||a[2])return s;
        a[2]=1;
        if(mutant==="early_unpin"){
          for(let n=0;n<2;n++)t.pages[n][2]&=~who;
          a[1]=0;a[2]=0;
        }break;
      case "complete":
        if(!a[1])return s;
        for(let n=0;n<2;n++)t.pages[n][2]&=~who;
        a[1]=0;a[2]=0;break;
      case "evict":
        if(b[0]===FREE||b[0]===QUARANTINE||b[1]||(b[2]&&mutant!=="evict_pinned"))return s;
        b[0]=mutant==="skip_quarantine"?FREE:QUARANTINE;break;
      case "wipe":
        if(b[0]!==QUARANTINE||b[1]||b[2])return s;
        b[0]=FREE;b[3]=0;break;
      default:throw Error("unknown action");
    }
    return t;
  }
  function inv(s){
    assert(s.pages.filter(p=>p[0]===PREFIX).length<=1,"duplicate prefix");
    for(let p=0;p<2;p++){
      const [kind,refs,pins,dirty]=s.pages[p];
      let maps=0,physical=0;
      for(let i=0;i<2;i++){
        const a=s.actors[i];
        if(has(a[0],p))maps|=bit(i);
        if(has(a[1],p))physical|=bit(i);
        assert(!a[2]||a[1]!==0,"cancel without live work");
      }
      assert(refs===maps,"logical reference conservation");
      assert(pins===physical,"physical pin conservation");
      if(kind===FREE||kind===QUARANTINE)assert(!refs&&!pins,"unavailable page referenced");
      assert(dirty===(kind===FREE?0:1),"dirty page reused without wipe");
      if(kind===PRIVATE_A||kind===PRIVATE_B)assert(((refs|pins)&~bit(kind-PRIVATE_A))===0,"private context shared");
    }
  }
  const q=[initial], seen=new Set([key(initial)]);let transitions=0,changes=0,successfulCow=0,blockedCow=0;
  for(let j=0;j<q.length;j++){
    const s=q[j];inv(s);
    for(const a of actions){
      const before=key(s),t=step(s,a);transitions++;inv(t);
      assert(key(s)===before,"input state mutated");
      const changed=key(t)!==before;
      if(a.op==="cancel"&&changed)assert(t.actors[a.i][1]===s.actors[a.i][1],"cancel dropped physical pins");
      if(a.op==="cow"&&s.pages[a.p][0]===PREFIX&&has(s.actors[a.i][0],a.p)){
        if(s.pages.every(p=>p[0]!==FREE)){assert(!changed,"failed COW modified mappings");blockedCow++;}
        else {
          const free=s.pages.findIndex(p=>p[0]===FREE);
          assert(changed&&t.pages[a.p][0]===PREFIX&&t.pages[free][0]===PRIVATE_A+a.i&&!has(t.actors[a.i][0],a.p)&&has(t.actors[a.i][0],free),"COW failed to preserve prefix");
          successfulCow++;
        }
      }
      if(a.op==="evict"&&changed)assert(!s.pages[a.p][1]&&!s.pages[a.p][2]&&t.pages[a.p][0]===QUARANTINE,"premature eviction");
      if(changed)changes++;
      const k=key(t);if(!seen.has(k)){seen.add(k);q.push(t);}
    }
  }
  return {states:seen.size,transitions,changes,successfulCow,blockedCow};
}

function qualify(){
  const baseline=explorePages();
  const mutants=["lost_ref_update","private_alias","partial_cow","inplace_cow","early_unpin","evict_pinned","skip_quarantine"];
  return {baseline,killed:mutants.map(m=>{let reason;try{explorePages(m)}catch(e){reason=e.message;}if(!reason)throw Error("surviving mutant "+m);return {m,reason};})};
}

console.log(JSON.stringify(qualify(), null, 2));
