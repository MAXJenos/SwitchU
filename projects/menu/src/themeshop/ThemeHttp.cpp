#include "ThemeHttp.hpp"

#include "core/DebugLog.hpp"
#include "net/SocketRuntime.hpp"

#include <nxui/core/I18n.hpp>

#include <curl/curl.h>
#include <curlpp/Easy.hpp>
#include <curlpp/Exception.hpp>
#include <curlpp/Infos.hpp>
#include <curlpp/Options.hpp>
#include <curlpp/cURLpp.hpp>
#include <switch.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <ctime>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <vector>

namespace {

std::mutex g_themeHttpMutex;
bool g_nifmInitialized = false;
bool g_socketInitialized = false;
bool g_curlInitialized = false;
// DNS answers and open connections shared by every request. Requests are
// serialized by g_themeHttpMutex, so the share needs no lock callbacks. Art
// downloads hit the same two hosts back to back; without this each one paid a
// fresh DNS lookup and TLS handshake.
CURLSH* g_share = nullptr;

constexpr int kRequestAttemptCount = 2;
// Pack files can be several MiB; JSON catalogs are much smaller. A hard cap
// keeps a runaway or hostile response from filling the 224 MiB menu heap.
constexpr std::size_t kMaxHttpBodyBytes = 64u * 1024u * 1024u;

std::string resultToString(Result rc) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "0x%08X", (unsigned int)rc);
    return buf;
}

// Localized message with a single {token} placeholder. The English fallback
// keeps the token so a missing translation still renders the original text.
std::string trFormat(const char* key,
                     const char* fallback,
                     const std::string& token,
                     const std::string& value) {
    std::string text = nxui::I18n::instance().tr(key, fallback);
    const std::size_t pos = text.find(token);
    if (pos != std::string::npos)
        text.replace(pos, token.size(), value);
    else
        text += value;
    return text;
}

bool runtimeInitializedLocked() {
    return g_nifmInitialized && g_socketInitialized && g_curlInitialized;
}

void shutdownRuntimeLocked() {
    if (g_share) {
        curl_share_cleanup(g_share);
        g_share = nullptr;
    }
    if (g_curlInitialized) {
        curl_global_cleanup();
        g_curlInitialized = false;
    }
    if (g_socketInitialized) {
        switchu::net::releaseSockets();
        g_socketInitialized = false;
    }
    if (g_nifmInitialized) {
        nifmExit();
        g_nifmInitialized = false;
    }
}

bool initializeRuntimeLocked() {
    if (runtimeInitializedLocked())
        return true;

    if (!g_nifmInitialized) {
        Result rc = nifmInitialize(NifmServiceType_User);
        if (R_FAILED(rc)) {
            DebugLog::log("[themeshop] nifmInitialize failed: %s", resultToString(rc).c_str());
            shutdownRuntimeLocked();
            return false;
        }
        g_nifmInitialized = true;
    }

    if (!g_socketInitialized) {
        if (!switchu::net::ensureSockets()) {
            DebugLog::log("[themeshop] socket init failed");
            shutdownRuntimeLocked();
            return false;
        }
        g_socketInitialized = true;
    }

    if (!g_curlInitialized) {
        CURLcode rc = curl_global_init(CURL_GLOBAL_DEFAULT);
        if (rc != CURLE_OK) {
            DebugLog::log("[themeshop] curl_global_init failed: %s", curl_easy_strerror(rc));
            shutdownRuntimeLocked();
            return false;
        }
        g_curlInitialized = true;
    }

    if (!g_share) {
        g_share = curl_share_init();
        if (g_share) {
            curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
            curl_share_setopt(g_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_CONNECT);
        }
    }

    DebugLog::log("[themeshop] http runtime ready");
    return true;
}

void ensureInternetConnectionReady(const std::string& url) {
    NifmInternetConnectionStatus status = NifmInternetConnectionStatus_ConnectingUnknown1;
    u32 strength = 0;
    Result rc = nifmGetInternetConnectionStatus(nullptr, &strength, &status);
    if (R_FAILED(rc)) {
        throw std::runtime_error("nifmGetInternetConnectionStatus failed: " + resultToString(rc));
    }
    if (status != NifmInternetConnectionStatus_Connected) {
        throw std::runtime_error("Internet connection is not ready for " + url);
    }
}

bool isAbortRequested(const themeshop::http::AbortCheck& shouldAbort) {
    return shouldAbort && shouldAbort();
}

