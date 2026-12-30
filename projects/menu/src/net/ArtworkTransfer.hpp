#pragma once
#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <vector>
#include <zlib.h>
#ifdef __SWITCH__
#include <switchu/sd_commit.hpp>
#endif

// File transport only. The manager supplies finished bytes and the checksums
// of both versions. Never decode images, scan directories or convert caches here.
namespace switchu::transfer {
namespace fs = std::filesystem;
inline bool allowed(const std::string& path) {
    const std::string base="sdmc:/config/SwitchU/";
    if (!path.starts_with(base) || path.size()>240 || path.find("..")!=path.npos) return false;
    const auto rel=path.substr(base.size());
    if (rel.starts_with("customize/")) {
        for (std::string key : {"home_land","home_port","lock_land","lock_port"})
            if (rel=="customize/"+key+".png" || rel=="customize/"+key+".orig.png") return true;
        return false;
    }
    if (!rel.starts_with("steamgriddb/")) return false;
    auto part=rel.substr(std::string("steamgriddb/").size());
    if (part.find('/')!=16 || part.substr(0,16).find_first_not_of("0123456789abcdefABCDEF")!=part.npos) return false;
    auto name=part.substr(17);
    return !name.empty() && name.front()!='.' && name.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.-")==name.npos &&
        (name.ends_with(".img") || name.ends_with(".png") ||
         (name.find(".img.")!=name.npos && name.ends_with(".rgba-cache")));
}
inline bool recover(const std::string& path) {
    std::error_code ec;
    const auto backup=path+".su-bak";
    if (!fs::exists(backup,ec)) return !ec;
    if (ec || fs::exists(path,ec) || ec || !fs::is_regular_file(backup,ec)) return false;
    fs::rename(backup,path,ec);
    return !ec;
}
inline std::string prefix(const std::string& path) {
    std::ifstream f(path,std::ios::binary | std::ios::ate);
    if (!f || f.tellg()<=0) return "550 File unavailable";
    const auto size=static_cast<std::size_t>(f.tellg());
    unsigned char data[40]; const auto n=std::min(size,sizeof data);
    f.seekg(0);
    if (!f.read(reinterpret_cast<char*>(data),n)) return "550 Read failed";
    std::string line="213 "+std::to_string(size)+" ";
    constexpr char hex[]="0123456789abcdef";
    for (size_t i=0;i<n;++i) { line+=hex[data[i]>>4]; line+=hex[data[i]&15]; }
    return line;
}
struct Ticket {
    std::uint32_t oldSize{},oldCrc{},newSize{},newCrc{};
    std::string path;
    bool parse(const std::string& args) {
        std::istringstream in(args); std::string extra,relative;
        if (!(in>>oldSize>>oldCrc>>newSize>>newCrc>>relative) || (in>>extra)) return false;
        path="sdmc:"+relative;
        return newSize && newSize<=oldSize && oldSize<=(16u<<20) && allowed(path);
    }
};
inline bool matches(const std::string& path,std::uint32_t length,std::uint32_t expected) {
    std::ifstream file(path,std::ios::binary | std::ios::ate);
    if (!file || file.tellg()!=static_cast<std::streamoff>(length)) return false;
    file.seekg(0);
    std::vector<Bytef> buf(32768); uLong crc=0;
    while (length) {
        auto n=std::min<std::size_t>(buf.size(),length);
        if (!file.read(reinterpret_cast<char*>(buf.data()),n)) return false;
        crc=crc32(crc,buf.data(),n); length-=n;
    }
    return crc==expected;
}
// Same-directory swap for FAT. Do not remove the original on write/verify
// errors. The next manager scan can restore a power-interrupted rename.
template<class Receiver> bool receive(const Ticket& t, Receiver recv) {
    const auto& file=t.path;
    if (!allowed(file) || !recover(file)) return false;
    const std::string backup=file+".su-bak", tmp=file+".su-tmp";
    std::error_code ec;
    struct Cleanup { const std::string& name; ~Cleanup(){std::error_code e; fs::remove(name,e);} } cleanup{tmp};
    std::ofstream out(tmp,std::ios::binary|std::ios::trunc);
    if (!out) return false;
    std::vector<char> block(32768);
    std::uint32_t left=t.newSize;
    for (;;) {
        const auto n=recv(block.data(),block.size());
        if (n<0 || static_cast<std::size_t>(n)>left) return false;
        if (!n) break;
        if (!out.write(block.data(),n)) return false;
        left-=n;
    }
    out.close();
    if (left || !out || !matches(tmp,t.newSize,t.newCrc) || !matches(file,t.oldSize,t.oldCrc)) return false;
    fs::rename(file,backup,ec);
    if (ec) return false;
    fs::rename(tmp,file,ec);
    if (ec) { fs::rename(backup,file,ec); return false; }
#ifdef __SWITCH__
    if (!switchu::commitSdCard("manager upload")) return false;
#endif
    return fs::remove(backup,ec) && !ec;
}
} // namespace switchu::transfer
