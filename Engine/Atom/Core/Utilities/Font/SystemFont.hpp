// Copyright (c) 2026 Romi Brooks
// SPDX-License-Identifier: MIT

/**
 * @file SystemFont.hpp
 * @brief Host-provided English fallback face for the engine's text bootstrap.
 *
 * The engine only ever *searches* for a Latin face. Localized text (CJK, Arabic,
 * ...) is application-supplied: a game ships the font in its package and loads
 * it by URI, so the same bytes render the same way on every platform. Searching
 * the host for a CJK face would pick a different font on Windows, Linux and
 * macOS (or find none), which is exactly the inconsistency this boundary
 * avoids.
 */

#ifndef ATOM_CORE_UTILITIES_FONT_SYSTEMFONT_HPP
#define ATOM_CORE_UTILITIES_FONT_SYSTEMFONT_HPP

#include <cstddef>
#include <filesystem>
#include <vector>

#include <Atom/Build/CoreExport.hpp>

namespace atom::platform {

// Locates one English (Latin) face installed on the host. The lookup is a
// best-effort convenience for tools, debug overlays and early development; a
// game that needs reproducible typography should load its own font instead.
class ATOM_CORE_API SystemFont final {
    public:
        // Absolute path of the selected fallback, or an empty path when the
        // host has no usable Latin face.
        [[nodiscard]] static auto FindEnglishFallback() -> std::filesystem::path;

        // Bytes of the selected fallback, or an empty vector when none exists.
        [[nodiscard]] static auto LoadEnglishFallback() -> std::vector<std::byte>;
};

} // namespace atom::platform

#endif // ATOM_CORE_UTILITIES_FONT_SYSTEMFONT_HPP
