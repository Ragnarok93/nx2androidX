#include "probe.h"
#include <cassert>
#include <sstream>
#include <iostream>
static int init_rc=0,open_rc=0,alloc_rc=0,exec_rc=0,cleanup=0,execs=0; static bool huge=false;
static unsigned char data[2][16]; static Buffer a{data[0],16,0}, b{data[1],16,0}; static Buffer* buffers[]={&a,&b};
int init(){return init_rc;} int deinit(){cleanup|=1;return 0;} int open_model(const char*,uint32_t,uint64_t* id){*id=9;return open_rc;} int close_model(uint64_t){cleanup|=2;return 0;}
int alloc(uint64_t,Buffer*** p,Counts* n,int,bool commit){assert(commit);*p=buffers;*n={1,huge?1000u:1u};return alloc_rc;}
int release(Buffer**,int32_t){cleanup|=4;return 0;} int execute(uint64_t){++execs;data[1][0]=123;return exec_rc;}
int main(){ Api api{init,deinit,open_model,close_model,alloc,release,execute}; std::vector<char> model(16); auto run=[&]{std::ostringstream out; auto ok=probe(api,model,3,out);return std::make_pair(ok,out.str());};
assert(run().first && cleanup==7 && execs==5); cleanup=execs=0; init_rc=1;assert(!run().first&&cleanup==0&&execs==0); init_rc=0;open_rc=2;assert(!run().first&&cleanup==1);open_rc=0;cleanup=0;exec_rc=3;assert(!run().first&&cleanup==7);exec_rc=0;cleanup=execs=0;huge=true;assert(!run().first&&execs==0&&cleanup==3);huge=false;cleanup=0;alloc_rc=4;assert(!run().first&&cleanup==3);std::cout<<"6 lifecycle cases PASS\n";}
