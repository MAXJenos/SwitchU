#include "net/ArtworkTransfer.hpp"
#include <cassert>
#include <cstring>
#include <csignal>
#include <sys/resource.h>
using namespace switchu::transfer;
int main(){
    const std::string path="sdmc:/config/SwitchU/steamgriddb/0123456789ABCDEF/hero.img";
    assert(allowed(path) && allowed(path+".fit320x480.rgba-cache"));
    assert(!allowed(path+"/../hero.img") && !allowed(path+".json"));
    assert(allowed("sdmc:/config/SwitchU/customize/home_land.orig.png"));
    fs::create_directories(fs::path(path).parent_path());
    std::string old(72000,'a'),next(52000,'b');
    auto sum=[](const std::string& s){return crc32(0,(const Bytef*)s.data(),s.size());};
    std::ofstream(path,std::ios::binary)<<old;
    assert(prefix(path).starts_with("213 72000 616161"));
    Ticket t;
    assert(t.parse("72000 "+std::to_string(sum(old))+" 52000 "+std::to_string(sum(next))+" "+path.substr(5)));
    auto put=[&](const std::string& bytes){ size_t i=0; return receive(t,[&](char* b,size_t n){
        n=std::min(n,bytes.size()-i); std::memcpy(b,bytes.data()+i,n); i+=n;return (int)n; }); };
    assert(!put(next.substr(1)) && !put(next+"!") && !put(std::string(next.size(),'x')));
    ++t.oldCrc; assert(!put(next)); --t.oldCrc;
    struct rlimit prev{}; assert(getrlimit(RLIMIT_FSIZE,&prev)==0);
    auto limited=prev; limited.rlim_cur=1; std::signal(SIGXFSZ,SIG_IGN);
    assert(setrlimit(RLIMIT_FSIZE,&limited)==0);assert(!put(next));assert(setrlimit(RLIMIT_FSIZE,&prev)==0);
    assert(matches(path,old.size(),sum(old)) && !fs::exists(path+".su-tmp"));
    fs::rename(path,path+".su-bak");assert(recover(path));assert(put(next));
    assert(matches(path,next.size(),sum(next)) && !fs::exists(path+".su-bak"));
}
