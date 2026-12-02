#include "WaterReflection.hpp"

#include <cmath>
#include <string>

#include <Atom/Resources/Media/Image/ImageBatchDecoder.hpp>

namespace homeless {

auto WaterReflection::Load(std::string_view uri) -> WaterReflection {
    const auto mask = atom::image::ImageBatchDecoder::Decode(std::string(uri));
    if (!mask || !mask->IsValid())
        return {};

    WaterReflection result;
    result.width_ = mask->width;
    result.height_ = mask->height;
    // Inset each span so a shifted source still samples water at both banks.
    constexpr auto margin = 2u;
    for (std::uint32_t y = 0; y < mask->height; ++y) {
        const auto wet = [&](std::uint32_t x) {
            return mask->rgba[(static_cast<std::size_t>(y) * mask->width + x) * 4] >= 128;
        };
        for (std::uint32_t x = 0; x < mask->width;) {
            if (!wet(x)) {
                ++x;
                continue;
            }
            const auto start = x++;
            while (x < mask->width && wet(x))
                ++x;
            if (x - start > 2 * margin)
                result.spans_.emplace_back(static_cast<float>(start + margin), static_cast<float>(y),
                                           static_cast<float>(x - start - 2 * margin), 1.0f);
        }
    }
    return result;
}

auto WaterReflection::Matches(std::uint32_t width, std::uint32_t height) const -> bool {
    return width_ == width && height_ == height && !spans_.empty();
}

auto WaterReflection::Draw(atom::render::Renderer2D& renderer, const atom::render::Renderer2D::Texture& texture,
                           const atom::algo::Rect& backdrop, const atom::algo::Rect& visible, float seconds) const
    -> void {
    if (spans_.empty())
        return;
    const float scale_x = backdrop.width / static_cast<float>(width_);
    const float scale_y = backdrop.height / static_cast<float>(height_);
    const float gust = 1.15f + 0.7f * std::sin(seconds * 0.19f);
    for (const auto& span : spans_) {
        const atom::algo::Rect dest{backdrop.x + span.x * scale_x, backdrop.y + span.y * scale_y, span.width * scale_x,
                                    span.height * scale_y};
        if (dest.x >= visible.x + visible.width || dest.x + dest.width <= visible.x ||
            dest.y >= visible.y + visible.height || dest.y + dest.height <= visible.y)
            continue;
        const float sway = std::round(gust * std::sin(span.y * 0.69f - seconds * 1.8f));
        if (sway != 0) {
            auto source = span;
            source.x += sway;
            renderer.DrawTexture(texture, dest, atom::color::Color::White(), &source, false, false,
                                 atom::render::Filter2D::Nearest);
        }
    }
}

} // namespace homeless
