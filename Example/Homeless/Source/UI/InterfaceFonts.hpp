#ifndef ATOM_HOMELESS_INTERFACEFONTS_HPP
#define ATOM_HOMELESS_INTERFACEFONTS_HPP

#include <cstddef>
#include <vector>

namespace homeless {

// Custom CJK interface font shipped in HomelessMenu.apkg. This is the
// application's localized font; the engine only provides the English fallback.
[[nodiscard]] auto ReadChineseInterfaceFont() -> std::vector<std::byte>;

} // namespace homeless

#endif // ATOM_HOMELESS_INTERFACEFONTS_HPP