// Optional user proxy, read once per process from
// sdmc:/config/SwitchU/http_proxy.txt (single line, e.g.
// "http://192.168.1.10:7890" or "socks5h://192.168.1.10:1080"). Empty or
// missing file keeps direct connections.
const std::string& configuredProxyUrl() {
    static std::once_flag once;
    static std::string proxy;
    std::call_once(once, []() {
        std::ifstream file("sdmc:/config/SwitchU/http_proxy.txt");
        if (!file.is_open())
            return;
        std::string line;
        if (!std::getline(file, line))
            return;
        while (!line.empty()
               && (line.back() == '\r' || line.back() == '\n'
                   || line.back() == ' ' || line.back() == '\t'))
            line.pop_back();
        std::size_t start = 0;
        while (start < line.size() && (line[start] == ' ' || line[start] == '\t'))
            ++start;
        line.erase(0, start);
        if (!line.empty() && line[0] != '#') {
            proxy = line;
            DebugLog::log("[themeshop] using configured HTTP proxy: %s", proxy.c_str());
        }
    });
    return proxy;
}

void applyProxyOption(CURL* easy) {
    if (!easy)
        return;
    const std::string& proxy = configuredProxyUrl();
    if (!proxy.empty())
        curl_easy_setopt(easy, CURLOPT_PROXY, proxy.c_str());
}
struct BoundedHttpBody {
    std::vector<std::uint8_t> bytes;
    bool overflow = false;
};

