#include "kitfs/ui/UiAtlas.hpp"
#include "view/Icons.hpp"
#include <kit2d/core/BitmapFont.hpp>

#include <kit2d/core/Graphics.hpp>
#include <kit2d/sprite/Sprite.hpp>

#include <algorithm>
#include <array>
#include <string>
#include <cmath>
#include <map>
#include <stdexcept>
#if KITFS_UI_HAS_TTF
#include <kit2d/text/Font.hpp>
#endif

namespace kitfs::ui {

    namespace {
        void drawClippedSprite(kit2d::SpriteBatch& batch, kit2d::TextureView texture,
                               float x, float y, float width, float height, kit2d::Color color,
                               const std::optional<std::pair<float, float>>& clip) {
            if (clip) {
                const float top = std::max(y, clip->first);
                const float bottom = std::min(y + height, clip->second);
                if (bottom <= top) return;
                auto rect = texture.getTextureRect();
                const int first = std::clamp(static_cast<int>((top - y) / height * rect.height), 0, rect.height - 1);
                const int last = std::clamp(static_cast<int>(std::ceil((bottom - y) / height * rect.height)),
                                            first + 1, rect.height);
                rect.y += first;
                rect.height = last - first;
                texture.setTextureRect(rect);
                y = top;
                height = bottom - top;
            }
            kit2d::Sprite sprite {texture};
            sprite.setPosition(x, y);
            sprite.setSize(width, height);
            sprite.setColor(color.r / 255.0f, color.g / 255.0f, color.b / 255.0f, color.a / 255.0f);
            batch.draw(sprite);
        }
    }

    struct UiAtlas::SmoothText {
#if KITFS_UI_HAS_TTF
        struct Cached { kit2d::Texture texture; std::uint64_t used; };
        std::string path;
        float density { 2.0f };
        std::map<int, std::unique_ptr<kit2d::Font>> fonts;
        std::unordered_map<std::string, Cached> cache;
        std::uint64_t clock { 0 };
        kit2d::Font& font(float scale) {
            const int size = std::max(8, static_cast<int>(std::lround(10.0f * scale * density)));
            auto& font = fonts[size];
            if (!font) font = std::make_unique<kit2d::Font>(path.c_str(), static_cast<float>(size));
            return *font;
        }
        float width(std::string_view text, float scale) {
            return static_cast<float>(font(scale).measureUtf8(text).x) / density;
        }
        void draw(kit2d::SpriteBatch& batch, std::string_view text, float x, float y,
                  float scale, kit2d::Color color, float maxWidth,
                  const std::optional<std::pair<float, float>>& clip) {
            auto& face = font(scale);
            std::string display(text);
            if (maxWidth > 0 && width(display, scale) > maxWidth) {
                std::size_t low = 0, high = kit2d::countUtf8Codepoints(display);
                while (low < high) {
                    const auto mid = (low + high + 1) / 2;
                    if (width(kit2d::truncateUtf8(text, mid), scale) <= maxWidth) low = mid;
                    else high = mid - 1;
                }
                if (!low) return;
                display = kit2d::truncateUtf8(text, low);
            }
            const auto key = std::to_string(static_cast<int>(std::lround(10.0f * scale * density))) + ':' + display;
            auto entry = cache.find(key);
            if (entry == cache.end()) {
                if (cache.size() >= 256) {
                    const auto oldest = std::min_element(cache.begin(), cache.end(), [](const auto& a, const auto& b) {
                        return a.second.used < b.second.used;
                    });
                    cache.erase(oldest);
                }
                const auto bitmap = face.renderUtf8(display);
                if (bitmap.width <= 0 || bitmap.height <= 0) return;
                auto texture = kit2d::Texture::fromRgba(bitmap.width, bitmap.height, bitmap.rgbaPixels.data(),
                    static_cast<std::size_t>(bitmap.width) * 4);
                entry = cache.emplace(key, Cached { std::move(texture), ++clock }).first;
            }
            entry->second.used = ++clock;
            const auto size = entry->second.texture.getSize();
            drawClippedSprite(batch, kit2d::TextureView(entry->second.texture), x, y - 3.0f * scale,
                              static_cast<float>(size.x) / density, static_cast<float>(size.y) / density, color, clip);
        }
#endif
    };

