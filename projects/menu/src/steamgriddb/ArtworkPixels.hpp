#pragma once
#include "core/ChunkedIo.hpp"
#include <cstdint>
#include <vector>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

namespace switchu::artcache {
// Version 1 is the existing RGBA payload. Version 2 omits a constant opaque
// alpha plane. Keep the old bytes for *any* transparency, including logos.
inline bool opaque(const std::vector<std::uint8_t>& pixels) {
    for (std::size_t i = 3; i < pixels.size(); i += 4)
        if (pixels[i] != 255) return false;
    return !pixels.empty() && pixels.size() % 4 == 0;
}
inline bool write(std::ostream& out, const std::vector<std::uint8_t>& pixels, bool rgb) {
    if (!rgb) return io::writeChunked(out, pixels.data(), pixels.size());
    constexpr std::size_t chunk = 32768;
    const auto count = pixels.size() / 4;
    std::vector<std::uint8_t> buf(3 * std::min(chunk, count));
    for (std::size_t pos = 0; pos < count; pos += chunk) {
        const auto n = std::min(count - pos, chunk);
        const auto* src = pixels.data() + 4 * pos;
        std::size_t i = 0;
#ifdef __ARM_NEON
        for (; i + 16 <= n; i += 16) {
            const auto p = vld4q_u8(src + 4*i);
            uint8x16x3_t packed{{p.val[0], p.val[1], p.val[2]}};
            vst3q_u8(buf.data() + 3*i, packed);
        }
#endif
        for (; i < n; ++i) std::copy_n(src + 4*i, 3, buf.data() + 3*i);
        if (!io::writeChunked(out, buf.data(), n * 3)) return false;
    }
    return true;
}
inline bool read(std::istream& in, std::vector<std::uint8_t>& pixels,
                 std::uint32_t version, std::uint64_t bytes, std::size_t count) {
    if (!count || count > 3840u * 2160u || (version != 1 && version != 2)
        || bytes != count * (version == 2 ? 3u : 4u)) return false;
    pixels.resize(count * 4);
    // Expand backwards in place. Each block is fully loaded before writing.
    auto* p = pixels.data();
    if (!io::readChunked(in, p, bytes)) { pixels.clear(); return false; }
    if (version == 1) return true;
#ifdef __ARM_NEON
    while (count >= 16) {
        count -= 16;
        const auto v = vld3q_u8(p + 3 * count);
        uint8x16x4_t rgba{{v.val[0], v.val[1], v.val[2], vdupq_n_u8(255)}};
        vst4q_u8(p + 4 * count, rgba);
    }
#endif
    while (count) {
        --count;
        const auto i = 3 * count, j = 4 * count;
        p[j+3] = 255; p[j+2] = p[i+2]; p[j+1] = p[i+1]; p[j] = p[i];
    }
    return true;
}
} // namespace switchu::artcache
