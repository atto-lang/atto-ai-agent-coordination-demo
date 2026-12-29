/* Independently compiled C caller; link only to the explicitly selected stub. */
#include "llama_cpu_adapter.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
static void check(int ok) { if (!ok) abort(); }
int main(int argc, char **argv) {
    uint64_t a=0, b=0, c=99;
    int32_t next=-1;
    check(atto_llama_open(1,&c)==ATTO_LLAMA_INVALID && c==99);
    if (argc==2 && strcmp(argv[1],"load-failure")==0) {
        check(atto_llama_load("stub-fail-vocab",32)==ATTO_LLAMA_EXCEPTION);
        check(atto_llama_open(1,&c)==ATTO_LLAMA_INVALID && c==99);
        check(atto_llama_shutdown()==ATTO_LLAMA_OK);
        check(atto_llama_open(1,&c)==ATTO_LLAMA_INVALID && c==99);
        puts("ATTO_LLAMA_C_LOAD_FAILURE_PASS");
        return 0;
    }
    check(argc==1);
    check(atto_llama_load("stub",31)==ATTO_LLAMA_INVALID);
    check(atto_llama_load("stub",32)==ATTO_LLAMA_OK);
    check(atto_llama_open(1,NULL)==ATTO_LLAMA_INVALID);
    check(atto_llama_open(1,&a)==ATTO_LLAMA_OK);
    check(atto_llama_open(2,&b)==ATTO_LLAMA_OK && a!=b);
    check(atto_llama_open(3,&c)==ATTO_LLAMA_CAPACITY && c==99);
    check(atto_llama_step(2,a,0,&next)==ATTO_LLAMA_INVALID && next==-1);
    check(atto_llama_step(1,a,0,&next)==ATTO_LLAMA_OK && next==0);
    check(atto_llama_step(2,b,1,&next)==ATTO_LLAMA_OK && next==1);
    next=-1;
    check(atto_llama_step(2,b,2,&next)==ATTO_LLAMA_ENGINE && next==-1);
    check(atto_llama_step(2,b,0,&next)==ATTO_LLAMA_POISONED && next==-1);
    check(atto_llama_shutdown()==ATTO_LLAMA_CAPACITY);
    check(atto_llama_close(1,a)==ATTO_LLAMA_OK);
    check(atto_llama_open(1,&c)==ATTO_LLAMA_OK && c!=a);
    check(atto_llama_step(1,a,0,&next)==ATTO_LLAMA_INVALID && next==-1);
    check(atto_llama_step(1,c,1,&next)==ATTO_LLAMA_OK && next==1);
    check(atto_llama_close(1,c)==ATTO_LLAMA_OK);
    check(atto_llama_close(2,b)==ATTO_LLAMA_OK);
    check(atto_llama_shutdown()==ATTO_LLAMA_OK);
    check(atto_llama_load("stub",32)==ATTO_LLAMA_INVALID);
    puts("ATTO_LLAMA_C_ABI_PASS");
    return 0;
}
