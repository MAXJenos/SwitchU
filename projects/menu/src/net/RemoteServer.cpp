#include "net/RemoteServer.hpp"
#include <switch.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <atomic>
#include <cctype>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>
#include <vector>
#include "core/DebugLog.hpp"
#include "launcher/AppListLoader.hpp"

namespace switchu::remote {
namespace {
constexpr int kPort = 8787;
std::atomic<bool> g_running{false};
std::atomic<bool> g_reload{false};
int g_listen = -1;
std::thread g_thread;
std::mutex g_mu;

std::string lower(std::string s){ for(auto&c:s)c=(char)std::tolower((unsigned char)c); return s; }
std::string urlDecode(const std::string& s){
    std::string o; for(size_t i=0;i<s.size();++i){ if(s[i]=='%'&&i+2<s.size()){ int v=0; for(int k=1;k<=2;k++){char c=s[i+k]; v=v*16+(c>='0'&&c<='9'?c-'0':(std::tolower(c)>='a'&&std::tolower(c)<='f'?std::tolower(c)-'a'+10:0));} o.push_back((char)v); i+=2;} else if(s[i]=='+') o.push_back(' '); else o.push_back(s[i]); } return o; }
std::string jsonEsc(const std::string& s){ std::string o; for(char c:s){ if(c=='"'||c=='\\'){o.push_back('\\');o.push_back(c);} else if((unsigned char)c<0x20) o.push_back(' '); else o.push_back(c);} return o; }
bool safeRel(const std::string& rel, std::string& full){
    if(rel.find("..")!=std::string::npos || rel.empty()) return false;
    if(rel.rfind("config/SwitchU/",0)!=0 && rel!="config/SwitchU" && rel.rfind("switch/SwitchU/",0)!=0) return false;
    full = "sdmc:/" + rel; return true;
}
void sendAll(int fd, const std::string& head, const std::string& body){
    std::string out = head; out += body; const char* p=out.data(); size_t left=out.size();
    while(left>0){ ssize_t n=send(fd,p,left,0); if(n<=0)break; p+=n; left-=(size_t)n; }
}
void respond(int fd, int code, const std::string& ctype, const std::string& body){
    const char* st = code==200?"OK":(code==404?"Not Found":(code==400?"Bad Request":"Error"));
    char h[256]; std::snprintf(h,sizeof(h),"HTTP/1.0 %d %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",code,st,ctype.c_str(),body.size());
    sendAll(fd,h,body);
}
std::string applistJson(){
    std::ifstream f("sdmc:/config/SwitchU/applist.bin", std::ios::binary);
    if(!f) return "[]";
    std::vector<unsigned char> d((std::istreambuf_iterator<char>(f)), {});
    if(d.size()<4) return "[]";
    auto u32=[&](size_t o){uint32_t v; memcpy(&v,d.data()+o,4); return v;};
    auto u64=[&](size_t o){uint64_t v; memcpy(&v,d.data()+o,8); return v;};
    uint32_t count=u32(0); size_t off=4; std::string out="[";
    for(uint32_t i=0;i<count && i<2000 && off+24<=d.size();++i){
        uint64_t tid=u64(off); uint32_t nlen=u32(off+8), ilen=u32(off+16); off+=24;
        if(off+nlen>d.size()) break;
        std::string name((const char*)d.data()+off, nlen); off+=nlen;
        while(!name.empty() && (name.back()=='\0'||name.back()==' ')) name.pop_back();
        off += ilen;
        if(tid==0||name.empty()) continue;
        char hex[24]; std::snprintf(hex,sizeof(hex),"%016llX",(unsigned long long)tid);
        if(out.size()>1) out+=",";
        out += "{\"title_id\":\""; out+=hex; out+="\",\"name\":\""; out+=jsonEsc(name); out+="\"}";
    }
    out+="]"; return out;
}
void handle(int fd){
    std::string req; char buf[4096]; size_t contentLen=0; size_t headerEnd=std::string::npos;
    while(true){
        ssize_t n=recv(fd,buf,sizeof(buf),0); if(n<=0) break; req.append(buf,(size_t)n);
        if(headerEnd==std::string::npos){ headerEnd=req.find("\r\n\r\n"); if(headerEnd!=std::string::npos){
            std::string h=lower(req.substr(0,headerEnd)); size_t p=h.find("content-length:"); if(p!=std::string::npos){ contentLen=(size_t)strtoul(h.c_str()+p+15,nullptr,10); } } }
        if(headerEnd!=std::string::npos && req.size()>=headerEnd+4+contentLen && contentLen>0) break;
        if(headerEnd!=std::string::npos && contentLen==0) break;
        if(req.size()>24*1024*1024) break;
    }
    if(headerEnd==std::string::npos){ respond(fd,400,"text/plain","bad request"); return; }
    std::string line=req.substr(0,req.find("\r\n"));
    std::istringstream ls(line); std::string method, target; ls>>method>>target;
    std::string path=target, query; size_t qm=target.find('?'); if(qm!=std::string::npos){ path=target.substr(0,qm); query=target.substr(qm+1); }
    auto param=[&](const char* key){ std::string k=std::string(key)+"="; size_t p=0; while((p=query.find(k,p))!=std::string::npos){ if(p==0||query[p-1]=='&'){ size_t e=query.find('&',p); return urlDecode(query.substr(p+k.size(), e==std::string::npos?std::string::npos:e-p-k.size())); } p+=k.size(); } return std::string(); };
    std::string body = req.size()>headerEnd+4 ? req.substr(headerEnd+4, contentLen) : std::string();
    try {
        if(path=="/api/ping"){ respond(fd,200,"application/json","{\"ok\":true,\"name\":\"SwitchU\",\"port\":8787}"); return; }
        if(path=="/api/apps"){ respond(fd,200,"application/json",applistJson()); return; }
        if(path=="/api/icon"){
            std::string tid=param("tid"); uint64_t id=strtoull(tid.c_str(),nullptr,16);
            int poster = param("poster")=="1";
            auto bytes = AppListLoader::loadIconData(id, poster);
            if(bytes.empty()) respond(fd,404,"image/png","");
            else respond(fd,200,"image/png",std::string((const char*)bytes.data(), bytes.size()));
            return;
        }
        if(path=="/api/artfile"){
            std::string rel="config/SwitchU/steamgriddb/"+param("tid")+"/"+param("file")+".img"; std::string full;
            if(!safeRel(rel,full) || !std::filesystem::is_regular_file(full)){ respond(fd,404,"text/plain",""); return; }
            std::ifstream f(full,std::ios::binary); std::string data((std::istreambuf_iterator<char>(f)),{});
            respond(fd,200,"application/octet-stream",data); return;
        }
        std::string rel=param("path"), full;
        if(!safeRel(rel,full)){ respond(fd,400,"text/plain","bad path"); return; }
        if(path=="/api/fs/list"){
            std::string out="["; std::error_code ec; bool first=true;
            if(std::filesystem::is_directory(full,ec)){ for(auto& e: std::filesystem::directory_iterator(full,ec)){
                if(!first) out+=","; first=false; bool dir=e.is_directory(ec);
                out += std::string("{\"name\":\"")+jsonEsc(e.path().filename().string())+"\",\"dir\":"+(dir?"true":"false")+",\"size\":"+(dir?"0":std::to_string(e.file_size(ec)))+"}"; }}
            out+="]"; respond(fd,200,"application/json",out); return;
        }
        if(path=="/api/fs/read"){
            if(!std::filesystem::is_regular_file(full)){ respond(fd,404,"text/plain",""); return; }
            std::ifstream f(full,std::ios::binary); std::string data((std::istreambuf_iterator<char>(f)),{});
            respond(fd,200,"application/octet-stream",data); return;
        }
        if(method=="POST" && path=="/api/fs/write"){
            std::error_code ec; std::filesystem::create_directories(std::filesystem::path(full).parent_path(), ec);
            std::ofstream f(full,std::ios::binary|std::ios::trunc); f.write(body.data(),(std::streamsize)body.size()); f.close();
            if(rel.find("layout.json")!=std::string::npos||rel.find("folders.json")!=std::string::npos||rel.find("steamgriddb")!=std::string::npos) requestReload();
            respond(fd,200,"application/json","{\"ok\":true}"); return;
        }
        if(method=="POST" && path=="/api/fs/delete"){
            std::error_code ec; std::filesystem::remove(full,ec); requestReload();
            respond(fd,200,"application/json","{\"ok\":true}"); return;
        }
        if(method=="POST" && path=="/api/fs/mkdir"){
            std::error_code ec; std::filesystem::create_directories(full,ec);
            respond(fd,200,"application/json","{\"ok\":true}"); return;
        }
        respond(fd,404,"text/plain","not found");
    } catch(...) { respond(fd,500,"text/plain","error"); }
}
void loop(){
    while(g_running.load()){
        sockaddr_in cl{}; socklen_t cln=sizeof(cl);
        int fd=accept(g_listen,(sockaddr*)&cl,&cln);
        if(fd<0){ if(!g_running.load()) break; svcSleepThread(20000000ULL); continue; }
        handle(fd); close(fd);
    }
}
}
std::string localIp(){
    u32 ip=0; if(R_SUCCEEDED(nifmGetCurrentIpAddress(&ip)) && ip){ char b[32]; std::snprintf(b,sizeof(b),"%u.%u.%u.%u",ip&0xFF,(ip>>8)&0xFF,(ip>>16)&0xFF,(ip>>24)&0xFF); return b; }
    return "127.0.0.1";
}
bool start(std::string& outInfo){
    std::lock_guard<std::mutex> lk(g_mu);
    if(g_running.load()){ outInfo=localIp()+":8787"; return true; }
    nifmInitialize(NifmServiceType_User);
    socketInitializeDefault();
    int s=socket(AF_INET,SOCK_STREAM,0); if(s<0){ outInfo="socket failed"; return false; }
    int one=1; setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
    sockaddr_in a{}; a.sin_family=AF_INET; a.sin_port=htons(kPort); a.sin_addr.s_addr=INADDR_ANY;
    if(bind(s,(sockaddr*)&a,sizeof(a))<0 || listen(s,4)<0){ close(s); outInfo="bind failed"; return false; }
    g_listen=s; g_running.store(true); g_thread=std::thread(loop);
    outInfo=localIp()+":8787"; return true;
}
void stop(){ std::lock_guard<std::mutex> lk(g_mu); if(!g_running.exchange(false)) return; if(g_listen>=0){ shutdown(g_listen,SHUT_RDWR); close(g_listen); g_listen=-1; } if(g_thread.joinable()) g_thread.join(); }
bool running(){ return g_running.load(); }
bool consumeReload(){ return g_reload.exchange(false); }
void requestReload(){ g_reload.store(true); }
}
