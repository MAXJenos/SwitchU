#include "net/RemoteServer.hpp"
#include "net/ArtworkTransfer.hpp"
#include "net/SocketRuntime.hpp"
#include <switch.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#include <sys/time.h>
#include <sys/select.h>
#include <cerrno>
#include <algorithm>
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
#include <nxui/third_party/stb/stb_image.h>
#include <nxui/third_party/stb/stb_image_write.h>
#include <functional>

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
void sendRawAll(int fd, const char* p, size_t left){
    while(left>0){ ssize_t n=send(fd,p,left,0); if(n<=0)break; p+=n; left-=(size_t)n; }
}
void sendAll(int fd, const std::string& head, const std::string& body){
    // Send head and body separately: avoids copying multi-MB artwork/icon
    // payloads into a temporary concatenated string.
    sendRawAll(fd, head.data(), head.size());
    sendRawAll(fd, body.data(), body.size());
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
    uint32_t count=u32(0); size_t off=4; std::string out="["; out.reserve(65536);
    for(uint32_t i=0;i<count && i<2000 && off+24<=d.size();++i){
        uint64_t tid=u64(off); uint32_t nlen=u32(off+8), ilen=u32(off+12); off+=24;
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
    // UDP connect trick: no packet is sent; the kernel picks the outgoing
    // interface address so we learn the console's current LAN IP safely.
    if (!switchu::net::ensureSockets()) return "";
    std::string ip;
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s >= 0) {
        sockaddr_in a{}; a.sin_family = AF_INET; a.sin_port = htons(53);
        a.sin_addr.s_addr = inet_addr("8.8.8.8");
        if (connect(s, (sockaddr*)&a, sizeof(a)) == 0) {
            sockaddr_in b{}; socklen_t bl = sizeof(b);
            if (getsockname(s, (sockaddr*)&b, &bl) == 0) {
                unsigned v = ntohl(b.sin_addr.s_addr);
                char buf[32]{};
                std::snprintf(buf, sizeof(buf), "%u.%u.%u.%u",
                              (v >> 24) & 255, (v >> 16) & 255, (v >> 8) & 255, v & 255);
                ip = buf;
            }
        }
        close(s);
    }
    switchu::net::releaseSockets();
    if (ip == "0.0.0.0") ip.clear();
    return ip;
}
bool start(std::string& outInfo){
    std::lock_guard<std::mutex> lk(g_mu);
    if(g_running.load()){ outInfo="8787"; return true; }
    if (!switchu::net::ensureSockets()) { outInfo="socket init failed"; return false; }
    int s=socket(AF_INET,SOCK_STREAM,0); if(s<0){ switchu::net::releaseSockets(); outInfo="socket failed"; return false; }
    int one=1; setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
    sockaddr_in a{}; a.sin_family=AF_INET; a.sin_port=htons(kPort); a.sin_addr.s_addr=INADDR_ANY;
    if(bind(s,(sockaddr*)&a,sizeof(a))<0 || listen(s,4)<0){ close(s); switchu::net::releaseSockets(); outInfo="bind failed"; return false; }
    g_listen=s; g_running.store(true); g_thread=std::thread(loop);
    outInfo="8787"; return true;
}
void stop(){ std::lock_guard<std::mutex> lk(g_mu); if(!g_running.exchange(false)) return; if(g_listen>=0){ shutdown(g_listen,SHUT_RDWR); close(g_listen); g_listen=-1; } if(g_thread.joinable()) g_thread.join(); switchu::net::releaseSockets(); }
bool running(){ return g_running.load(); }
bool consumeReload(){ return g_reload.exchange(false); }
void requestReload(){ g_reload.store(true); }

