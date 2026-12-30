#pragma once

#include <cstdint>

#if defined(__SWITCH__)
#include <switch.h>
#endif

namespace switchu::usb {

// True when optional SwitchU-MTP (01000000000008FE) is installed on the SD.
bool mtpModuleInstalled();

// Turn the built-in USB MTP responder ON (persists the user preference).
void mtpStart();

// Turn it OFF and forget the preference (settings toggle).
void mtpStop();

// Resume the responder on HOME only if the user previously enabled it.
void mtpResume();

// Temporarily release USB (launching games/homebrew, menu exit) but keep the
// user preference so returning to HOME resumes it.
void mtpSuspend();

// Checks if the console is actively connected to a USB host.
bool mtpConnected();
bool consumeMtpArtworkChange();

enum class MtpOp { None, Receive, Send, Delete };

struct MtpStatus {
    bool     connected = false;
    MtpOp    op = MtpOp::None;
    uint64_t done = 0;
    uint64_t total = 0;
    uint64_t bytes = 0;
    uint32_t received = 0;
    uint32_t sent = 0;
    uint32_t deleted = 0;
    char     name[128] = {};
};

void mtpGetStatus(MtpStatus& out);

} // namespace switchu::usb
