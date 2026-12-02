// Copyright (c) 2026 Romi Brooks
// SPDX-License-Identifier: MIT

#include "SystemFont.hpp"

#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <string>
#include <system_error>
#include <unordered_map>
#include <vector>

namespace atom::platform {
namespace {

auto ReadBytes(const std::filesystem::path& path) -> std::vector<std::byte> {
    std::ifstream stream(path, std::ios::binary | std::ios::ate);
    const auto size = stream.tellg();
    if (size <= 0)
        return {};
    std::vector<std::byte> bytes(static_cast<std::size_t>(size));
    stream.seekg(0);
    if (!stream.read(reinterpret_cast<char*>(bytes.data()), static_cast<std::streamsize>(bytes.size())))
        return {};
    return bytes;
}

auto HomeDirectory() -> std::filesystem::path {
#if defined(_WIN32)
    const char* profile = std::getenv("USERPROFILE");
    return profile ? std::filesystem::path{profile} : std::filesystem::path{};
#else
    const char* home = std::getenv("HOME");
    return home ? std::filesystem::path{home} : std::filesystem::path{};
#endif
}

// Font roots per platform. Only Latin fallback candidates are looked up here;
// localized faces must be supplied by the application.
auto FontDirectories() -> std::vector<std::filesystem::path> {
    std::vector<std::filesystem::path> roots;
#if defined(_WIN32)
    const char* windir = std::getenv("WINDIR");
    roots.emplace_back(std::filesystem::path{windir ? windir : "C:/Windows"} / "Fonts");
    const char* local = std::getenv("LOCALAPPDATA");
    if (local)
        roots.emplace_back(std::filesystem::path{local} / "Microsoft" / "Windows" / "Fonts");
#elif defined(__APPLE__)
    roots.emplace_back("/System/Library/Fonts");
    roots.emplace_back("/System/Library/Fonts/Supplemental");
    roots.emplace_back("/Library/Fonts");
    if (const auto home = HomeDirectory(); !home.empty())
        roots.emplace_back(home / "Library" / "Fonts");
#else
    roots.emplace_back("/usr/share/fonts");
    roots.emplace_back("/usr/local/share/fonts");
    if (const char* data = std::getenv("XDG_DATA_HOME"); data && *data)
        roots.emplace_back(std::filesystem::path{data} / "fonts");
    if (const auto home = HomeDirectory(); !home.empty()) {
        roots.emplace_back(home / ".local" / "share" / "fonts");
        roots.emplace_back(home / ".fonts");
    }
#endif
    return roots;
}

auto FilenameUtf8(const std::filesystem::path& path) -> std::string {
    const auto utf8 = path.filename().u8string();
    return {reinterpret_cast<const char*>(utf8.data()), utf8.size()};
}

// Lazily indexes the platform font roots by file name. Layouts differ per
// distribution (/usr/share/fonts/TTF vs .../truetype/dejavu), so callers ask
// for a canonical file name instead of guessing full paths.
class FontIndex final {
    public:
        auto Find(const std::string& filename) -> std::filesystem::path {
            const std::scoped_lock lock{mutex_};
            if (!built_)
                Build();
            const auto found = files_.find(filename);
            return found == files_.end() ? std::filesystem::path{} : found->second;
        }

    private:
        void Build() {
            built_ = true;
            for (const auto& root : FontDirectories()) {
                std::error_code error;
                if (!std::filesystem::is_directory(root, error) || error)
                    continue;
                std::filesystem::recursive_directory_iterator iterator(
                    root, std::filesystem::directory_options::skip_permission_denied, error);
                const std::filesystem::recursive_directory_iterator end;
                for (; !error && iterator != end; iterator.increment(error)) {
                    std::error_code status_error;
                    if (!iterator->is_regular_file(status_error) || status_error)
                        continue;
                    files_.try_emplace(FilenameUtf8(iterator->path()), iterator->path());
                }
            }
        }

        std::mutex mutex_{};
        bool built_ = false;
        std::unordered_map<std::string, std::filesystem::path> files_{};
};

auto Index() -> FontIndex& {
    static FontIndex index;
    return index;
}

// Preferred Latin faces, most native first. These are file names, not complete
// paths: the index resolves the distribution-specific directory.
auto EnglishCandidates() -> const std::vector<const char*>& {
#if defined(_WIN32)
    static const std::vector<const char*> candidates = {"segoeui.ttf", "arial.ttf"};
#elif defined(__APPLE__)
    static const std::vector<const char*> candidates = {"Helvetica.ttc", "Arial.ttf", "SFNS.ttf"};
#else
    static const std::vector<const char*> candidates = {"DejaVuSans.ttf", "LiberationSans-Regular.ttf",
                                                        "NotoSans-Regular.ttf", "FreeSans.ttf", "Ubuntu-R.ttf"};
#endif
    return candidates;
}

} // namespace

auto SystemFont::FindEnglishFallback() -> std::filesystem::path {
    for (const char* candidate : EnglishCandidates()) {
        auto path = Index().Find(candidate);
        if (!path.empty())
            return path;
    }
    return {};
}

auto SystemFont::LoadEnglishFallback() -> std::vector<std::byte> {
    const auto path = FindEnglishFallback();
    return path.empty() ? std::vector<std::byte>{} : ReadBytes(path);
}

} // namespace atom::platform