void configureRequest(curlpp::Easy& request,
                      const std::string& url,
                      BoundedHttpBody& response,
                      const std::list<std::string>& headers,
                      const themeshop::http::ProgressCallback& onProgress = {},
                      const themeshop::http::AbortCheck& shouldAbort = {}) {
    request.setOpt<curlpp::options::Url>(url);
    if (g_share)
        curl_easy_setopt(request.getHandle(), CURLOPT_SHARE, g_share);
    request.setOpt<curlpp::options::FollowLocation>(true);
    request.setOpt<curlpp::options::NoSignal>(true);
    request.setOpt<curlpp::options::ConnectTimeout>(12L);
    // Slow cross-region links: a 30 s total cap aborted multi-MB artwork.
    // Allow long transfers but abort any connection that stalls (<512 B/s for
    // 30 s) so a dead route still fails fast.
    request.setOpt<curlpp::options::Timeout>(300L);
    curl_easy_setopt(request.getHandle(), CURLOPT_LOW_SPEED_LIMIT, 512L);
    curl_easy_setopt(request.getHandle(), CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(request.getHandle(), CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(request.getHandle(), CURLOPT_TCP_NODELAY, 1L);
    applyProxyOption(request.getHandle());
    request.setOpt<curlpp::options::IpResolve>((long)CURL_IPRESOLVE_V4);
    request.setOpt<curlpp::options::UserAgent>(std::string("SwitchU/") + SWITCHU_VERSION);
    curl_easy_setopt(request.getHandle(), CURLOPT_MAXFILESIZE_LARGE,
                     static_cast<curl_off_t>(kMaxHttpBodyBytes));
    if (!headers.empty()) {
        request.setOpt<curlpp::options::HttpHeader>(headers);
    }
    request.setOpt<curlpp::options::WriteFunction>(
        [&response](char* ptr, size_t size, size_t nmemb) -> size_t {
            const size_t total = size * nmemb;
            if (response.overflow || total > kMaxHttpBodyBytes
                || response.bytes.size() > kMaxHttpBodyBytes - total) {
                response.overflow = true;
                return 0;
            }
            const auto* begin = reinterpret_cast<const std::uint8_t*>(ptr);
            response.bytes.insert(response.bytes.end(), begin, begin + total);
            return total;
        });
    if (onProgress || shouldAbort) {
        request.setOpt<curlpp::options::NoProgress>(false);
        request.setOpt<curlpp::options::ProgressFunction>(
            [onProgress, shouldAbort, &response](double downloadTotal, double downloaded, double, double) {
                if (isAbortRequested(shouldAbort) || response.overflow)
                    return 1; // Non-zero aborts the curl transfer immediately.
                if (downloadTotal > static_cast<double>(kMaxHttpBodyBytes))
                    return 1;
                if (onProgress) {
                    onProgress(downloaded > 0.0 ? static_cast<std::uint64_t>(downloaded) : 0,
                               downloadTotal > 0.0 ? static_cast<std::uint64_t>(downloadTotal) : 0);
                }
                return 0;
            });
    }
}

std::vector<std::uint8_t> performRequestBytes(const std::string& url,
                                              const std::list<std::string>& headers,
                                              const themeshop::http::ProgressCallback& onProgress,
                                              const themeshop::http::AbortCheck& shouldAbort) {
    if (isAbortRequested(shouldAbort))
        throw std::runtime_error("Cancelled");

    BoundedHttpBody response;
    curlpp::Easy request;
    configureRequest(request, url, response, headers, onProgress, shouldAbort);
    try {
        request.perform();
    } catch (const curlpp::LibcurlRuntimeError& ex) {
        if (isAbortRequested(shouldAbort))
            throw std::runtime_error("Cancelled");
        if (response.overflow)
            throw std::runtime_error("HTTPS response exceeded 64 MiB");
        const char* detail = ex.what();
        std::string msg = "HTTPS failed";
        if (detail && detail[0] != '\0') {
            msg += ": ";
            msg += detail;
        } else {
            msg += ": ";
            msg += curl_easy_strerror(ex.whatCode());
        }
        throw std::runtime_error(msg);
    } catch (const std::exception& ex) {
        if (isAbortRequested(shouldAbort))
            throw std::runtime_error("Cancelled");
        if (response.overflow)
            throw std::runtime_error("HTTPS response exceeded 64 MiB");
        const char* detail = ex.what();
        if (detail && detail[0] != '\0')
            throw std::runtime_error(detail);
        throw std::runtime_error("HTTPS request failed");
    } catch (...) {
        if (isAbortRequested(shouldAbort))
            throw std::runtime_error("Cancelled");
        throw std::runtime_error("HTTPS request failed");
    }

    if (isAbortRequested(shouldAbort))
        throw std::runtime_error("Cancelled");
    if (response.overflow)
        throw std::runtime_error("HTTPS response exceeded 64 MiB");

    long statusCode = curlpp::infos::ResponseCode::get(request);
    if (statusCode < 200 || statusCode >= 300) {
        std::string detail;
        const std::size_t n = std::min<std::size_t>(response.bytes.size(), 240);
        detail.assign(reinterpret_cast<const char*>(response.bytes.data()), n);
        std::replace(detail.begin(), detail.end(), '\n', ' ');
        std::replace(detail.begin(), detail.end(), '\r', ' ');
        throw std::runtime_error("HTTP error " + std::to_string(statusCode)
                                 + (detail.empty() ? std::string() : ": " + detail));
    }

    return std::move(response.bytes);
}

// ---------------------------------------------------------------------------
// Parallel ranged download for large files.
//
// Single TCP connections to overseas CDNs are often shaped/lossy on mainland
// China links. Once a file is large enough, fetch it as several independent
// Range requests at once (curl_multi, same thread — libnx sockets stay happy)
// and concatenate the pieces. Falls back to the normal single GET whenever the
// server does not advertise byte ranges or anything goes wrong.
// ---------------------------------------------------------------------------
constexpr std::uint64_t kParallelMinBytes = 96ull * 1024ull;
constexpr std::uint64_t kParallelChunkBytes = 256ull * 1024ull;
constexpr int kParallelMaxConnections = 6;

struct RangeProbe {
    bool ok = false;
    bool rangeOk = false;
    std::uint64_t size = 0;
};

std::string lowerCopy(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return value;
}

size_t collectHeaderCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    const size_t n = size * nmemb;
    if (userdata)
        static_cast<std::string*>(userdata)->append(ptr, n);
    return n;
}

RangeProbe probeRangeSupport(const std::string& url,
                             const std::list<std::string>& headers,
                             const themeshop::http::AbortCheck& shouldAbort) {
    RangeProbe out;
    CURL* easy = curl_easy_init();
    if (!easy)
        return out;

    const std::string userAgent = std::string("SwitchU/") + SWITCHU_VERSION;
    curl_slist* curlHeaders = nullptr;
    for (const auto& line : headers)
        curlHeaders = curl_slist_append(curlHeaders, line.c_str());

    std::string headerBuf;
    curl_easy_setopt(easy, CURLOPT_URL, url.c_str());
    curl_easy_setopt(easy, CURLOPT_NOBODY, 1L);
    curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 12L);
    curl_easy_setopt(easy, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(easy, CURLOPT_IPRESOLVE, (long)CURL_IPRESOLVE_V4);
    curl_easy_setopt(easy, CURLOPT_USERAGENT, userAgent.c_str());
    if (curlHeaders)
        curl_easy_setopt(easy, CURLOPT_HTTPHEADER, curlHeaders);
    curl_easy_setopt(easy, CURLOPT_HEADERFUNCTION, collectHeaderCb);
    curl_easy_setopt(easy, CURLOPT_HEADERDATA, &headerBuf);
    curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
    applyProxyOption(easy);

    const CURLcode rc = curl_easy_perform(easy);
    long status = 0;
    curl_easy_getinfo(easy, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(easy);
    if (curlHeaders)
        curl_slist_free_all(curlHeaders);
    if (isAbortRequested(shouldAbort))
        throw std::runtime_error("Cancelled");
    if (rc != CURLE_OK || status != 200)
        return out;

    // Keep only the final response header block (redirects add earlier ones).
    std::string finalBlock;
    std::size_t pos = 0;
    while (pos < headerBuf.size()) {
        std::size_t end = headerBuf.find("\r\n\r\n", pos);
        std::string block = end == std::string::npos
            ? headerBuf.substr(pos)
            : headerBuf.substr(pos, end - pos);
        if (block.rfind("HTTP/", 0) == 0)
            finalBlock = block;
        if (end == std::string::npos)
            break;
        pos = end + 4;
    }

    out.ok = true;
    std::size_t lineStart = 0;
    while (lineStart < finalBlock.size()) {
        std::size_t lineEnd = finalBlock.find("\r\n", lineStart);
        std::string line = finalBlock.substr(
            lineStart, lineEnd == std::string::npos ? std::string::npos
                                                    : lineEnd - lineStart);
        const std::string lower = lowerCopy(line);
        if (lower.rfind("content-length:", 0) == 0) {
            try {
                out.size = std::stoull(lower.substr(15));
            } catch (...) {
                out.size = 0;
            }
        } else if (lower.rfind("accept-ranges:", 0) == 0
                   && lower.find("bytes") != std::string::npos) {
            out.rangeOk = true;
        }
        if (lineEnd == std::string::npos)
            break;
        lineStart = lineEnd + 2;
    }
    if (out.size == 0)
        out.rangeOk = false;
    return out;
}

struct RangeChunk {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
    std::vector<std::uint8_t> data;
    CURL* easy = nullptr;
    CURLcode code = CURLE_OK;
    long status = 0;
    bool done = false;
    bool added = false;

    std::size_t expected() const {
        return static_cast<std::size_t>(end - start + 1);
    }
};

size_t rangeWriteCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    const size_t n = size * nmemb;
    auto* chunk = static_cast<RangeChunk*>(userdata);
    if (chunk->data.size() + n > chunk->expected() + 4096)
        return 0; // Server sent more than the requested range.
    chunk->data.insert(chunk->data.end(), ptr, ptr + n);
    return n;
}

// Returns true and fills `out` on success. Returns false when the ranged
// transfer should fall back to a plain single GET. Throws "Cancelled" on abort.
bool performRangedBytes(const std::string& url,
                        const std::list<std::string>& headers,
                        std::uint64_t totalSize,
                        const themeshop::http::ProgressCallback& onProgress,
                        const themeshop::http::AbortCheck& shouldAbort,
                        std::vector<std::uint8_t>& out) {
    if (totalSize == 0 || totalSize > 64ull * 1024ull * 1024ull)
        return false;
    int conns = static_cast<int>((totalSize + kParallelChunkBytes - 1)
                                 / kParallelChunkBytes);
    conns = std::clamp(conns, 2, kParallelMaxConnections);

    std::vector<RangeChunk> chunks(static_cast<std::size_t>(conns));
    const std::uint64_t baseChunk = totalSize / static_cast<std::uint64_t>(conns);
    const std::uint64_t remainder = totalSize % static_cast<std::uint64_t>(conns);
    std::uint64_t cursor = 0;
    for (int i = 0; i < conns; ++i) {
        const std::uint64_t len = baseChunk
            + (static_cast<std::uint64_t>(i) < remainder ? 1ull : 0ull);
        chunks[static_cast<std::size_t>(i)].start = cursor;
        chunks[static_cast<std::size_t>(i)].end = cursor + len - 1ull;
        cursor += len;
    }

    const std::string userAgent = std::string("SwitchU/") + SWITCHU_VERSION;
    curl_slist* curlHeaders = nullptr;
    for (const auto& line : headers)
        curlHeaders = curl_slist_append(curlHeaders, line.c_str());

    CURLM* multi = curl_multi_init();
    if (!multi) {
        if (curlHeaders)
            curl_slist_free_all(curlHeaders);
        return false;
    }

    bool setupOk = true;
    for (auto& chunk : chunks) {
        chunk.data.reserve(chunk.expected());
        chunk.easy = curl_easy_init();
        if (!chunk.easy) {
            setupOk = false;
            break;
        }
        const std::string range = std::to_string(chunk.start) + "-"
                                + std::to_string(chunk.end);
        curl_easy_setopt(chunk.easy, CURLOPT_URL, url.c_str());
        curl_easy_setopt(chunk.easy, CURLOPT_RANGE, range.c_str());
        curl_easy_setopt(chunk.easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(chunk.easy, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(chunk.easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(chunk.easy, CURLOPT_CONNECTTIMEOUT, 12L);
        curl_easy_setopt(chunk.easy, CURLOPT_LOW_SPEED_LIMIT, 512L);
        curl_easy_setopt(chunk.easy, CURLOPT_LOW_SPEED_TIME, 30L);
        curl_easy_setopt(chunk.easy, CURLOPT_IPRESOLVE, (long)CURL_IPRESOLVE_V4);
        curl_easy_setopt(chunk.easy, CURLOPT_USERAGENT, userAgent.c_str());
        if (curlHeaders)
            curl_easy_setopt(chunk.easy, CURLOPT_HTTPHEADER, curlHeaders);
        curl_easy_setopt(chunk.easy, CURLOPT_WRITEFUNCTION, rangeWriteCb);
        curl_easy_setopt(chunk.easy, CURLOPT_WRITEDATA, &chunk);
        curl_easy_setopt(chunk.easy, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(chunk.easy, CURLOPT_TCP_NODELAY, 1L);
        applyProxyOption(chunk.easy);
        if (curl_multi_add_handle(multi, chunk.easy) != CURLM_OK)
            setupOk = false;
        else
            chunk.added = true;
    }

    bool ok = setupOk;
    bool aborted = false;
    if (setupOk) {
        int running = 0;
        curl_multi_perform(multi, &running);
        auto lastProgress = std::chrono::steady_clock::now();
        std::uint64_t lastBytes = 0;
        while (running > 0) {
            if (isAbortRequested(shouldAbort)) {
                aborted = true;
                break;
            }
            int numfds = 0;
            curl_multi_wait(multi, nullptr, 0, 100, &numfds);
            curl_multi_perform(multi, &running);
            std::uint64_t downloaded = 0;
            for (const auto& chunk : chunks)
                downloaded += chunk.data.size();
            if (onProgress)
                onProgress(downloaded, totalSize);
            const auto now = std::chrono::steady_clock::now();
            if (downloaded != lastBytes) {
                lastBytes = downloaded;
                lastProgress = now;
            } else if (now - lastProgress > std::chrono::seconds(45)) {
                DebugLog::log("[themeshop] parallel download stalled (%llu/%llu)",
                              static_cast<unsigned long long>(downloaded),
                              static_cast<unsigned long long>(totalSize));
                ok = false;
                break;
            }
        }
        if (!aborted) {
            int msgsLeft = 0;
            while (CURLMsg* msg = curl_multi_info_read(multi, &msgsLeft)) {
                if (msg->msg != CURLMSG_DONE)
                    continue;
                for (auto& chunk : chunks) {
                    if (chunk.easy == msg->easy_handle) {
                        chunk.code = msg->data.result;
                        chunk.done = true;
                        curl_easy_getinfo(chunk.easy, CURLINFO_RESPONSE_CODE, &chunk.status);
                        break;
                    }
                }
            }
            for (const auto& chunk : chunks) {
                // 206 Partial Content is the only valid answer to a Range GET.
                if (!chunk.done || chunk.code != CURLE_OK || chunk.status != 206
                    || chunk.data.size() != chunk.expected()) {
                    ok = false;
                    break;
                }
            }
        }
    }

    for (auto& chunk : chunks) {
        if (chunk.easy) {
            if (chunk.added)
                curl_multi_remove_handle(multi, chunk.easy);
            curl_easy_cleanup(chunk.easy);
            chunk.easy = nullptr;
        }
    }
    curl_multi_cleanup(multi);
    if (curlHeaders)
        curl_slist_free_all(curlHeaders);

    if (aborted)
        throw std::runtime_error("Cancelled");
    if (!ok)
        return false;

    out.clear();
    out.reserve(static_cast<std::size_t>(totalSize));
    for (auto& chunk : chunks)
        out.insert(out.end(), chunk.data.begin(), chunk.data.end());
    if (out.size() != static_cast<std::size_t>(totalSize))
        return false;
    if (onProgress)
        onProgress(totalSize, totalSize);
    return true;
}

std::vector<std::uint8_t> performBytes(const std::string& url,
                                       const std::list<std::string>& headers,
                                       const themeshop::http::ProgressCallback& onProgress = {},
                                       const themeshop::http::AbortCheck& shouldAbort = {},
                                       bool allowParallel = false) {
    std::lock_guard<std::mutex> lk(g_themeHttpMutex);

    std::string lastError = "Theme Shop HTTP request failed";
    for (int attempt = 1; attempt <= kRequestAttemptCount; ++attempt) {
        if (isAbortRequested(shouldAbort))
            throw std::runtime_error("Cancelled");
        try {
            if (!initializeRuntimeLocked()) {
                throw std::runtime_error("Theme Shop HTTP runtime is unavailable");
            }

            ensureInternetConnectionReady(url);
            if (allowParallel) {
                const RangeProbe probe = probeRangeSupport(url, headers, shouldAbort);
                if (probe.ok && probe.rangeOk && probe.size >= kParallelMinBytes) {
                    std::vector<std::uint8_t> ranged;
                    if (performRangedBytes(url, headers, probe.size, onProgress,
                                           shouldAbort, ranged)) {
                        DebugLog::log("[themeshop] parallel download ok size=%llu connections<=%d",
                                      static_cast<unsigned long long>(probe.size),
                                      kParallelMaxConnections);
                        return ranged;
                    }
                    DebugLog::log("[themeshop] parallel download unavailable, using single GET: %s",
                                  url.c_str());
                }
            }
            auto bytes = performRequestBytes(url, headers, onProgress, shouldAbort);
            if (attempt > 1) {
                DebugLog::log("[themeshop] request recovered on retry %d: %s", attempt, url.c_str());
            }
            return bytes;
        } catch (const std::exception& ex) {
            lastError = ex.what() ? ex.what() : "";
            if (lastError.empty())
                lastError = "HTTPS request failed";
            if (lastError == "Cancelled" || isAbortRequested(shouldAbort))
                throw std::runtime_error("Cancelled");
            DebugLog::log("[themeshop] request failed (%d/%d): %s -> %s",
                          attempt,
                          kRequestAttemptCount,
                          url.c_str(),
                          lastError.c_str());
        } catch (...) {
            if (isAbortRequested(shouldAbort))
                throw std::runtime_error("Cancelled");
            lastError = "Unknown HTTP error";
            DebugLog::log("[themeshop] request failed (%d/%d): %s -> unknown error",
                          attempt,
                          kRequestAttemptCount,
                          url.c_str());
        }

        if (attempt < kRequestAttemptCount) {
            shutdownRuntimeLocked();
        }
    }

    throw std::runtime_error(lastError);
}

std::string extractHttpDateHeader(const std::string& headerBlock) {
    // curl header callback delivers one header line at a time or a buffer; we
    // accumulate full blocks and scan case-insensitively for "Date:".
    std::string lower = headerBlock;
    std::transform(lower.begin(), lower.end(), lower.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    constexpr const char* kKey = "date:";
    const auto pos = lower.find(kKey);
    if (pos == std::string::npos)
        return {};
    std::size_t start = pos + 5;
    while (start < headerBlock.size()
           && (headerBlock[start] == ' ' || headerBlock[start] == '\t'))
        ++start;
    std::size_t end = start;
    while (end < headerBlock.size()
           && headerBlock[end] != '\r' && headerBlock[end] != '\n')
        ++end;
    while (end > start && (headerBlock[end - 1] == ' ' || headerBlock[end - 1] == '\t'))
        --end;
    return headerBlock.substr(start, end - start);
}

std::uint64_t performUtcUnixTimeRequest(const std::string& url,
                                        const themeshop::http::AbortCheck& shouldAbort) {
    if (isAbortRequested(shouldAbort))
        throw std::runtime_error("Cancelled");

    std::string headerAccum;
    std::ostringstream body;
    curlpp::Easy request;
    request.setOpt<curlpp::options::Url>(url);
    request.setOpt<curlpp::options::NoBody>(true); // HEAD
    request.setOpt<curlpp::options::FollowLocation>(true);
    request.setOpt<curlpp::options::NoSignal>(true);
    request.setOpt<curlpp::options::ConnectTimeout>(12L);
    request.setOpt<curlpp::options::Timeout>(20L);
    request.setOpt<curlpp::options::IpResolve>((long)CURL_IPRESOLVE_V4);
    request.setOpt<curlpp::options::UserAgent>(std::string("SwitchU/") + SWITCHU_VERSION);
    // Clock may be years off; cert validity checks then fail. This endpoint is
    // only used to read the Date header for bootstrapping the console clock.
    request.setOpt<curlpp::options::SslVerifyPeer>(false);
    request.setOpt<curlpp::options::SslVerifyHost>(0L);
    request.setOpt<curlpp::options::WriteStream>(&body);
    request.setOpt<curlpp::options::HeaderFunction>(
        [&headerAccum, &shouldAbort](char* ptr, size_t size, size_t nmemb) -> size_t {
            if (isAbortRequested(shouldAbort))
                return 0; // abort
            const size_t total = size * nmemb;
            headerAccum.append(ptr, total);
            return total;
        });

    try {
        request.perform();
    } catch (...) {
        if (isAbortRequested(shouldAbort))
            throw std::runtime_error("Cancelled");
        throw;
    }
    if (isAbortRequested(shouldAbort))
        throw std::runtime_error("Cancelled");

    const std::string dateValue = extractHttpDateHeader(headerAccum);
    if (dateValue.empty())
        throw std::runtime_error(trFormat("themeshop.clock.no_date_header",
                                          "No Date header from {url}",
                                          "{url}", url));

    const time_t parsed = curl_getdate(dateValue.c_str(), nullptr);
    if (parsed < 0)
        throw std::runtime_error(trFormat("themeshop.clock.bad_date_header",
                                          "Could not parse Date header: {value}",
                                          "{value}", dateValue));

    // Sanity: reject absurd results (before 2020 / after ~2100).
    constexpr time_t kMin = 1577836800;  // 2020-01-01 UTC
    constexpr time_t kMax = 4102444800;  // 2100-01-01 UTC
    if (parsed < kMin || parsed > kMax)
        throw std::runtime_error(trFormat("themeshop.clock.date_out_of_range",
                                          "Date header out of range: {value}",
                                          "{value}", dateValue));

    DebugLog::log("[themeshop] clock sync Date '%s' -> %lld from %s",
                  dateValue.c_str(),
                  static_cast<long long>(parsed),
                  url.c_str());
    return static_cast<std::uint64_t>(parsed);
}

std::uint64_t performUtcUnixTime(const themeshop::http::AbortCheck& shouldAbort) {
    static const char* kUrls[] = {
        "https://www.cloudflare.com/",
        "https://www.google.com/",
        "https://1.1.1.1/",
    };

    std::lock_guard<std::mutex> lk(g_themeHttpMutex);
    // Clock-sync errors are only shown to the user in a Settings toast; they are
    // never matched by offline/retry detection, so they can be localized here.
    std::string lastError = nxui::I18n::instance().tr(
        "themeshop.clock.request_failed", "Clock sync request failed");

    for (const char* url : kUrls) {
        for (int attempt = 1; attempt <= kRequestAttemptCount; ++attempt) {
            if (isAbortRequested(shouldAbort))
                throw std::runtime_error("Cancelled");
            try {
                if (!initializeRuntimeLocked())
                    throw std::runtime_error("Theme Shop HTTP runtime is unavailable");
                ensureInternetConnectionReady(url);
                return performUtcUnixTimeRequest(url, shouldAbort);
            } catch (const std::exception& ex) {
                lastError = ex.what();
                if (lastError == "Cancelled" || isAbortRequested(shouldAbort))
                    throw std::runtime_error("Cancelled");
                DebugLog::log("[themeshop] clock sync failed (%d/%d): %s -> %s",
                              attempt, kRequestAttemptCount, url, ex.what());
            } catch (...) {
                if (isAbortRequested(shouldAbort))
                    throw std::runtime_error("Cancelled");
                lastError = nxui::I18n::instance().tr(
                    "themeshop.clock.unknown_error", "Unknown clock sync error");
                DebugLog::log("[themeshop] clock sync failed (%d/%d): %s -> unknown error",
                              attempt, kRequestAttemptCount, url);
            }
            if (attempt < kRequestAttemptCount)
                shutdownRuntimeLocked();
        }
    }

    throw std::runtime_error(lastError);
}

struct BatchTransfer {
    CURL* easy = nullptr;
    std::string body;
    std::size_t uniqueIndex = 0;
};

size_t batchWriteCb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    const size_t n = size * nmemb;
    if (userdata)
        static_cast<std::string*>(userdata)->append(ptr, n);
    return n;
}

} // namespace

namespace themeshop::http {

bool initialize() {
    std::lock_guard<std::mutex> lk(g_themeHttpMutex);
    return initializeRuntimeLocked();
}

void shutdown() {
    std::lock_guard<std::mutex> lk(g_themeHttpMutex);
    shutdownRuntimeLocked();
}

bool isInitialized() {
    std::lock_guard<std::mutex> lk(g_themeHttpMutex);
    return runtimeInitializedLocked();
}

bool isInternetReadyForHttp() {
    // Called from the UI thread on boot. Never wait behind a long download
    // holding the HTTP mutex: if the lock is busy the runtime is already
    // initialized, so just query NIFM directly (thread-safe IPC).
    {
        std::unique_lock<std::mutex> lk(g_themeHttpMutex, std::try_to_lock);
        if (lk.owns_lock()) {
            if (!initializeRuntimeLocked())
                return false;
        }
    }

    NifmInternetConnectionStatus status = NifmInternetConnectionStatus_ConnectingUnknown1;
    u32 strength = 0;
    const Result rc = nifmGetInternetConnectionStatus(nullptr, &strength, &status);
    if (R_FAILED(rc)) {
        DebugLog::log("[themeshop] isInternetReady nifm status rc=%s",
                      resultToString(rc).c_str());
        return false;
    }
    return status == NifmInternetConnectionStatus_Connected;
}

std::vector<std::uint8_t> getBytes(const std::string& url,
                                   const std::list<std::string>& headers,
                                   const ProgressCallback& onProgress,
                                   const AbortCheck& shouldAbort,
                                   bool allowParallel) {
    return performBytes(url, headers, onProgress, shouldAbort, allowParallel);
}

std::vector<BatchItem> getBytesBatch(const std::vector<std::string>& urls,
                                     const AbortCheck& shouldAbort,
                                     int maxParallel) {
    std::vector<BatchItem> results(urls.size());
    if (urls.empty())
        return results;

    // Deduplicate identical URLs (common with shared thumbnails) while keeping
    // an index map back to the caller's order.
    std::vector<std::string> uniqueUrls;
    std::vector<int> uniqueForInput(urls.size(), -1);
    for (std::size_t i = 0; i < urls.size(); ++i) {
        int existing = -1;
        for (std::size_t u = 0; u < uniqueUrls.size(); ++u) {
            if (uniqueUrls[u] == urls[i]) {
                existing = static_cast<int>(u);
                break;
            }
        }
        if (existing < 0) {
            existing = static_cast<int>(uniqueUrls.size());
            uniqueUrls.push_back(urls[i]);
        }
        uniqueForInput[i] = existing;
    }

    std::lock_guard<std::mutex> lk(g_themeHttpMutex);
    if (!initializeRuntimeLocked()) {
        DebugLog::log("[themeshop] batch download skipped: HTTP runtime unavailable");
        return results;
    }
    try {
        ensureInternetConnectionReady(uniqueUrls.front());
    } catch (...) {
        DebugLog::log("[themeshop] batch download skipped: internet not ready");
        return results;
    }

    maxParallel = std::clamp(maxParallel, 1, 8);
    CURLM* multi = curl_multi_init();
    if (!multi)
        return results;
    const std::string userAgent = std::string("SwitchU/") + SWITCHU_VERSION;
    std::vector<BatchItem> uniqueResults(uniqueUrls.size());
    // std::list keeps element addresses stable so WRITEDATA pointers stay valid
    // while other transfers finish and are erased.
    std::list<BatchTransfer> active;
    std::size_t nextUrl = 0;

    auto startOne = [&](std::size_t uidx) {
        // Build in place so the WRITEDATA pointer stays valid for the whole
        // transfer (moving the string would dangle it).
        active.emplace_back();
        BatchTransfer& transfer = active.back();
        transfer.uniqueIndex = uidx;
        transfer.easy = curl_easy_init();
        if (!transfer.easy) {
            active.pop_back();
            return false;
        }
        transfer.body.reserve(64 * 1024);
        CURL* easy = transfer.easy;
        curl_easy_setopt(easy, CURLOPT_URL, uniqueUrls[uidx].c_str());
        curl_easy_setopt(easy, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(easy, CURLOPT_MAXREDIRS, 5L);
        curl_easy_setopt(easy, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(easy, CURLOPT_CONNECTTIMEOUT, 12L);
        curl_easy_setopt(easy, CURLOPT_TIMEOUT, 120L);
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_LIMIT, 512L);
        curl_easy_setopt(easy, CURLOPT_LOW_SPEED_TIME, 25L);
        curl_easy_setopt(easy, CURLOPT_IPRESOLVE, (long)CURL_IPRESOLVE_V4);
        curl_easy_setopt(easy, CURLOPT_USERAGENT, userAgent.c_str());
        curl_easy_setopt(easy, CURLOPT_WRITEFUNCTION, batchWriteCb);
        curl_easy_setopt(easy, CURLOPT_WRITEDATA, &transfer.body);
        curl_easy_setopt(easy, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(easy, CURLOPT_TCP_NODELAY, 1L);
        applyProxyOption(easy);
        if (curl_multi_add_handle(multi, easy) != CURLM_OK) {
            curl_easy_cleanup(easy);
            active.pop_back();
            return false;
        }
        return true;
    };

    while (nextUrl < uniqueUrls.size()
           && static_cast<int>(active.size()) < maxParallel) {
        if (!startOne(nextUrl))
            uniqueResults[nextUrl].ok = false;
        ++nextUrl;
    }

    while (!active.empty()) {
        if (isAbortRequested(shouldAbort))
            break;
        curl_multi_perform(multi, nullptr);
        int msgsLeft = 0;
        while (CURLMsg* msg = curl_multi_info_read(multi, &msgsLeft)) {
            if (msg->msg != CURLMSG_DONE)
                continue;
            CURL* handle = msg->easy_handle;
            for (auto it = active.begin(); it != active.end(); ++it) {
                if (it->easy != handle)
                    continue;
                long status = 0;
                curl_easy_getinfo(handle, CURLINFO_RESPONSE_CODE, &status);
                BatchItem& item = uniqueResults[it->uniqueIndex];
                if (msg->data.result == CURLE_OK && status >= 200 && status < 300) {
                    item.ok = true;
                    item.bytes.assign(it->body.begin(), it->body.end());
                    std::string().swap(it->body); // release raw body early
                } else {
                    DebugLog::log("[themeshop] batch item failed rc=%d http=%ld index=%zu",
                                  static_cast<int>(msg->data.result), status,
                                  it->uniqueIndex);
                }
                curl_multi_remove_handle(multi, handle);
                curl_easy_cleanup(handle);
                active.erase(it);
                break;
            }
            while (nextUrl < uniqueUrls.size()
                   && static_cast<int>(active.size()) < maxParallel) {
                if (!startOne(nextUrl))
                    uniqueResults[nextUrl].ok = false;
                ++nextUrl;
            }
        }
        if (!active.empty()) {
            int numfds = 0;
            curl_multi_wait(multi, nullptr, 0, 100, &numfds);
        }
    }

    for (auto& transfer : active) {
        if (transfer.easy) {
            curl_multi_remove_handle(multi, transfer.easy);
            curl_easy_cleanup(transfer.easy);
        }
    }
    active.clear();
    curl_multi_cleanup(multi);

    std::vector<bool> uniqueMoved(uniqueUrls.size(), false);
    for (std::size_t i = 0; i < urls.size(); ++i) {
        const int u = uniqueForInput[i];
        if (u < 0)
            continue;
        const std::size_t ui = static_cast<std::size_t>(u);
        if (!uniqueMoved[ui]) {
            results[i] = std::move(uniqueResults[ui]);
            uniqueMoved[ui] = true;
        } else {
            results[i] = uniqueResults[ui];
        }
    }
    return results;
}

std::string getText(const std::string& url,
                    const std::list<std::string>& headers,
                    const AbortCheck& shouldAbort) {
    auto bytes = performBytes(url, headers, {}, shouldAbort);
    return std::string(bytes.begin(), bytes.end());
}

std::uint64_t fetchUtcUnixTime(const AbortCheck& shouldAbort) {
    return performUtcUnixTime(shouldAbort);
}

} // namespace themeshop::http
