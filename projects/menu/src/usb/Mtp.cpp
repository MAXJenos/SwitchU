#include "Mtp.hpp"
#include "core/DebugLog.hpp"

#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <system_error>

#if defined(SWITCHU_MENU) && defined(__SWITCH__)
#include <haze.hpp>
#include <haze/transfer_status.hpp>
#endif

namespace switchu::usb {

#if defined(SWITCHU_MENU) && defined(__SWITCH__)
// SwitchU 自带 USB MTP 响应器（haze 直接编进主程序，不需要额外 sysmodule/插件）。
// 在 HOME 桌面期间运行，离开桌面/启动游戏前停止以释放 USB。
namespace {
class StopConsumer : public haze::EventConsumer {
public:
    haze::EventReactor* reactor = nullptr;
    void ProcessEvent() override {
        if (reactor)
            reactor->SetResult(haze::ResultStopRequested());
    }
};

constexpr const char* kPrefPath = "sdmc:/config/SwitchU/mtp_on";

bool prefEnabled() {
    std::error_code ec;
    return std::filesystem::is_regular_file(kPrefPath, ec);
}
void setPref(bool on) {
    std::error_code ec;
    if (on) {
        std::filesystem::create_directories("sdmc:/config/SwitchU", ec);
        if (FILE* f = std::fopen(kPrefPath, "wb")) std::fclose(f);
    } else {
        std::filesystem::remove(kPrefPath, ec);
    }
}

haze::PtpObjectHeap g_heap;
haze::EventReactor g_reactor;
haze::PtpResponder g_responder;
StopConsumer g_stop;
UEvent g_stopEvent{};
Thread g_thread{};
std::atomic<bool> g_enabled{false};
std::atomic<bool> g_threadLive{false};
std::atomic<bool> g_threadActive{false};
std::atomic<bool> g_serving{false};

void mtpThread(void*) {
    if (R_SUCCEEDED(haze::LoadDeviceProperties())) {
        if (R_SUCCEEDED(g_responder.Initialize(&g_reactor, &g_heap))) {
            g_stop.reactor = &g_reactor;
            if (g_reactor.AddConsumer(&g_stop, waiterForUEvent(&g_stopEvent))) {
                g_serving.store(true, std::memory_order_release);
                (void)g_responder.LoopProcess();
                g_serving.store(false, std::memory_order_release);
                g_reactor.RemoveConsumer(&g_stop);
            }
            g_responder.Finalize();
        } else {
            DebugLog::log("[mtp] responder init failed (usb:ds busy?)");
        }
    }
    g_threadActive.store(false, std::memory_order_release);
}

void ensureStarted() {
    if (g_threadLive.load(std::memory_order_acquire)) {
        if (g_threadActive.load(std::memory_order_acquire))
            return;
        threadWaitForExit(&g_thread);
        threadClose(&g_thread);
        g_threadLive.store(false, std::memory_order_release);
        g_serving.store(false, std::memory_order_release);
    }
    if (!g_enabled.load(std::memory_order_acquire))
        return;

    ueventCreate(&g_stopEvent, false);
    g_reactor.SetResult(haze::ResultSuccess());
    if (R_FAILED(threadCreate(&g_thread, mtpThread, nullptr, nullptr, 0x10000, 0x2E, 2)) &&
        R_FAILED(threadCreate(&g_thread, mtpThread, nullptr, nullptr, 0x10000, 0x2E, -2))) {
        DebugLog::log("[mtp] threadCreate failed");
        return;
    }
    g_threadActive.store(true, std::memory_order_release);
    g_threadLive.store(true, std::memory_order_release);
    threadStart(&g_thread);
    DebugLog::log("[mtp] built-in responder starting");
}

void ensureStopped() {
    if (!g_threadLive.load(std::memory_order_acquire))
        return;
    ueventSignal(&g_stopEvent);
    threadWaitForExit(&g_thread);
    threadClose(&g_thread);
    g_threadLive.store(false, std::memory_order_release);
    g_threadActive.store(false, std::memory_order_release);
    g_serving.store(false, std::memory_order_release);
    DebugLog::log("[mtp] built-in responder stopped");
}
} // namespace
#endif

#if !(defined(SWITCHU_MENU) && defined(__SWITCH__))
namespace {
constexpr const char* kEnableFlag = "sdmc:/config/SwitchU/mtp_enable";

bool pathExists(const char* path) {
    std::error_code ec;
    return std::filesystem::exists(path, ec);
}
} // namespace
#endif

bool mtpModuleInstalled() {
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    // Built into SwitchU itself now — nothing extra to install.
    return true;
#elif defined(__SWITCH__)
    return pathExists("sdmc:/atmosphere/contents/01000000000008FE/exefs.nsp")
        || pathExists("sdmc:/atmosphere/contents/01000000000008FE/exefs/main")
        || pathExists("sdmc:/ams_contents/01000000000008FE/exefs.nsp")
        || pathExists("sdmc:/ams_contents/01000000000008FE/exefs/main");
#else
    return false;
#endif
}

void mtpStart() {
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    setPref(true);
    g_enabled.store(true, std::memory_order_release);
    ensureStarted();
#elif defined(__SWITCH__)
    std::error_code ec;
    std::filesystem::create_directories("sdmc:/config/SwitchU", ec);
    if (FILE* f = std::fopen(kEnableFlag, "wb"))
        std::fclose(f);
#else
#endif
}

void mtpStop() {
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    setPref(false);
    g_enabled.store(false, std::memory_order_release);
    ensureStopped();
#elif defined(__SWITCH__)
    std::error_code ec;
    std::filesystem::remove(kEnableFlag, ec);
#endif
}

void mtpResume() {
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    if (!prefEnabled()) return;
    g_enabled.store(true, std::memory_order_release);
    ensureStarted();
#endif
}

void mtpSuspend() {
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    g_enabled.store(false, std::memory_order_release);
    ensureStopped();
#elif defined(__SWITCH__)
    std::error_code ec;
    std::filesystem::remove(kEnableFlag, ec);
#endif
}

bool mtpConnected() {
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    return g_enabled.load(std::memory_order_acquire);
#elif defined(__SWITCH__)
    std::error_code ec;
    return std::filesystem::is_regular_file(kEnableFlag, ec);
#else
    return false;
#endif
}

bool consumeMtpArtworkChange() {
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    auto& status = haze::GetTransferStatus();
    if (status.op.load(std::memory_order_acquire) == haze::TransferOp_Receive)
        return false;
    return status.artwork_changed.exchange(false, std::memory_order_acq_rel);
#else
    return false;
#endif
}

void mtpGetStatus(MtpStatus& out) {
    out = {};
#if defined(SWITCHU_MENU) && defined(__SWITCH__)
    out.connected = g_enabled.load(std::memory_order_acquire)
        && g_threadActive.load(std::memory_order_acquire);
#else
    out.connected = mtpConnected();
#endif
}

} // namespace switchu::usb
