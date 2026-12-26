#pragma once
#include <string>
namespace switchu::remote {
// Built-in LAN editor server (Wi-Fi or dock Ethernet). No extra sysmodules.
bool start(std::string& outInfo);
void stop();
bool running();
bool consumeReload();
void requestReload();
std::string localIp();
bool startFtp();
void stopFtp();
bool ftpRunning();
}
