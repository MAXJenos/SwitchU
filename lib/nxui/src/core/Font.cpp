#include <nxui/core/Font.hpp>
#include <nxui/core/Renderer.hpp>
#include <nxui/core/GpuDevice.hpp>
#include <SDL2/SDL.h>
#include <algorithm>
#include <cstdio>
#include <cstring>

namespace nxui {

namespace {

bool nextUtf8(const char*& p, const char* end, std::uint32_t& cp) {
    if (p >= end)
        return false;
    const unsigned char c0 = static_cast<unsigned char>(*p++);
    if (c0 < 0x80) {
        cp = c0;
        return true;
    }
    if ((c0 & 0xE0) == 0xC0 && p < end) {
        const unsigned char c1 = static_cast<unsigned char>(*p++);
        cp = (std::uint32_t(c0 & 0x1F) << 6) | std::uint32_t(c1 & 0x3F);
        return true;
    }
    if ((c0 & 0xF0) == 0xE0 && p + 1 < end) {
        const unsigned char c1 = static_cast<unsigned char>(*p++);
        const unsigned char c2 = static_cast<unsigned char>(*p++);
        cp = (std::uint32_t(c0 & 0x0F) << 12) | (std::uint32_t(c1 & 0x3F) << 6)
            | std::uint32_t(c2 & 0x3F);
        return true;
    }
    if ((c0 & 0xF8) == 0xF0 && p + 2 < end) {
        const unsigned char c1 = static_cast<unsigned char>(*p++);
        const unsigned char c2 = static_cast<unsigned char>(*p++);
        const unsigned char c3 = static_cast<unsigned char>(*p++);
        cp = (std::uint32_t(c0 & 0x07) << 18) | (std::uint32_t(c1 & 0x3F) << 12)
            | (std::uint32_t(c2 & 0x3F) << 6) | std::uint32_t(c3 & 0x3F);
        return true;
    }
    cp = 0xFFFD;
    return true;
}

TTF_Font* openMemoryFace(const void* data, std::size_t size, int ptSize) {
    if (!data || size == 0 || ptSize <= 0)
        return nullptr;
    SDL_RWops* rw = SDL_RWFromConstMem(data, static_cast<int>(size));
    if (!rw)
        return nullptr;
    // freesrc=1 frees the RWops wrapper only; const sharedmem stays mapped.
    TTF_Font* font = TTF_OpenFontRW(rw, 1, ptSize);
    if (!font)
        std::fprintf(stderr, "[Font] TTF_OpenFontRW failed: %s\n", TTF_GetError());
    return font;
}

} // namespace

Font::~Font() {
    clearFallbacks();
    closePrimary();
}

void Font::closePrimary() {
    if (m_font) {
        TTF_CloseFont(m_font);
        m_font = nullptr;
    }
}

void Font::clearFallbacks() {
    for (TTF_Font* face : m_fallbacks)
        TTF_CloseFont(face);
    m_fallbacks.clear();
}

bool Font::load(GpuDevice& gpu, Renderer& ren,
                const std::string& path, int ptSize)
{
    TTF_Font* newFont = TTF_OpenFont(path.c_str(), ptSize);
    if (!newFont) {
        std::fprintf(stderr, "[Font] TTF_OpenFont failed: %s\n", TTF_GetError());
        return false;
    }

    clearFallbacks();
    closePrimary();
    m_font = newFont;
    m_gpu = &gpu;
    m_ren = &ren;
    m_ptSize = ptSize;
    ++m_revision;
    clearCache();
    return true;
}

bool Font::loadFromMemory(GpuDevice& gpu, Renderer& ren,
                          const void* data, std::size_t size, int ptSize)
{
    TTF_Font* newFont = openMemoryFace(data, size, ptSize);
    if (!newFont)
        return false;

    clearFallbacks();
    closePrimary();
    m_font = newFont;
    m_gpu = &gpu;
    m_ren = &ren;
    m_ptSize = ptSize;
    ++m_revision;
    clearCache();
    return true;
}

bool Font::addFallbackFromMemory(const void* data, std::size_t size) {
    if (!m_font || m_ptSize <= 0)
        return false;
    TTF_Font* face = openMemoryFace(data, size, m_ptSize);
    if (!face)
        return false;
    m_fallbacks.push_back(face);
    ++m_revision;
    clearCache();
    return true;
}

TTF_Font* Font::fontForCodepoint(std::uint32_t cp) const {
    if (m_font && TTF_GlyphIsProvided32(m_font, cp))
        return m_font;
    for (TTF_Font* face : m_fallbacks) {
        if (face && TTF_GlyphIsProvided32(face, cp))
            return face;
    }
    return m_font;
}

TTF_Font* Font::singleFaceForText(const std::string& text) const {
    if (!m_font)
        return nullptr;
    auto covers = [&](TTF_Font* face) {
        if (!face)
            return false;
        const char* p = text.data();
        const char* end = p + text.size();
        std::uint32_t cp = 0;
        while (nextUtf8(p, end, cp)) {
            if (cp == 0)
                continue;
            if (!TTF_GlyphIsProvided32(face, cp))
                return false;
        }
        return true;
    };
    if (covers(m_font))
        return m_font;
    for (TTF_Font* face : m_fallbacks) {
        if (covers(face))
            return face;
    }
    return nullptr;
}

bool Font::primaryCovers(const std::string& text) const {
    if (!m_font)
        return false;
    if (m_fallbacks.empty())
        return true;
    const char* p = text.data();
    const char* end = p + text.size();
    std::uint32_t cp = 0;
    while (nextUtf8(p, end, cp)) {
        if (cp == 0)
            continue;
        if (!TTF_GlyphIsProvided32(m_font, cp))
            return false;
    }
    return true;
}

SDL_Surface* Font::renderTextSurface(const std::string& text) const {
    if (!m_font || text.empty())
        return nullptr;

    SDL_Color white = {255, 255, 255, 255};
    if (TTF_Font* face = singleFaceForText(text))
        return TTF_RenderUTF8_Blended(face, text.c_str(), white);

    // Mixed-script path: render each glyph with the first face that provides it.
    // SDL_ttf's glyph render returns a full line-height surface with the glyph
    // already offset by (faceAscent - glyphTop) inside it, so align surfaces by
    // their baseline (not by glyph ink bounds) — otherwise letters from
    // different faces sit at different heights.
    struct GlyphBlit {
        SDL_Surface* surface = nullptr;
        int advance = 0;
        int minx = 0;
        int maxy = 0;
        int baselineInSurface = 0;
    };
    std::vector<GlyphBlit> glyphs;
    glyphs.reserve(text.size());

    int totalAdvance = 0;
    int maxBaseline = 0;
    const char* p = text.data();
    const char* end = p + text.size();
    std::uint32_t cp = 0;
    while (nextUtf8(p, end, cp)) {
        if (cp == 0)
            continue;
        TTF_Font* face = fontForCodepoint(cp);
        if (!face)
            face = m_font;
        int minx = 0, maxx = 0, miny = 0, maxy = 0, advance = 0;
        if (TTF_GlyphMetrics32(face, cp, &minx, &maxx, &miny, &maxy, &advance) != 0)
            advance = TTF_FontHeight(face) / 2;
        SDL_Surface* g = TTF_RenderGlyph32_Blended(face, cp, white);
        GlyphBlit blit{};
        blit.surface = g;
        blit.advance = advance > 0 ? advance : (g ? g->w : 0);
        blit.minx = minx;
        blit.maxy = maxy;
        blit.baselineInSurface = std::max(TTF_FontAscent(face), maxy);
        glyphs.push_back(blit);
        totalAdvance += blit.advance;
        maxBaseline = std::max(maxBaseline, blit.baselineInSurface);
    }

    if (glyphs.empty())
        return nullptr;

    int minX = 0;
    int maxX = totalAdvance;
    int maxBottom = maxBaseline;
    int penX = 0;
    for (const auto& g : glyphs) {
        const int surfX = penX - std::max(0, -g.minx);
        minX = std::min(minX, surfX);
        if (g.surface) {
            maxX = std::max(maxX, surfX + g.surface->w);
            maxBottom = std::max(maxBottom,
                                 maxBaseline - g.baselineInSurface + g.surface->h);
        }
        penX += g.advance;
    }

    const int width = std::max(1, maxX - minX);
    const int height = std::max(1, maxBottom);
    SDL_Surface* out = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32,
                                                      SDL_PIXELFORMAT_ABGR8888);
    if (!out) {
        for (auto& g : glyphs)
            if (g.surface) SDL_FreeSurface(g.surface);
        return nullptr;
    }
    SDL_SetSurfaceBlendMode(out, SDL_BLENDMODE_BLEND);