namespace {
std::atomic<bool> g_ftpRunning{false};
int g_ftpListen=-1;
Thread g_ftpThreadRaw{};
std::mutex g_ftpMu;
bool g_ftpThreadCreated=false;
bool g_ftpSocketHeld=false;
std::atomic<int> g_ftpClientFd{-1};
void ftpSetTimeout(int fd, int seconds){
    timeval tv{}; tv.tv_sec = seconds; tv.tv_usec = 0;
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
}
std::string ftpSd(const std::string& arg, const std::string& cwd){
    std::string rel = arg;
    if(rel.empty()) rel=cwd;
    else if(rel[0]!='/') rel = (cwd=="/"?"":cwd) + "/" + rel;
    while(rel.size()>1 && rel.back()=='/') rel.pop_back();
    if(rel.find("..")!=std::string::npos) return "";
    return "sdmc:" + rel;
}
std::string ftpDirOf(const std::string& cwd,const std::string& arg){
    std::string rel;
    if(arg.empty()||arg=="/") rel="/";
    else if(arg[0]=='/') rel=arg;
    else rel=(cwd=="/"?"":cwd)+"/"+arg;
    // normalize . and ..
    std::vector<std::string> parts; std::string cur; for(char c:rel){ if(c=='/'){ if(!cur.empty()){ if(cur==".."){ if(!parts.empty()) parts.pop_back(); } else if(cur!=".") parts.push_back(cur); cur.clear(); } } else cur+=c; }
    if(!cur.empty()){ if(cur==".."){ if(!parts.empty()) parts.pop_back(); } else if(cur!=".") parts.push_back(cur); }
    std::string out="/"; for(size_t i=0;i<parts.size();++i){ if(i) out+="/"; out+=parts[i]; } return out;
}
void ftpReply(int fd,const std::string& line){ std::string s=line+"\r\n"; send(fd,s.data(),s.size(),0); }
// Wait for a passive data connection while still honouring stopFtp(): a blind
// accept() could block menu shutdown for the full timeout if PASV was left open.
int ftpAcceptData(int pasv){
    if(pasv < 0) return -1;
    for(int i=0;i<120 && g_ftpRunning.load(); ++i){
        fd_set rfds; FD_ZERO(&rfds); FD_SET(pasv,&rfds);
        timeval tv{}; tv.tv_sec=1; tv.tv_usec=0;
        int sel = select(pasv+1,&rfds,nullptr,nullptr,&tv);
        if(sel < 0){ if(errno==EINTR) continue; return -1; }
        if(sel == 0) continue;
        if(FD_ISSET(pasv,&rfds)) return accept(pasv,nullptr,nullptr);
    }
    return -1;
}
// Server-side thumbnail: PC/APK managers only need small previews for the
// game list / strip. Generating a JPEG here avoids transferring multi-MB
// full artwork over Wi-Fi for every cell.
bool ftpMakeThumb(const std::string& full, int maxDim, std::vector<unsigned char>& out){
    std::ifstream f(full, std::ios::binary);
    if(!f) return false;
    f.seekg(0, std::ios::end);
    std::streamoff len = f.tellg();
    if(len <= 0 || len > 32ll * 1024ll * 1024ll) return false;
    f.seekg(0, std::ios::beg);
    std::vector<unsigned char> raw((size_t)len);
    if(!f.read(reinterpret_cast<char*>(raw.data()), len)) return false;
    int w=0, h=0, n=0;
    stbi_uc* px = stbi_load_from_memory(raw.data(), (int)raw.size(), &w, &h, &n, 4);
    if(!px || w <= 0 || h <= 0){ if(px) stbi_image_free(px); return false; }
    maxDim = std::clamp(maxDim, 32, 512);
    int tw = w, th = h;
    if(std::max(w, h) > maxDim){
        if(w >= h){ tw = maxDim; th = std::max(1, (int)std::lround((double)h * tw / w)); }
        else { th = maxDim; tw = std::max(1, (int)std::lround((double)w * th / h)); }
    }
    std::vector<unsigned char> rgb((size_t)tw * (size_t)th * 3);
    const bool sameSize = (tw == w && th == h);
    for(int y=0; y<th; ++y){
        double fy = sameSize ? (double)y : ((y + 0.5) * h / th - 0.5);
        int y0 = std::clamp((int)std::floor(fy), 0, h - 1);
        int y1 = std::min(y0 + 1, h - 1);
        double wy = std::clamp(fy - y0, 0.0, 1.0);
        for(int x=0; x<tw; ++x){
            double fx = sameSize ? (double)x : ((x + 0.5) * w / tw - 0.5);
            int x0 = std::clamp((int)std::floor(fx), 0, w - 1);
            int x1 = std::min(x0 + 1, w - 1);
            double wx = std::clamp(fx - x0, 0.0, 1.0);
            for(int c=0; c<3; ++c){
                double a = px[((size_t)y0 * w + x0) * 4 + c] * (1.0 - wx) + px[((size_t)y0 * w + x1) * 4 + c] * wx;
                double b = px[((size_t)y1 * w + x0) * 4 + c] * (1.0 - wx) + px[((size_t)y1 * w + x1) * 4 + c] * wx;
                rgb[((size_t)y * tw + x) * 3 + c] = (unsigned char)std::clamp(a * (1.0 - wy) + b * wy + 0.5, 0.0, 255.0);
            }
        }
    }
    stbi_image_free(px);
    out.clear();
    auto cb = [](void* ctx, void* data, int size){
        auto* v = static_cast<std::vector<unsigned char>*>(ctx);
        auto* p = static_cast<unsigned char*>(data);
        v->insert(v->end(), p, p + size);
    };
    if(!stbi_write_jpg_to_func(cb, &out, tw, th, 3, rgb.data(), 82) || out.empty())
        return false;
    return true;
}
void ftpSession(int c){
    std::string cwd="/"; int pasv=-1; char buf[2048]; std::string pending;
    DebugLog::log("[ftp] client connected fd=%d", c);
    ftpReply(c,"220 SwitchU FTP ready");
    while(true){
        std::string acc;
        while(true){
            if(!g_ftpRunning.load()) goto done;
            size_t nl=pending.find('\n');
            if(nl!=std::string::npos){ acc=pending.substr(0,nl); pending.erase(0,nl+1); break; }
            // Wait for the current client while also watching the listen socket:
            // a dropped Wi-Fi/background client leaves a half-open control socket
            // that used to block every reconnect until the idle timeout expired.
            // Accept a fresh connection immediately and retire the stale session.
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(c,&rfds);
            int maxfd=c;
            const int lfd = g_ftpListen;
            if(lfd>=0){ FD_SET(lfd,&rfds); if(lfd>maxfd) maxfd=lfd; }
            timeval tv{}; tv.tv_sec=1; tv.tv_usec=0;
            const int sel=select(maxfd+1,&rfds,nullptr,nullptr,&tv);
            if(!g_ftpRunning.load()) goto done;
            if(sel<0){ if(errno==EINTR) continue; goto done; }
            if(sel==0) continue;
            if(lfd>=0 && FD_ISSET(lfd,&rfds)){
                int nc=accept(lfd,nullptr,nullptr);
                if(nc>=0){
                    DebugLog::log("[ftp] new client replaces fd=%d with fd=%d", c, nc);
                    if(pasv>=0){ close(pasv); pasv=-1; }
                    close(c);
                    c=nc;
                    g_ftpClientFd.store(c);
                    ftpSetTimeout(c, 120);
                    cwd="/";
                    pending.clear();
                    ftpReply(c,"220 SwitchU FTP ready");
                    continue;
                }
            }
            if(!FD_ISSET(c,&rfds)) continue;
            ssize_t n=recv(c,buf,sizeof(buf),0);
            if(n<=0) goto done;
            pending.append(buf,(size_t)n);
            if(pending.size()>8192) pending.clear();
        }
        while(!acc.empty() && (acc.back()=='\r'||acc.back()=='\n')) acc.pop_back();
        {
            std::string cmd,arg; size_t sp=acc.find(' '); if(sp==std::string::npos){cmd=acc;} else {cmd=acc.substr(0,sp); arg=acc.substr(sp+1);} acc.clear();
            for(auto&ch:cmd) ch=(char)std::toupper((unsigned char)ch);
            int thumbSize = 160;
            if(cmd=="THUMB"){
                size_t sp2 = arg.find(' ');
                if(sp2 != std::string::npos){
                    thumbSize = std::atoi(arg.substr(0, sp2).c_str());
                    arg = arg.substr(sp2 + 1);
                }
            }
            bool recursiveList = false;
            if((cmd=="LIST"||cmd=="NLST") && arg.size() >= 2 && arg[0]=='-' && (arg[1]=='R'||arg[1]=='r')){
                recursiveList = true;
                arg.erase(0, 2);
                while(!arg.empty() && arg[0]==' ') arg.erase(0, 1);
            }
            std::string full=ftpSd(arg,cwd);
            if(cmd=="SUFILE"){ ftpReply(c,"200 SUFILE 1"); continue; }
            if(cmd=="SUHEAD"){
                if(!transfer::allowed(full) || !transfer::recover(full)) ftpReply(c,"550 Check artwork or backup");
                else ftpReply(c,transfer::prefix(full));
                continue;
            }
            if(cmd=="SUPUT"){
                transfer::Ticket ticket;
                if(pasv<0){ ftpReply(c,"425 Use PASV first"); continue; }
                if(!ticket.parse(arg)){close(pasv);pasv=-1;ftpReply(c,"550 Invalid transfer");continue;}
                ftpReply(c,"150 Opening data connection");
                int d=ftpAcceptData(pasv); close(pasv); pasv=-1;
                bool ok=false;
                if(d>=0){
                    ftpSetTimeout(d,30);
                    try { ok=transfer::receive(ticket,[d](char* data,size_t size)->ssize_t{
                        return g_ftpRunning.load() ? recv(d,data,size,0) : -1;
                    }); } catch(...) { ok=false; }
                    close(d);
                }
                // Pixel-equivalent writes do not need a full desktop reload.
                ftpReply(c,ok?"226 Verified":"426 Transfer rejected");continue;
            }
            if(cmd=="USER"||cmd=="ACCT"||cmd=="TYPE"||cmd=="OPTS"||cmd=="NOOP"){ ftpReply(c,"200 OK"); }
            else if(cmd=="PASS"){ ftpReply(c,"230 Login successful"); }
            else if(cmd=="SYST"){ ftpReply(c,"215 UNIX Type: L8"); }
            else if(cmd=="FEAT"){ ftpReply(c,"211-Features:"); ftpReply(c," UTF8"); ftpReply(c,"211 End"); }
            else if(cmd=="PWD"||cmd=="XPWD"){ ftpReply(c,"257 \""+cwd+"\" is current directory"); }
            else if(cmd=="CWD"||cmd=="XCWD"){ std::string d=ftpDirOf(cwd,arg); std::error_code ec; if(d!="/" && !std::filesystem::is_directory(std::string("sdmc:")+d,ec)){ ftpReply(c,"550 No such directory"); } else { cwd=d; ftpReply(c,"250 OK"); } }
            else if(cmd=="CDUP"){ cwd=ftpDirOf(cwd,".."); ftpReply(c,"250 OK"); }
            else if(cmd=="PASV"||cmd=="EPSV"){
                if(pasv>=0){ close(pasv); pasv=-1; }
                pasv=socket(AF_INET,SOCK_STREAM,0); int one=1; setsockopt(pasv,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
                sockaddr_in a{}; a.sin_family=AF_INET; a.sin_addr.s_addr=INADDR_ANY; a.sin_port=0;
                if(pasv<0 || bind(pasv,(sockaddr*)&a,sizeof(a))<0 || listen(pasv,1)<0){ if(pasv>=0) close(pasv); pasv=-1; ftpReply(c,"425 Cannot open passive"); }
                else { ftpSetTimeout(pasv, 120);
                    sockaddr_in b{}; socklen_t bl=sizeof(b); getsockname(pasv,(sockaddr*)&b,&bl); int port=ntohs(b.sin_port);
                    if(cmd=="EPSV") ftpReply(c,"229 Entering Extended Passive Mode (|||"+std::to_string(port)+"|)");
                    else { char ip[32]="127,0,0,1"; sockaddr_in peer{}; socklen_t pl=sizeof(peer); if(getpeername(c,(sockaddr*)&peer,&pl)==0){ unsigned v=ntohl(peer.sin_addr.s_addr); std::snprintf(ip,sizeof(ip),"%u,%u,%u,%u",(v>>24)&255,(v>>16)&255,(v>>8)&255,v&255);} ftpReply(c,std::string("227 Entering Passive Mode (")+ip+","+(std::to_string(port/256))+","+std::to_string(port%256)+")"); }
                    DebugLog::log("[ftp] PASV port=%d", port);
                }
            }
            else if(cmd=="SIZE"){ std::error_code ec; if(full.empty()||!std::filesystem::is_regular_file(full,ec)) ftpReply(c,"550 Not a file"); else ftpReply(c,"213 "+std::to_string(std::filesystem::file_size(full,ec))); }
            else if(cmd=="MLSD"){
                ftpReply(c,"500 MLSD unsupported");
            }
            else if(cmd=="LIST"||cmd=="NLST"){
                if(pasv<0){ ftpReply(c,"425 Use PASV first"); continue; }
                ftpReply(c,"150 Opening data connection"); int d=ftpAcceptData(pasv); close(pasv); pasv=-1;
                if(d<0) DebugLog::log("[ftp] LIST accept failed");
                if(d>=0){ ftpSetTimeout(d, 120); std::error_code ec; if(!full.empty()&&std::filesystem::is_directory(full,ec)){
                        if(recursiveList){
                            std::function<void(const std::filesystem::path&, const std::string&)> walk;
                            walk = [&](const std::filesystem::path& dir, const std::string& rel){
                                std::error_code dec;
                                for(auto& e: std::filesystem::directory_iterator(dir,dec)){
                                    if(!g_ftpRunning.load()) return;
                                    std::string nm=e.path().filename().string();
                                    bool isdir=e.is_directory(ec);
                                    std::string relp = rel.empty() ? nm : rel + "/" + nm;
                                    if(cmd=="NLST"){ std::string l=relp+"\r\n"; send(d,l.data(),l.size(),0); }
                                    else { char line[1024]; std::snprintf(line,sizeof(line),"%s 1 owner group %10llu Jan 01 00:00 %s\r\n",isdir?"drwxr-xr-x":"-rw-r--r--",(unsigned long long)(isdir?0:e.file_size(ec)),relp.c_str()); send(d,line,strlen(line),0); }
                                    if(isdir) walk(e.path(), relp);
                                }
                            };
                            walk(full, "");
                        } else {
                            std::error_code dec;
                            for(auto& e: std::filesystem::directory_iterator(full,dec)){ std::string nm=e.path().filename().string(); bool dir=e.is_directory(ec); if(cmd=="NLST"){ std::string l=nm+"\r\n"; send(d,l.data(),l.size(),0);} else { char line[512]; std::snprintf(line,sizeof(line),"%s 1 owner group %10llu Jan 01 00:00 %s\r\n",dir?"drwxr-xr-x":"-rw-r--r--",(unsigned long long)(dir?0:e.file_size(ec)),nm.c_str()); send(d,line,strlen(line),0); } }
                        }
                    } else { std::string l=arg+"\r\n"; send(d,l.data(),l.size(),0); }
                    close(d); }
                ftpReply(c,"226 Transfer complete");
            }
            else if(cmd=="THUMB"){
                if(pasv<0){ ftpReply(c,"425 Use PASV first"); continue; }
                std::error_code ec;
                if(full.empty()||!std::filesystem::is_regular_file(full,ec)){ ftpReply(c,"550 File not found"); continue; }
                std::vector<unsigned char> jpg;
                if(!ftpMakeThumb(full, thumbSize, jpg)){ ftpReply(c,"550 Thumb failed"); continue; }
                ftpReply(c,"150 Opening data connection"); int d=ftpAcceptData(pasv); close(pasv); pasv=-1;
                if(d>=0){ ftpSetTimeout(d, 120); size_t off=0; while(off<jpg.size()){ ssize_t w=send(d,reinterpret_cast<const char*>(jpg.data())+off,jpg.size()-off,0); if(w<=0) break; off+=(size_t)w; } close(d); }
                ftpReply(c,"226 Transfer complete");
            }
            else if(cmd=="RETR"){
                if(pasv<0){ ftpReply(c,"425 Use PASV first"); continue; }
                std::error_code ec; if(full.empty()||!std::filesystem::is_regular_file(full,ec)){ DebugLog::log("[ftp] RETR not found: %s", full.c_str()); ftpReply(c,"550 File not found"); continue; }
                ftpReply(c,"150 Opening data connection"); int d=ftpAcceptData(pasv); close(pasv); pasv=-1;
                if(d<0) DebugLog::log("[ftp] RETR accept failed");
                if(d>=0){ ftpSetTimeout(d, 120); std::ifstream f(full,std::ios::binary); std::vector<char> b(32768); while(f){ f.read(b.data(),(std::streamsize)b.size()); std::streamsize n=f.gcount(); if(n>0){ ssize_t off=0; while(off<n){ ssize_t w=send(d,b.data()+off,(size_t)(n-off),0); if(w<=0)break; off+=w; } } } close(d); }
                ftpReply(c,"226 Transfer complete");
            }
            else if(cmd=="STOR"){
                if(pasv<0){ ftpReply(c,"425 Use PASV first"); continue; }
                std::error_code ec; std::filesystem::create_directories(std::filesystem::path(full).parent_path(),ec);
                ftpReply(c,"150 Opening data connection"); int d=ftpAcceptData(pasv); close(pasv); pasv=-1;
                bool ok=false;
                if(d>=0){ ftpSetTimeout(d, 120); std::ofstream f(full,std::ios::binary|std::ios::trunc); ssize_t n; while((n=recv(d,buf,sizeof(buf),0))>0) f.write(buf,n); ok=f.good(); f.close(); close(d); }
                requestReload();
                ftpReply(c,ok?"226 Transfer complete":"426 Transfer aborted");
            }
            else if(cmd=="DELE"){ std::error_code ec; if(full.empty()||!std::filesystem::remove(full,ec)) ftpReply(c,"550 Delete failed"); else { requestReload(); ftpReply(c,"250 Deleted"); } }
            else if(cmd=="MKD"||cmd=="XMKD"){ std::error_code ec; std::filesystem::create_directories(full,ec); ftpReply(c,"257 \"created\""); }
            else if(cmd=="RMD"||cmd=="XRMD"){ std::error_code ec; std::filesystem::remove(full,ec); ftpReply(c,"250 Removed"); }
            else if(cmd=="QUIT"){ ftpReply(c,"221 Bye"); break; }
            else { ftpReply(c,"502 Command not implemented"); }
        }
    }
done:
    if(pasv>=0){ close(pasv); }
    close(c);
    DebugLog::log("[ftp] client closed fd=%d", c);
}
void ftpLoop(void*){
    while(g_ftpRunning.load()){
        int c=accept(g_ftpListen,nullptr,nullptr);
        if(c<0){ if(!g_ftpRunning.load()) break; svcSleepThread(20000000ULL); continue; }
        if(!g_ftpRunning.load()){ close(c); break; }
        ftpSetTimeout(c, 120);
        g_ftpClientFd.store(c);
        DebugLog::log("[ftp] serving client fd=%d", c);
        ftpSession(c);
        g_ftpClientFd.store(-1);
    }
}
}
bool startFtp(){
    std::lock_guard<std::mutex> lk(g_ftpMu);
    if(g_ftpRunning.load()) return true;
    // libnx ref-counts socketInitialize; ignore "already initialized".
    if (!switchu::net::ensureSockets()) { DebugLog::log("[ftp] start failed: socket init"); return false; }
    g_ftpSocketHeld = true;
    int s=socket(AF_INET,SOCK_STREAM,0);
    if(s<0){ DebugLog::log("[ftp] start failed: socket()<0"); switchu::net::releaseSockets(); g_ftpSocketHeld=false; return false; }
    int one=1; setsockopt(s,SOL_SOCKET,SO_REUSEADDR,&one,sizeof(one));
    sockaddr_in a{}; a.sin_family=AF_INET; a.sin_addr.s_addr=INADDR_ANY; a.sin_port=htons(5000);
    if(bind(s,(sockaddr*)&a,sizeof(a))<0 || listen(s,4)<0){ DebugLog::log("[ftp] start failed: bind/listen port 5000"); close(s); switchu::net::releaseSockets(); g_ftpSocketHeld=false; return false; }
    g_ftpListen=s; g_ftpRunning.store(true);
    // 256 KiB stack: std::thread's default stack is too small for filesystem +
    // buffered RETR/STOR paths and crashed the menu on the first transfer.
    Result trc = threadCreate(&g_ftpThreadRaw, ftpLoop, nullptr, nullptr, 0x40000, 0x2C, 2);
    if (R_FAILED(trc)) trc = threadCreate(&g_ftpThreadRaw, ftpLoop, nullptr, nullptr, 0x40000, 0x2C, -2);
    if (R_FAILED(trc)) {
        DebugLog::log("[ftp] threadCreate failed: 0x%x", (unsigned)trc);
        g_ftpRunning.store(false); g_ftpListen=-1; close(s);
        switchu::net::releaseSockets(); g_ftpSocketHeld=false;
        return false;
    }
    g_ftpThreadCreated=true;
    threadStart(&g_ftpThreadRaw);
    DebugLog::log("[ftp] listening on port 5000 (fd=%d)", s);
    return true;
}
void stopFtp(){
    {
        std::lock_guard<std::mutex> lk(g_ftpMu);
        if(!g_ftpRunning.exchange(false)) return;
        if(g_ftpListen>=0){ shutdown(g_ftpListen,SHUT_RDWR); close(g_ftpListen); g_ftpListen=-1; }
        int cf = g_ftpClientFd.exchange(-1);
        if(cf>=0) shutdown(cf, SHUT_RDWR);
    }
    if (g_ftpThreadCreated) {
        threadWaitForExit(&g_ftpThreadRaw);
        threadClose(&g_ftpThreadRaw);
        g_ftpThreadCreated = false;
    }
    svcSleepThread(30000000ULL);
    if (g_ftpSocketHeld) { g_ftpSocketHeld = false; switchu::net::releaseSockets(); }
}
bool ftpRunning(){ return g_ftpRunning.load(); }

}
