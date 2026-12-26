#include "net/SocketRuntime.hpp"

#include <switch.h>
#include <mutex>

namespace switchu::net {
namespace {
std::mutex g_socketMu;
int g_socketRefs = 0;
} // namespace

bool ensureSockets() {
    std::lock_guard<std::mutex> lock(g_socketMu);
    if (g_socketRefs > 0) {
        ++g_socketRefs;
        return true;
    }
    const Result rc = socketInitializeDefault();
    if (R_FAILED(rc))
        return false;
    g_socketRefs = 1;
    return true;
}

void releaseSockets() {
    std::lock_guard<std::mutex> lock(g_socketMu);
    if (g_socketRefs <= 0)
        return;
    --g_socketRefs;
    if (g_socketRefs == 0)
        socketExit();
}

} // namespace switchu::net
