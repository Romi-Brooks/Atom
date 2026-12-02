#ifndef ATOM_HOMELESS_WATERREFLECTION_HPP
#define ATOM_HOMELESS_WATERREFLECTION_HPP

#include <cstdint>
#include <string_view>
#include <vector>

#include <Atom/Core/Algorithm/Geometry/Rect.hpp>
#include <Atom/Presentation/Render/Renderer2D/Renderer2D.hpp>

namespace homeless {

// Both wave frequencies repeat after 200π seconds.
inline constexpr float water_cycle_seconds = 628.31854f;

class WaterReflection final {
    public:
        [[nodiscard]] static auto Load(std::string_view uri) -> WaterReflection;
        [[nodiscard]] auto Matches(std::uint32_t width, std::uint32_t height) const -> bool;
        auto Draw(atom::render::Renderer2D& renderer, const atom::render::Renderer2D::Texture& texture,
                  const atom::algo::Rect& backdrop, const atom::algo::Rect& visible, float seconds) const -> void;

    private:
        std::uint32_t width_ = 0;
        std::uint32_t height_ = 0;
        std::vector<atom::algo::Rect> spans_;
};

} // namespace homeless

#endif // ATOM_HOMELESS_WATERREFLECTION_HPP
