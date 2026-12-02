// Copyright (c) 2026 Romi Brooks
// SPDX-License-Identifier: MIT

#include "FontLoader.hpp"

#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <vector>

#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Core/Utilities/Font/SystemFont.hpp>
#include <Atom/Resources/Filesystem/Vfs.hpp>

namespace atom::debugger {
namespace {
[[nodiscard]] auto ResolveGlyphRanges(ImFontAtlas& atlas, const GlyphPreset preset) -> const ImWchar* {
    switch (preset) {
    case GlyphPreset::ChineseFull:
        return atlas.GetGlyphRangesChineseFull();
    case GlyphPreset::Default:
        return atlas.GetGlyphRangesDefault();
    }
    return atlas.GetGlyphRangesDefault();
}

[[nodiscard]] auto PresetName(const GlyphPreset preset) -> std::string_view {
    return preset == GlyphPreset::ChineseFull ? "ChineseFull" : "Default";
}

auto ApplyDefaultFont(ImGuiIO& io, ImFont* font, const bool set_as_default) -> ImFont* {
    if (font != nullptr && set_as_default) {
        io.FontDefault = font;
    }
    return font;
}

auto ReadFontViaVfs(const fs::AssetPath& path) -> std::vector<std::byte> {
    std::unique_ptr<fs::IFile> file;
    const auto opened = fs::Vfs::GetInstance().OpenRead(path, file);
    if (opened != fs::Result::Success) {
        LOG_ERROR(atom::log::debugger::ImGui, fs::ToError(opened, "OpenRead", path.String()).Message());
        return {};
    }
    std::vector<std::byte> bytes;
    const auto read = fs::ReadAll(*file, bytes);
    if (read != fs::Result::Success) {
        LOG_ERROR(atom::log::debugger::ImGui, fs::ToError(read, "ReadAll", path.String()).Message());
        return {};
    }
    return bytes;
}
} // namespace

auto FontLoader::LoadFromFile(const std::string_view path, const FontLoadOptions& options) -> ImFont* {
    if (ImGui::GetCurrentContext() == nullptr) {
        LOG_ERROR(atom::log::debugger::ImGui, "Cannot load font file before the debugger ImGui context is initialized");
        return nullptr;
    }
    if (path.empty() || options.size_pixels <= 0.0f) {
        LOG_WARNING(atom::log::debugger::ImGui, "Rejected invalid font file path or non-positive pixel size");
        return nullptr;
    }

    auto& io = ImGui::GetIO();
    const auto null_terminated_path = std::string{path};
    auto* font = io.Fonts->AddFontFromFileTTF(null_terminated_path.c_str(), options.size_pixels, nullptr,
                                              ResolveGlyphRanges(*io.Fonts, options.glyph_preset));
    if (font == nullptr) {
        LOG_ERROR(atom::log::debugger::ImGui, "Failed to load ImGui font file: " + null_terminated_path);
        return nullptr;
    }

    LOG_INFO(atom::log::debugger::ImGui, "Loaded debugger font file: " + null_terminated_path +
                                    " (size=" + std::to_string(options.size_pixels) +
                                    ", glyphs=" + std::string{PresetName(options.glyph_preset)} +
                                    ", default=" + (options.set_as_default ? "true" : "false") + ")");
    return ApplyDefaultFont(io, font, options.set_as_default);
}

auto FontLoader::LoadFallback(const FontLoadOptions& options) -> ImFont* {
    if (ImGui::GetCurrentContext() == nullptr) {
        LOG_ERROR(atom::log::debugger::ImGui,
                  "Cannot load the fallback font before the debugger ImGui context is initialized");
        return nullptr;
    }

    auto bytes = atom::platform::SystemFont::LoadEnglishFallback();
    if (!bytes.empty()) {
        LOG_INFO(atom::log::debugger::ImGui, "Debugger using the engine's English system fallback font");
        return LoadFromMemory(bytes, options);
    }

    LOG_WARNING(atom::log::debugger::ImGui,
                "No English system fallback font found; using ImGui's embedded default font");
    auto& io = ImGui::GetIO();
    auto* font = io.Fonts->AddFontDefault();
    return ApplyDefaultFont(io, font, options.set_as_default);
}

auto FontLoader::LoadFromVfs(const fs::AssetPath& path, const FontLoadOptions& options) -> ImFont* {
    const auto bytes = ReadFontViaVfs(path);
    if (bytes.empty())
        return nullptr;
    LOG_INFO(atom::log::debugger::ImGui, "Loading debugger font URI: " + std::string{path.String()});
    return LoadFromMemory(bytes, options);
}

auto FontLoader::LoadFromMemory(const std::span<const std::byte> font_data, const FontLoadOptions& options)
    -> ImFont* {
    if (ImGui::GetCurrentContext() == nullptr) {
        LOG_ERROR(atom::log::debugger::ImGui, "Cannot load memory font before the debugger ImGui context is initialized");
        return nullptr;
    }
    if (font_data.empty() || options.size_pixels <= 0.0f ||
        font_data.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
        LOG_WARNING(atom::log::debugger::ImGui, "Rejected empty/oversized memory font or non-positive pixel size");
        return nullptr;
    }

    auto* owned_data = IM_ALLOC(font_data.size());
    if (owned_data == nullptr) {
        LOG_ERROR(atom::log::debugger::ImGui, "Failed to allocate ImGui-owned memory for font data");
        return nullptr;
    }
    std::memcpy(owned_data, font_data.data(), font_data.size());

    auto& io = ImGui::GetIO();
    auto* font = io.Fonts->AddFontFromMemoryTTF(owned_data, static_cast<int>(font_data.size()), options.size_pixels,
                                                nullptr, ResolveGlyphRanges(*io.Fonts, options.glyph_preset));
    if (font == nullptr) {
        LOG_ERROR(atom::log::debugger::ImGui, "Failed to register the copied memory font with ImGui");
        return nullptr;
    }

    LOG_INFO(atom::log::debugger::ImGui, "Loaded debugger font from memory (bytes=" + std::to_string(font_data.size()) +
                                    ", size=" + std::to_string(options.size_pixels) +
                                    ", glyphs=" + std::string{PresetName(options.glyph_preset)} +
                                    ", default=" + (options.set_as_default ? "true" : "false") + ")");
    return ApplyDefaultFont(io, font, options.set_as_default);
}

} // namespace atom::debugger