    UiAtlas::UiAtlas() = default;
    UiAtlas::~UiAtlas() = default;
    bool UiAtlas::usesSmoothFonts() const noexcept { return static_cast<bool>(smooth); }
    bool UiAtlas::setFont(std::string path, float pixelScale) {
        if (!std::isfinite(pixelScale) || pixelScale <= 0) return false;
#if KITFS_UI_HAS_TTF
        try {
            if (path.empty()) {
#if defined(__ANDROID__)
                path = "kitfs/fonts/NotoSans-Regular.ttf";
#else
                path = KITFS_UI_FONT_PATH;
#endif
            }
            auto next = std::make_unique<SmoothText>();
            next->path = std::move(path);
            next->density = std::clamp(pixelScale, 1.0f, 4.0f);
            (void)next->font(2.0f);
            smooth = std::move(next);
            return true;
        } catch (const std::runtime_error& error) {
            std::fprintf(stderr, "KitFS: could not load browser font: %s\n", error.what());
            return false;
        }
#else
        (void)path; (void)pixelScale;
        return false;
#endif
    }

    void UiAtlas::build() {
#if KITFS_UI_HAS_TTF
        if (smooth) smooth->cache.clear();
#endif
        constexpr int atlasW = 256;
        constexpr int iconBaseY = 236;
        constexpr int iconColumns = atlasW / 16;
        constexpr int atlasH = iconBaseY + ((kIcons.size() + iconColumns - 1) / iconColumns) * 16 + 4;

        atlasTexture = kit2d::Texture::createSolid(atlasW, atlasH, 0, 0, 0, 0);
        kit2d::Graphics graphics;
        graphics.setTarget(&atlasTexture);
        graphics.setColor(255, 255, 255, 255);

        // 4x4 white block at top-left; sample interior pixel to avoid any edge bleed
        graphics.fillRect(kit2d::Rect { 0, 0, 4, 4 });

        // Render 95 ASCII 5x7 glyphs into 8x10 cells starting at y = 8 (16 per row -> y = 8..67)
        constexpr int cellW = 8;
        constexpr int cellH = 10;
        constexpr int fontBaseY = 8;

        const auto extra = kit2d::BitmapFont::extraCharacters();
        constexpr int unicodeBaseY = 72;
        for (int i = 0; i < 95; ++i) {
            kit2d::BitmapFont::drawGlyph(graphics, 32 + i, (i % 16) * cellW + 1, fontBaseY + (i / 16) * cellH + 1);
        }
        for (std::size_t i = 0; i < extra.size(); ++i) {
            kit2d::BitmapFont::drawGlyph(graphics, extra[i], static_cast<int>(i % 16) * cellW + 1,
                                         unicodeBaseY + static_cast<int>(i / 16) * cellH + 1);
        }

        // Pack icons into rows of 16x16 cells below the glyphs.
        for (std::size_t i = 0; i < kIcons.size(); ++i) {
            const int ix = static_cast<int>(i % iconColumns) * 16 + 2;
            const int iy = iconBaseY + static_cast<int>(i / iconColumns) * 16 + 2;
            for (int row = 0; row < 12; ++row) {
                const std::uint16_t bits = kIcons[i][row];
                for (int col = 0; col < 12; ++col) {
                    if (bits & (1u << (11 - col))) {
                        graphics.drawPoint(ix + col, iy + row);
                    }
                }
            }
        }

        graphics.setTarget();

        solidPixel = kit2d::TextureView(atlasTexture, kit2d::Rect { 1, 1, 1, 1 });
        for (int idx = 0; idx < 95; ++idx) {
            const int gx = (idx % 16) * cellW + 1;
            const int gy = fontBaseY + (idx / 16) * cellH + 1;
            asciiGlyphViews[static_cast<std::size_t>(idx)] =
                kit2d::TextureView(atlasTexture, kit2d::Rect { gx, gy, 5, 7 });
        }
        unicodeGlyphViews.clear();
        unicodeGlyphViews.reserve(extra.size());
        for (std::size_t i = 0; i < extra.size(); ++i) {
            const int gx = static_cast<int>(i % 16) * cellW + 1;
            const int gy = unicodeBaseY + static_cast<int>(i / 16) * cellH + 1;
            unicodeGlyphViews.emplace(
                extra[i],
                kit2d::TextureView(atlasTexture, kit2d::Rect { gx, gy, 5, 7 })
            );
        }
        for (std::size_t i = 0; i < kIcons.size(); ++i) {
            const int ix = static_cast<int>(i % iconColumns) * 16 + 2;
            const int iy = iconBaseY + static_cast<int>(i / iconColumns) * 16 + 2;
            iconViews[i] = kit2d::TextureView(atlasTexture, kit2d::Rect { ix, iy, 12, 12 });
        }

        ready = true;
    }