    penX = 0;
    for (auto& g : glyphs) {
        if (g.surface) {
            SDL_Rect dst{
                penX - std::max(0, -g.minx) - minX,
                maxBaseline - g.baselineInSurface,
                g.surface->w,
                g.surface->h};
            SDL_BlitSurface(g.surface, nullptr, out, &dst);
            SDL_FreeSurface(g.surface);
            g.surface = nullptr;
        }
        penX += g.advance;
    }
    return out;
}

Vec2 Font::measure(const std::string& text) const {
    if (!m_font || text.empty()) return {0, 0};
    const auto cached = m_lruMap.find(text);
    if (cached != m_lruMap.end())
        return {static_cast<float>(cached->second->w),
                static_cast<float>(cached->second->h)};
    const auto measureCached = m_measureCache.find(text);
    if (measureCached != m_measureCache.end())
        return measureCached->second;

    auto remember = [&](Vec2 size) {
        if (m_measureCache.size() >= 4096)
            m_measureCache.clear();
        m_measureCache.emplace(text, size);
        return size;
    };

    if (TTF_Font* face = singleFaceForText(text)) {
        int w = 0, h = 0;
        TTF_SizeUTF8(face, text.c_str(), &w, &h);
        return remember({(float)w, (float)h});
    }

    // Mixed-script measurement: compute the same bounds renderTextSurface()
    // produces using glyph metrics only. Rasterizing the string here made
    // every mixed CN/EN label measure a GPU-less full glyph render per call,
    // which saturated the CPU whenever a settings page recomputed its layout.
    struct MetricGlyph {
        int advance = 0;
        int minx = 0;
        int maxx = 0;
        int maxy = 0;
        int miny = 0;
        int ascent = 0;
        int fontHeight = 0;
    };
    std::vector<MetricGlyph> glyphs;
    glyphs.reserve(text.size());
    const char* p = text.data();
    const char* end = p + text.size();
    std::uint32_t cp = 0;
    int maxBaseline = 0;
    while (nextUtf8(p, end, cp)) {
        if (cp == 0)
            continue;
        TTF_Font* face = fontForCodepoint(cp);
        if (!face)
            face = m_font;
        MetricGlyph g;
        int maxx = 0;
        if (TTF_GlyphMetrics32(face, cp, &g.minx, &g.maxx, &g.miny, &g.maxy, &g.advance) != 0) {
            g.advance = TTF_FontHeight(face) / 2;
            g.maxx = g.advance;
        }
        if (g.advance <= 0)
            g.advance = 1;
        g.ascent = TTF_FontAscent(face);
        g.fontHeight = TTF_FontHeight(face);
        glyphs.push_back(g);
        // baselineInSurface = max(ascent, maxy) (same as renderTextSurface)
        maxBaseline = std::max(maxBaseline, std::max(g.ascent, g.maxy));
    }
    if (glyphs.empty())
        return remember({1.f, 1.f});

    int minX = 0;
    int maxX = 0;
    int maxBottom = maxBaseline;
    int penX = 0;
    for (const auto& g : glyphs) {
        const int surfX = penX - std::max(0, -g.minx);
        // SDL_ttf single-glyph surface width for this glyph.
        const int glyphW = std::max(g.advance, g.maxx) + std::max(0, -g.minx);
        const int yoff = g.ascent - g.maxy;
        const int rows = std::max(0, g.maxy - g.miny);
        const int surfH = std::max(g.fontHeight, yoff + rows) - std::min(0, yoff);
        const int baselineInSurface = std::max(g.ascent, g.maxy);
        minX = std::min(minX, surfX);
        maxX = std::max(maxX, surfX + glyphW);
        maxBottom = std::max(maxBottom,
                             maxBaseline - baselineInSurface + std::max(surfH, 1));
        penX += g.advance;
    }
    const Vec2 result{static_cast<float>(std::max(1, maxX - minX)),
                      static_cast<float>(std::max(1, maxBottom))};
    return remember(result);
}

