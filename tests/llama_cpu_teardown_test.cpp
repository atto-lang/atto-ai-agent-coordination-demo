// Stub-only: destruction throws after freeing the context. Do not retry it.
#include "llama_cpu_adapter.h"
#include <cstdlib>
#include <iostream>
static void check(bool x){if(!x)std::abort();}
int main(){
  uint64_t a=0,b=0,untouched=99; int32_t next=-1;
  check(atto_llama_load("stub-fail-free",32)==ATTO_LLAMA_OK);
  check(atto_llama_open(1,&a)==ATTO_LLAMA_OK);
  check(atto_llama_open(2,&b)==ATTO_LLAMA_OK);
  check(atto_llama_step(1,a,0,&next)==ATTO_LLAMA_OK&&next==0);
  check(atto_llama_close(1,a)==ATTO_LLAMA_EXCEPTION);
  next=-1;
  check(atto_llama_close(1,a)==ATTO_LLAMA_POISONED);
  check(atto_llama_step(1,a,0,&next)==ATTO_LLAMA_POISONED&&next==-1);
  check(atto_llama_step(2,b,1,&next)==ATTO_LLAMA_POISONED&&next==-1);
  check(atto_llama_close(2,b)==ATTO_LLAMA_POISONED);
  check(atto_llama_open(3,&untouched)==ATTO_LLAMA_POISONED&&untouched==99);
  check(atto_llama_shutdown()==ATTO_LLAMA_POISONED);
  check(atto_llama_load("stub",32)==ATTO_LLAMA_POISONED);
  std::cout<<"ATTO_LLAMA_UNCERTAIN_TEARDOWN_PASS\n";
}
