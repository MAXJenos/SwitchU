#include "OptimizeArtwork.hpp"
#include "core/ChunkedIo.hpp"
#include <chrono>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <vector>
#include <zlib.h>
#ifdef __SWITCH__
#include <switchu/sd_commit.hpp>
#endif

namespace switchu::optimize {
namespace {
namespace fs = std::filesystem;
using Bytes = std::vector<unsigned char>;
using Size = std::uint64_t;
using Clock = std::chrono::steady_clock;
constexpr size_t limit = 8u << 20;
unsigned be(const unsigned char* p) {
    return unsigned(p[0])<<24 | unsigned(p[1])<<16 | unsigned(p[2])<<8 | p[3];
}
void put(unsigned char* p, unsigned n) {
    for (int i=3; i>=0; --i, n>>=8) p[i] = n & 255;
}
struct Streams {
    z_stream in{}, out{};
    ~Streams() { if (in.state) inflateEnd(&in); if (out.state) deflateEnd(&out); }
};
// Repack only contiguous IDAT. Stream filtered rows so the decoded image
// never occupies another full frame. Keep profiles, palette and alpha intact.
Bytes pack(const Bytes& src, const std::atomic<bool>& stop) {
    if (src.size()<57 || std::memcmp(src.data(), "\x89PNG\r\n\x1a\n",8)) return {};
    size_t first=0, end=0, pos=8;
    while (pos+12<=src.size()) {
        const auto* ptr=src.data()+pos;
        const size_t len=be(ptr);
        if (len>src.size()-pos-12 || crc32(0,ptr+4,len+4)!=be(ptr+8+len)) return {};
        const auto type=be(ptr+4);
        if (pos==8 && (type!=0x49484452 || len!=13)) return {};
        if (type==0x6163544c) return {}; // APNG
        if (type==0x49444154) {
            if (end && end!=pos) return {};
            if (!first) first=pos;
            end=pos+len+12;
        }
        if (type==0x49454e44) {
            if (len || pos+12!=src.size()) return {};
            break;
        }
        pos+=len+12;
    }
    if (!first || pos+12!=src.size() || end-first<=12) return {};
    Streams z;
    if (inflateInit(&z.in)!=Z_OK || deflateInit(&z.out,9)!=Z_OK) return {};
    Bytes result(src.size()), block(32768);
    std::copy_n(src.data(),first+8,result.data());
    z.out.next_out=result.data()+first+8;
    z.out.avail_out=end-first-12;
    int rc=Z_OK;
    for (size_t i=first; i<end; i+=be(src.data()+i)+12) {
        z.in.next_in=const_cast<Bytef*>(src.data()+i+8);
        z.in.avail_in=be(src.data()+i);
        while (z.in.avail_in) {
            if (stop || rc==Z_STREAM_END) return {};
            z.in.next_out=block.data(); z.in.avail_out=block.size();
            rc=inflate(&z.in,Z_NO_FLUSH);
            if ((rc!=Z_OK && rc!=Z_STREAM_END) || z.in.total_out>(36u<<20)) return {};
            z.out.next_in=block.data(); z.out.avail_in=block.size()-z.in.avail_out;
            if (z.out.avail_in && (deflate(&z.out,Z_NO_FLUSH)!=Z_OK || z.out.avail_in)) return {};
        }
    }
    if (rc!=Z_STREAM_END || deflate(&z.out,Z_FINISH)!=Z_STREAM_END || !z.out.avail_out) return {};
    const auto n=z.out.total_out;
    put(result.data()+first,n);
    put(result.data()+first+8+n,crc32(0,result.data()+first+4,n+4));
    std::copy(src.begin()+end,src.end(),result.begin()+first+n+12);
    result.resize(src.size()-z.out.avail_out);
    return result;
}
bool flushCard() {
#ifdef __SWITCH__
    return switchu::commitSdCard("artwork optimization");
#else
    return true;
#endif
}
bool same(const std::string& file,const Bytes& data) {
    std::ifstream f(file,std::ios::binary);
    Bytes b(65536);
    for (size_t p=0;p<data.size();p+=b.size()) {
        auto n=std::min(b.size(),data.size()-p);
        if (!f.read(reinterpret_cast<char*>(b.data()),n) || std::memcmp(b.data(),data.data()+p,n)) return false;
    }
    return f.peek()==EOF && !f.bad();
}
struct Temp {
    std::string path;
    ~Temp(){ std::error_code ec; fs::remove(path,ec); }
};
// FAT does not support renaming onto an existing file. Keep a sibling backup
// until the verified replacement has a durable name. Repair on the next scan.
bool install(const std::string& file,const Bytes& old,const Bytes& next) {
    const std::string bak=file+".su-bak";
    if (fs::exists(bak) || fs::exists(file+".su-tmp")) return false;
    Temp tmp{file+".su-tmp"};
    std::ofstream f(tmp.path,std::ios::binary);
    if (!io::writeChunked(f,next.data(),next.size())) return false;
    f.close();
    if (!f || !same(tmp.path,next) || !same(file,old)) return false;
    std::error_code ec;
    fs::rename(file,bak,ec);
    if (ec) return false;
    fs::rename(tmp.path,file,ec);
    if (ec) { fs::rename(bak,file,ec); return false; }
    if (!flushCard()) return false; // preserve both on an uncertain commit
    fs::remove(bak,ec);
    return !ec;
}
struct Header { std::uint32_t magic,version,w,h; Size source,stamp,bytes; };
static_assert(sizeof(Header)==40);
struct Stamp { Size before,after; };
Bytes cache(const Bytes& src,Stamp stamp) {
    Header h{};
    if (src.size()<sizeof h) return {};
    std::memcpy(&h,src.data(),sizeof h);
    const Size count=Size(h.w)*h.h;
    if (h.magic!=0x43415553 || (h.version!=1 && h.version!=2) || !count || count>3840u*2160u
        || h.source!=stamp.before || h.bytes!=src.size()-sizeof h || h.bytes!=count*(h.version==1?4:3)) return {};
    bool opaque=h.version==1;
    for (size_t p=sizeof h+3;opaque && p<src.size();p+=4) opaque=src[p]==255;
    if (!opaque && stamp.after==h.source) return {};
    h.source=stamp.after;
    if (opaque) { h.version=2; h.bytes=count*3; }
    Bytes out(sizeof h+h.bytes);
    std::memcpy(out.data(),&h,sizeof h);
    if (!opaque) std::copy(src.begin()+sizeof h,src.end(),out.begin()+sizeof h);
    else for (size_t i=0;i<count;++i)
        std::memcpy(out.data()+sizeof h+3*i,src.data()+sizeof h+4*i,3);
    return out;
}
bool title(const std::string& s) {
    return s.size()==16 && s.find_first_not_of("0123456789abcdefABCDEF")==s.npos;
}
bool source(const std::string& name,bool theme) {
    if (!theme) return name.ends_with(".img") || name.ends_with(".png");
    for (std::string base : {"home_land","home_port","lock_land","lock_port"})
        if (name==base+".png" || name==base+".orig.png") return true;
    return false;
}
void scan(const fs::path& dir,bool theme,std::vector<std::string>& images,
          std::vector<std::string>& caches,Job& job) {
    std::vector<std::string> paths;
    for (auto& entry:fs::directory_iterator(dir)) {
        if (job.stop) return;
        if (entry.is_regular_file()) paths.push_back(entry.path().string());
    }
    for (auto file:paths) {
        bool backup=file.ends_with(".su-bak"), temp=file.ends_with(".su-tmp");
        std::string path=backup||temp ? file.substr(0,file.size()-7) : file;
        auto name=fs::path(path).filename().string();
        bool cached=!theme && name.ends_with(".rgba-cache") && name.find(".img.")!=name.npos;
        if (!cached && !source(name,theme)) continue;
        if (temp) { fs::remove(file); continue; }
        if (backup) {
            if (fs::exists(path)) { ++job.errors; continue; }
            fs::rename(file,path);
        }
        (cached?caches:images).push_back(path);
    }
}
void report(const std::string& base, const std::string& token, Job& j, const char* state) {
    if (token.empty()) return;
    std::ofstream out(base+"/optimize.status",std::ios::binary);
    out<<token<<' '<<state<<' '<<j.done.load()<<' '<<j.total.load()<<' '<<j.changed.load()
       <<' '<<j.saved.load()<<' '<<j.errors.load()<<"\n";
}
} // namespace
bool Job::begin() {
    if (busy.exchange(true)) return false;
    done=0; total=0; changed=0; saved=0; errors=0; stop=false;
    return true;
}
std::string Job::summary() const {
    char text[256];
    std::snprintf(text,sizeof text,"%u / %u    已压缩 %u 个文件\n节省 %.2f MiB    失败 %u",done.load(),total.load(),changed.load(),saved.load()/1048576.,errors.load());
    return text;
}
void Job::poll(const std::string& base) {
    const auto path=base+"/optimize.request";
    std::ifstream request(path,std::ios::binary);
    char buf[18]{};
    if (!request.read(buf,17) || buf[16]!='\n' || request.peek()!=EOF) return;
    request.close();
    std::string token(buf,16);
    if (!title(token) || !begin()) return;
    std::error_code ec;
    if (!fs::remove(path,ec)) { busy=false; return; }
    run(base,token);
}
void Job::run(const std::string& base,const std::string& token) {
    struct Release { Job& j; ~Release(){ j.busy=false; } } release{*this};
    try {
        report(base,token,*this,"run");
        std::vector<std::string> files,caches;
        const auto dir=base+"/steamgriddb";
        if (fs::exists(dir)) for (auto& entry:fs::directory_iterator(dir)) {
            if (stop) break;
            if (title(entry.path().filename().string()) && entry.is_directory())
                scan(entry.path(),false,files,caches,*this);
        }
        if (fs::exists(base+"/customize")) scan(base+"/customize",true,files,caches,*this);
        const auto count=files.size();
        files.insert(files.end(),caches.begin(),caches.end());
        total=files.size();
        std::map<std::string,Stamp> stamps;
        auto last=Clock::now();
        auto process=[&](const std::string& path,bool cached) {
            const Size size=fs::file_size(path);
            if (!size || size>(cached?2*limit:limit)) return;
            Stamp stamp{};
            if (cached) {
                auto src=path.substr(0,path.rfind(".img.")+4);
                if (!fs::exists(src)) return;
                Size current=fs::file_size(src);
                stamp=stamps.count(src)?stamps.at(src):Stamp{current,current};
                if (current!=stamp.after) return;
            }
            std::ifstream f(path,std::ios::binary);
            unsigned char magic[8];
            if (size<8 || !f.read(reinterpret_cast<char*>(magic),8)) return;
            if (!cached && std::memcmp(magic,"\x89PNG\r\n\x1a\n",8)) return;
            if (cached && magic[4]==2 && stamp.before==stamp.after) return;
            Bytes original(size);
            std::copy_n(magic,8,original.data());
            if (!io::readChunked(f,original.data()+8,size-8)) { ++errors; return; }
            f.close();
            Bytes next=cached?cache(original,stamp):pack(original,stop);
            if (next.empty() || stop || next.size()>size) return;
            if (!install(path,original,next)) { ++errors; return; }
            if (!cached) stamps[path]={size,next.size()};
            if (next.size()<size) { ++changed; saved+=size-next.size(); }
        };
        for (size_t i=0;i<files.size() && !stop;++i) {
            try { process(files[i],i>=count); } catch (...) { ++errors; }
            ++done;
            if (!token.empty() && Clock::now()-last>std::chrono::seconds(1)) {
                report(base,token,*this,"run"); last=Clock::now();
            }
        }
    } catch (...) { ++errors; }
    report(base,token,*this,stop?"stop":"done");
}
} // namespace switchu::optimize
