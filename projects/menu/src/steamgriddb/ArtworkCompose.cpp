#include "steamgriddb/ArtworkCompose.hpp"

#include "steamgriddb/ArtworkSlots.hpp"

#include <nxui/third_party/stb/stb_image.h>
#include <nxui/third_party/stb/stb_image_write.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <fstream>
#include <vector>

namespace steamgriddb::compose {
namespace {

bool decodeFile(const std::string& path, std::vector<std::uint8_t>& rgba, int& w, int& h) {
    rgba.clear();
    w = h = 0;
    if (path.empty()) return false;
    std::ifstream in(path, std::ios::binary | std::ios::ate);
    if (!in) return false;
    const std::streamoff sz = in.tellg();
    if (sz <= 0 || sz > (64ll << 20)) return false;
    in.seekg(0);
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(sz));
    in.read(reinterpret_cast<char*>(bytes.data()), sz);
    if (!in) return false;
    int ch = 0;
    unsigned char* px = stbi_load_from_memory(bytes.data(), static_cast<int>(bytes.size()),
                                              &w, &h, &ch, 4);
    if (!px || w <= 0 || h <= 0) {
        if (px) stbi_image_free(px);
        return false;
    }
    rgba.assign(px, px + static_cast<std::size_t>(w) * h * 4u);
    stbi_image_free(px);
    return true;
}

void sampleBilinear(const std::vector<std::uint8_t>& src, int sw, int sh,
                    float fx, float fy, float out[4]) {
    out[0] = out[1] = out[2] = out[3] = 0.f;
    if (fx < -0.5f || fy < -0.5f || fx > sw - 0.5f || fy > sh - 0.5f) return;
    const int x0 = static_cast<int>(std::floor(fx));
    const int y0 = static_cast<int>(std::floor(fy));
    const float tx = fx - x0;
    const float ty = fy - y0;
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            const int px = std::clamp(x0 + dx, 0, sw - 1);
            const int py = std::clamp(y0 + dy, 0, sh - 1);
            const float wgt = (dx ? tx : 1.f - tx) * (dy ? ty : 1.f - ty);
            const std::uint8_t* p = &src[(static_cast<std::size_t>(py) * sw + px) * 4u];
            for (int c = 0; c < 4; ++c) out[c] += p[c] * wgt;
        }
    }
}

} // namespace

bool bakeToPng(const Params& p, const std::string& outPath) {
    std::vector<std::uint8_t> base;
    int bw = 0, bh = 0;
    if (!decodeFile(p.basePath, base, bw, bh)) return false;

    const float aspect = std::clamp(slots::gameTileFaceAspect(
        std::max(1, p.cols), std::max(1, p.rows)), 0.1f, 6.f);
    int outW = 0, outH = 0;
    if (aspect >= 1.f) {
        outW = 1024;
        outH = std::max(64, static_cast<int>(std::lround(1024.0 / aspect)));
    } else {
        outH = 1024;
        outW = std::max(64, static_cast<int>(std::lround(1024.0 * aspect)));
    }
    std::vector<std::uint8_t> out(static_cast<std::size_t>(outW) * outH * 4u, 0);

    const auto& pres = p.presentation;
    const float focusX = std::clamp(pres.focusX, 0.f, 1.f);
    const float focusY = std::clamp(pres.focusY, 0.f, 1.f);
    const float zoom = std::clamp(pres.activeZoom(), 1.f, 2.5f);
    const float sx = static_cast<float>(outW) / static_cast<float>(bw);
    const float sy = static_cast<float>(outH) / static_cast<float>(bh);
    const float scale = (pres.fill ? std::max(sx, sy) : std::min(sx, sy)) * zoom;
    const float dw = bw * scale;
    const float dh = bh * scale;
    const float ox = (outW - dw) * focusX;
    const float oy = (outH - dh) * focusY;

    for (int y = 0; y < outH; ++y) {
        for (int x = 0; x < outW; ++x) {
            const float fx = (x + 0.5f - ox) / scale - 0.5f;
            const float fy = (y + 0.5f - oy) / scale - 0.5f;
            float c[4];
            sampleBilinear(base, bw, bh, fx, fy, c);
            std::uint8_t* d = &out[(static_cast<std::size_t>(y) * outW + x) * 4u];
            for (int i = 0; i < 4; ++i)
                d[i] = static_cast<std::uint8_t>(std::clamp(std::lround(c[i]), 0l, 255l));
        }
    }

    if (p.logoEnabled && !p.logoPath.empty()) {
        std::vector<std::uint8_t> logo;
        int lw = 0, lh = 0;
        if (decodeFile(p.logoPath, logo, lw, lh)) {
            const float dstH = outH * std::clamp(p.logoScale, 0.05f, 1.f);
            const float dstW = dstH * (static_cast<float>(lw) / std::max(1, lh));
            const float cx = outW * std::clamp(p.logoFocusX, 0.f, 1.f);
            const float cy = outH * std::clamp(p.logoFocusY, 0.f, 1.f);
            const float lx0 = cx - dstW * 0.5f;
            const float ly0 = cy - dstH * 0.5f;
            const int x0 = std::max(0, static_cast<int>(std::floor(lx0)));
            const int y0 = std::max(0, static_cast<int>(std::floor(ly0)));
            const int x1 = std::min(outW, static_cast<int>(std::ceil(lx0 + dstW)));
            const int y1 = std::min(outH, static_cast<int>(std::ceil(ly0 + dstH)));
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    const float fx = (x + 0.5f - lx0) / dstW * lw - 0.5f;
                    const float fy = (y + 0.5f - ly0) / dstH * lh - 0.5f;
                    float c[4];
                    sampleBilinear(logo, lw, lh, fx, fy, c);
                    const float sa = std::clamp(c[3] / 255.f, 0.f, 1.f);
                    if (sa <= 0.f) continue;
                    std::uint8_t* d = &out[(static_cast<std::size_t>(y) * outW + x) * 4u];
                    const float da = d[3] / 255.f;
                    const float oa = sa + da * (1.f - sa);
                    for (int i = 0; i < 3; ++i) {
                        const float v = oa > 0.0001f
                            ? (c[i] * sa + d[i] * da * (1.f - sa)) / oa
                            : 0.f;
                        d[i] = static_cast<std::uint8_t>(std::clamp(std::lround(v), 0l, 255l));
                    }
                    d[3] = static_cast<std::uint8_t>(std::clamp(std::lround(oa * 255.f), 0l, 255l));
                }
            }
        }
    }

    return stbi_write_png(outPath.c_str(), outW, outH, 4, out.data(), outW * 4) != 0;
}

} // namespace steamgriddb::compose
