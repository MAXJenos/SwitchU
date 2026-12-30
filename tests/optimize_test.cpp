#include "steamgriddb/OptimizeArtwork.hpp"
#include <zlib.h>
#include <sys/resource.h>
#include <csignal>
#include <cassert>
#include <filesystem>
#include <iostream>
#include <fstream>
#include <cstring>
#include <vector>
using namespace switchu::optimize;
namespace fs=std::filesystem;
using Data=std::string;
void write(const Data& path,const Data& value){ std::ofstream(path,std::ios::binary)<<value; }
Data read(const Data& path){ std::ifstream in(path,std::ios::binary); return {std::istreambuf_iterator<char>(in),{}}; }
Data big(unsigned n){Data s(4,0); for(int i=3;i>=0;--i,n>>=8)s[i]=n; return s;}
Data chunk(Data id,Data body){ Data p=id+body; return big(body.size())+p+big(crc32(0,(Bytef*)p.data(),p.size())); }
int main(){
    Data base="test-opt", dir=base+"/steamgriddb/00000000000000AB/", hero=dir+"hero.img", fit=hero+".fit320x480.rgba-cache";
    fs::create_directories(dir); fs::create_directories(base+"/customize");
    Data rows(401*100,0),z(50000,0); uLongf n=z.size();
    for (int i=0;i<100;i++) rows[i*401+15]=char(i);
    assert(compress2((Bytef*)z.data(),&n,(Bytef*)rows.data(),rows.size(),0)==Z_OK); z.resize(n);
    Data prefix="\x89PNG\r\n\x1a\n"+chunk("IHDR",big(100)+big(100)+Data("\x08\x06\0\0\0",5))+chunk("tEXt",Data("key\0art",7));
    Data png=prefix+chunk("IDAT",z.substr(0,6))+chunk("IDAT",z.substr(6))+chunk("IEND",{});
    write(hero+".su-bak",png); write(hero+".su-tmp","partial");
    Data broken=png; broken[70]^=1; write(dir+"logo.img",broken);
    write(dir+"metadata.json","crop"); write(dir+"poster.img","not png!");
    struct Header {uint32_t magic=0x43415553,v=1,w=2,h=1;uint64_t size,time=0,len=8;} h;
    h.size=png.size();Data raw(reinterpret_cast<char*>(&h),40);
    write(fit,raw+"abc\xff" "def\xff"); write(hero+".2x1.rgba-cache",raw+"abc\xfe" "def\xff");
    write(base+"/customize/home_land.png",png);
    Job j; assert(j.begin() && !j.begin()); j.stop=true; j.run(base);assert(!j.busy && !fs::exists(hero));
    // Fail the temporary write before the rename. Neither the image nor the cache may change.
    struct rlimit prev{}; assert(getrlimit(RLIMIT_FSIZE,&prev)==0);
    auto limited=prev; limited.rlim_cur=1; std::signal(SIGXFSZ,SIG_IGN);
    assert(setrlimit(RLIMIT_FSIZE,&limited)==0);
    assert(j.begin()); j.run(base);
    assert(setrlimit(RLIMIT_FSIZE,&prev)==0);
    assert(j.errors>0 && !j.changed && read(hero)==png && read(fit)==raw+"abc\xff" "def\xff");
    assert(!fs::exists(hero+".su-tmp"));
    write(base+"/optimize.request","0123456789ABCDEF\n");j.poll(base);
    assert(j.changed==3 && j.done==j.total && !j.errors);
    Data small=read(hero);assert(small.size()<png.size() && small.starts_with(prefix) && small==read(base+"/customize/home_land.png"));
    assert(j.saved==2*(png.size()-small.size())+2);
    Data check(rows.size(),0);n=check.size();assert(uncompress((Bytef*)check.data(),&n,(Bytef*)small.data()+prefix.size()+8,small.size()-prefix.size()-24)==Z_OK && check==rows);
    assert(read(dir+"logo.img")==broken && read(dir+"metadata.json")=="crop");
    Data cache=read(fit);std::memcpy(&h,cache.data(),40);assert(h.v==2 && h.size==small.size() && h.len==6 && cache.substr(40)=="abcdef");
    assert(read(hero+".2x1.rgba-cache").substr(40)=="abc\xfe" "def\xff");
    std::cout<<read(base+"/optimize.status");assert(j.begin());j.run(base);assert(!j.changed && !j.saved && !j.errors);
}