    void UiAtlas::drawRect(
        kit2d::SpriteBatch& batch,
        float x,
        float y,
        float width,
        float height,
        kit2d::Color color
    ) const {
        if (!ready || width <= 0.0f || height <= 0.0f)
            return;
        drawClippedSprite(batch, solidPixel, x, y, width, height, color, clipY);
    }

    void UiAtlas::drawBorder(
        kit2d::SpriteBatch& batch,
        float x,
        float y,
        float width,
        float height,
        float thickness,
        kit2d::Color color
    ) const {
        if (!ready || width <= 0.0f || height <= 0.0f || thickness <= 0.0f)
            return;
        drawRect(batch, x, y, width, thickness, color);
        drawRect(batch, x, y + height - thickness, width, thickness, color);
        drawRect(batch, x, y + thickness, thickness, std::max(0.0f, height - thickness * 2.0f), color);
        drawRect(
            batch, x + width - thickness, y + thickness, thickness,
            std::max(0.0f, height - thickness * 2.0f), color
        );
    }

    void UiAtlas::drawIcon(
        kit2d::SpriteBatch& batch,
        Icon icon,
        float x,
        float y,
        float size,
        kit2d::Color color
    ) const {
        if (!ready || size <= 0.0f)
            return;
        const auto idx = static_cast<std::size_t>(icon);
        if (idx >= iconViews.size())
            return;
        drawClippedSprite(batch, iconViews[idx], x, y, size, size, color, clipY);
    }

    float UiAtlas::measureTextWidth(std::string_view text, float scale) const {
        if (scale <= 0 || text.empty()) return 0;
#if KITFS_UI_HAS_TTF
        if (smooth) return smooth->width(text, scale);
#endif
        const std::size_t count = kit2d::countUtf8Codepoints(text);
        if (count == 0)
            return 0.0f;
        return static_cast<float>(count) * 6.0f * scale - scale;
    }

    void UiAtlas::drawText(
        kit2d::SpriteBatch& batch,
        std::string_view text,
        float x,
        float y,
        float scale,
        kit2d::Color color,
        float maxWidth
    ) const {
        if (!ready || text.empty() || scale <= 0.0f)
            return;
#if KITFS_UI_HAS_TTF
        if (smooth) { smooth->draw(batch, text, x, y, scale, color, maxWidth, clipY); return; }
#endif

        const float advance = 6.0f * scale;
        std::string truncated;
        if (maxWidth > 0.0f) {
            const auto maxChars = static_cast<std::size_t>(maxWidth / advance);
            if (maxChars == 0)
                return;
            if (kit2d::countUtf8Codepoints(text) > maxChars) {
                truncated = kit2d::truncateUtf8(text, maxChars);
                text = truncated;
            }
        }

        float cursorX = x;
        std::size_t offset = 0;
        while (offset < text.size()) {
            const char32_t cp = kit2d::decodeNextUtf8(text, offset);
            if (cp == U' ' || cp == 0x00A0) {
                cursorX += advance;
                continue;
            }

            const kit2d::TextureView* view = nullptr;
            if (cp >= 32 && cp <= 126) {
                view = &asciiGlyphViews[static_cast<std::size_t>(cp - 32)];
            } else if (const auto it = unicodeGlyphViews.find(cp); it != unicodeGlyphViews.end()) {
                view = &it->second;
            } else {
                const char32_t fb = kit2d::fallbackCodepoint(cp);
                if (fb == U' ') {
                    cursorX += advance;
                    continue;
                }
                if (fb >= 32 && fb <= 126) {
                    view = &asciiGlyphViews[static_cast<std::size_t>(fb - 32)];
                } else {
                    view = &asciiGlyphViews[static_cast<std::size_t>('?' - 32)];
                }
            }

            drawClippedSprite(batch, *view, cursorX, y, 5.0f * scale, 7.0f * scale, color, clipY);
            cursorX += advance;
        }
    }

} // namespace kitfs::ui
