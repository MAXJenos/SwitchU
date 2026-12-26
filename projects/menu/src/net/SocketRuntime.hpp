#pragma once

namespace switchu::net {

// Process-wide socket (libnx bsd/soc:) reference counting.
//
// libnx's socketInitialize/socketExit are NOT ref-counted: calling
// socketInitializeDefault() a second time returns LibnxError_AlreadyInitialized,
// and any socketExit() tears down bsd for the whole process. SwitchU has several
// independent users of sockets (ThemeHttp/libcurl, the built-in FTP server, the
// legacy remote editor server), so they all hold a reference through these
// helpers instead of calling libnx directly.
bool ensureSockets();
void releaseSockets();

} // namespace switchu::net
