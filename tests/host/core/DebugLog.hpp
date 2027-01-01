#pragma once
// The host test does not need libnx or a console log sink.
struct DebugLog { static void log(const char*, ...) {} };
