#include "probe.h"
#include <algorithm>
#include <chrono>
#include <cstring>
#include <iomanip>
#include <limits>
namespace { constexpr uint64_t kMaxBuffer=128ull*1024*1024;
uint64_t hash(const Buffer& b){uint64_t h=14695981039346656037ull; auto p=static_cast<const unsigned char*>(b.va); for(uint32_t i=0;i<b.size;++i){h^=p[i];h*=1099511628211ull;}return h;}
}
bool probe(const Api& a,const std::vector<char>& model,unsigned runs,std::ostream& o){
 if(model.empty()||model.size()>kMaxBuffer||runs==0||runs>200){o<<"Invalid model size or runs\n";return false;}
 uint64_t id=0; Buffer** bufs=nullptr; Counts c{}; bool initialized=false,opened=false,allocated=false;
 auto status=[&](const char* s,int rc){o<<s<<" rc="<<rc<<std::endl;return rc==0;};
 auto body=[&](){
  if(!status("initialize",a.init()))return false;
  initialized=true;
  if(!status("open model",a.open(model.data(),static_cast<uint32_t>(model.size()),&id)))return false;
  opened=true;
  if(!status("allocate and commit",a.allocate(id,&bufs,&c,0,true)))return false;
  if(!bufs||!c.inputs||!c.outputs||c.inputs>64||c.outputs>64){o<<"Invalid buffer counts\n";return false;}
  allocated=true;uint64_t total=0;
  o<<"inputs="<<c.inputs<<" outputs="<<c.outputs<<std::endl;
  for(unsigned i=0;i<c.inputs+c.outputs;++i){auto b=bufs[i];if(!b||!b->va||!b->size||b->size>kMaxBuffer||(total+=b->size)>kMaxBuffer){o<<"Invalid buffer descriptor\n";return false;}o<<"buffer "<<i<<" bytes="<<b->size<<" offset="<<b->offset<<std::endl;}
  // Upstream treats va as the data pointer, not va+offset. Fail closed on
  // nonzero offsets because this firmware ABI has not yet been validated.
  for(unsigned i=0;i<c.inputs+c.outputs;++i)if(bufs[i]->offset!=0){o<<"Nonzero offset: refusing unknown buffer semantics\n";return false;}
  for(unsigned i=0;i<c.inputs;++i)std::memset(bufs[i]->va,0,bufs[i]->size);
  if(!status("warmup 1",a.execute(id))||!status("warmup 2",a.execute(id)))return false;
  std::vector<double> timings;timings.reserve(runs);
  o<<"BENCH_BEGIN runs="<<runs<<std::endl;
  for(unsigned i=0;i<runs;++i){auto t=std::chrono::steady_clock::now();int rc=a.execute(id);auto end=std::chrono::steady_clock::now();if(rc){status("execute",rc);return false;}timings.push_back(std::chrono::duration<double,std::milli>(end-t).count());}
  o<<"BENCH_END\n";std::sort(timings.begin(),timings.end());
  o<<std::fixed<<std::setprecision(3)<<"p50_ms="<<timings[(runs-1)/2]<<" p95_ms="<<timings[(95*runs+99)/100-1]<<" max_ms="<<timings.back()<<std::endl;
  for(unsigned i=c.inputs;i<c.inputs+c.outputs;++i)o<<"output "<<i-c.inputs<<" zero-input checksum="<<std::hex<<hash(*bufs[i])<<std::dec<<std::endl;
  o<<"EXECUTION PASS (synthetic zero input; backend and quality unverified)\n";return true;
 };
 bool ok=body();
 if(allocated)ok=status("release",a.release(bufs,static_cast<int32_t>(c.inputs+c.outputs)))&&ok;
 if(opened)ok=status("close",a.close(id))&&ok;
 if(initialized)ok=status("deinitialize",a.deinit())&&ok;
 return ok;
}
