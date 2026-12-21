#pragma once

#include <kit2d/core/RenderTypes.hpp>
#include <kit2d/core/Texture.hpp>
#include <kit2d/core/TextureView.hpp>
#include <kit2d/sprite/SpriteBatch.hpp>

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <unordered_map>
#include <memory>

namespace kitfs::ui {

    enum class Icon : std::uint8_t {
        Folder = 0,
        File,
        ParentUp,
        CheckEmpty,
        CheckFilled,
        Copy,
        Cut,
        Paste,
        Select,
        Server,
        Lock,
        ChevronRight,
        Plus,
        Star,
        Link,
        Archive,
        Count
    };

    // UTF-8 helpers & shared 5x7 glyph lookup (ASCII + Cyrillic + Greek + Latin-Extended + punctuation).
    // Adopting apps (MovieBlast, RetroBlast, etc.) can call these directly for consistent Unicode HUD rendering.
    char32_t decodeNextUtf8(std::string_view text, std::size_t& offset) noexcept;
    std::size_t countUtf8Codepoints(std::string_view text) noexcept;
    std::string truncateUtf8(std::string_view text, std::size_t maxCodepoints);
    const std::array<std::uint8_t, 7>& lookupGlyph5x7(char32_t codepoint) noexcept;

    // Procedural single-texture UI atlas (5x7 ASCII + Cyrillic + Greek font + crisp pixel icons + 1x1 white pixel).
    // Uses only kit2d::Texture::createSolid + kit2d::Graphics::setTarget, requiring zero external
    // font or PNG files and batching the entire UI into minimal SpriteBatch draw calls.
    class UiAtlas {
    public:
        UiAtlas();
        ~UiAtlas();
        bool setFont(std::string path = {}, float pixelScale = 2.0f);
        bool usesSmoothFonts() const noexcept;

        // Must be called on the graphics thread while a kit2d Window/Graphics context is active.
        void build();
        bool isReady() const noexcept { return ready; }

        void drawRect(
            kit2d::SpriteBatch& batch,
            float x,
            float y,
            float width,
            float height,
            kit2d::Color color
        ) const;

        void drawBorder(
            kit2d::SpriteBatch& batch,
            float x,
            float y,
            float width,
            float height,
            float thickness,
            kit2d::Color color
        ) const;

        void drawIcon(
            kit2d::SpriteBatch& batch,
            Icon icon,
            float x,
            float y,
            float size,
            kit2d::Color color
        ) const;

        void drawText(
            kit2d::SpriteBatch& batch,
            std::string_view text,
            float x,
            float y,
            float scale,
            kit2d::Color color,
            float maxWidth = -1.0f
        ) const;

        float measureTextWidth(std::string_view text, float scale) const noexcept;
        static constexpr float lineHeight(float scale) noexcept { return 7.0f * scale; }

    private:
        kit2d::Texture atlasTexture;
        kit2d::TextureView solidPixel;
        std::array<kit2d::TextureView, 95> asciiGlyphViews {};
        std::unordered_map<char32_t, kit2d::TextureView> unicodeGlyphViews;
        std::array<kit2d::TextureView, static_cast<std::size_t>(Icon::Count)> iconViews {};
        bool ready { false };
        struct SmoothText;
        std::unique_ptr<SmoothText> smooth;
    };

} // namespace kitfs::ui
