#include "probe.h"
#include <jni.h>
#include <android/log.h>
#include <dlfcn.h>
#include <unistd.h>
#include <fcntl.h>
#include <cerrno>
#include <cstring>
#include <sstream>
#include <streambuf>
#include <sys/stat.h>
#include <memory>
namespace {
struct LogBuf:std::streambuf{std::string all,line;int overflow(int c)override{if(c==traits_type::eof())return traits_type::not_eof(c);all+=char(c);if(c=='\n'){__android_log_print(ANDROID_LOG_INFO,"EnnNativeProbe","%s",line.c_str());line.clear();}else line+=char(c);return c;}};
template<class T> bool load(void* h,T& f,const char* s,std::ostream& o){dlerror();f=reinterpret_cast<T>(dlsym(h,s));if(!f){const char* e=dlerror();o<<"Missing "<<s<<": "<<(e?e:"unknown")<<std::endl;return false;}return true;}
struct Fd { int fd; ~Fd(){if(fd>=0)close(fd);} };
}
extern "C" JNIEXPORT jstring JNICALL Java_org_nx2a_ennprobe_MainActivity_runNative(JNIEnv* env,jclass,jstring path,jint passedFd,jint runs){
 LogBuf log;std::ostream o(&log);o<<"uid="<<getuid()<<" pid="<<getpid()<<std::endl;
 auto run=[&](){
  void* h=dlopen("libenn_public_api_cpp.so",RTLD_NOW|RTLD_LOCAL);if(!h){o<<"dlopen failed: "<<dlerror()<<std::endl;return;}
  // Keep library mapped for the process lifetime; vendor worker threads may outlive deinit.
  Api a{};
  if(!(load(h,a.init,"EnnInitialize",o)&&load(h,a.deinit,"EnnDeinitialize",o)&&load(h,a.open,"EnnOpenModelFromMemory",o)&&load(h,a.close,"EnnCloseModel",o)&&load(h,a.allocate,"EnnAllocateAllBuffersWithSessionId",o)&&load(h,a.release,"EnnReleaseBuffers",o)&&load(h,a.execute,"EnnExecuteModel",o)))return;
  o<<"DL/SYMBOL PASS\n";
  const char* p=env->GetStringUTFChars(path,nullptr);if(!p)return;Fd f{passedFd>=0?dup(passedFd):open(p,O_RDONLY|O_CLOEXEC)};env->ReleaseStringUTFChars(path,p);
  if(f.fd<0){o<<"Open model file failed: "<<strerror(errno)<<std::endl;return;}
  struct stat s{};if(fstat(f.fd,&s)||s.st_size<=0||s.st_size>128ll*1024*1024){o<<"Unknown or excessive model size; select a local file\n";return;}
  std::vector<char> model(static_cast<size_t>(s.st_size));size_t offset=0;
  while(offset<model.size()){ssize_t n=read(f.fd,model.data()+offset,model.size()-offset);if(n<0&&errno==EINTR)continue;if(n<=0){o<<"Model read incomplete\n";return;}offset+=static_cast<size_t>(n);}
  o<<"model bytes="<<model.size()<<std::endl;
  bool ok=probe(a,model,static_cast<unsigned>(runs),o);o<<"FINAL "<<(ok?"PASS":"FAIL")<<std::endl;
 };
 run();return env->NewStringUTF(log.all.c_str());
}