void Font::clearCache() {
    m_lruList.clear();
    m_lruMap.clear();
    m_measureCache.clear();
    m_cacheBytes = 0;
    m_maintenanceRequested = false;
}

void Font::trimCache(std::size_t maxEntries, std::size_t maxBytes) {
    while (!m_lruList.empty() &&
           (m_lruList.size() > maxEntries || m_cacheBytes > maxBytes)) {
        auto victim = std::prev(m_lruList.end());
        const std::size_t bytes = victim->tex.allocationSize();
        m_lruMap.erase(victim->key);
        m_lruList.erase(victim);
        m_cacheBytes = bytes <= m_cacheBytes ? m_cacheBytes - bytes : 0;
    }
    m_maintenanceRequested = false;
}

Texture* Font::getOrRender(GpuDevice& gpu, Renderer& ren, const std::string& text) {
    auto it = m_lruMap.find(text);
    if (it != m_lruMap.end()) {
        m_lruList.splice(m_lruList.begin(), m_lruList, it->second);
        return &it->second->tex;
    }

    SDL_Surface* surface = renderTextSurface(text);
    if (!surface) return nullptr;

    SDL_Surface* rgba = SDL_ConvertSurfaceFormat(surface, SDL_PIXELFORMAT_ABGR8888, 0);
    SDL_FreeSurface(surface);
    if (!rgba) return nullptr;

    SDL_LockSurface(rgba);
    const uint8_t* pixels = static_cast<const uint8_t*>(rgba->pixels);
    int w = rgba->w, h = rgba->h, pitch = rgba->pitch;

    constexpr std::size_t kTextureAllocationAlignment = 4096u;
    const std::size_t estimatedBytes =
        (static_cast<std::size_t>(w) * static_cast<std::size_t>(h) * 4u +
         kTextureAllocationAlignment - 1u) &
        ~(kTextureAllocationAlignment - 1u);
    if (m_lruList.size() >= kMaxCacheEntries ||
        m_cacheBytes + estimatedBytes > kMaxCacheBytes ||
        gpu.imageMemoryAvailable() < estimatedBytes + kGpuHeadroom) {
        m_maintenanceRequested = true;
        SDL_UnlockSurface(rgba);
        SDL_FreeSurface(rgba);
        return nullptr;
    }

    m_lruList.emplace_front();
    auto& entry = m_lruList.front();
    entry.key = text;
    entry.w = w;
    entry.h = h;
    if (!entry.tex.loadFromSurface(gpu, ren, pixels, w, h, pitch)) {
        m_lruList.pop_front();
        m_maintenanceRequested = true;
        SDL_UnlockSurface(rgba);
        SDL_FreeSurface(rgba);
        return nullptr;
    }
    m_cacheBytes += entry.tex.allocationSize();

    SDL_UnlockSurface(rgba);
    SDL_FreeSurface(rgba);

    m_lruMap[text] = m_lruList.begin();
    return &m_lruList.front().tex;
}

void Font::draw(Renderer& ren, const std::string& text,
                const Vec2& pos, const Color& color, float scale) {
    if (!m_font || !m_gpu || text.empty()) return;

    Texture* tex = getOrRender(*m_gpu, ren, text);
    if (!tex || !tex->valid()) return;

    float w = tex->width()  * scale;
    float h = tex->height() * scale;
    ren.drawTexture(tex, {pos.x, pos.y, w, h}, color);
}

} // namespace nxui
