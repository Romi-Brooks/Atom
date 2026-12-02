#include "InterfaceFonts.hpp"

#include <memory>
#include <vector>

#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Resources/Filesystem/Vfs.hpp>

namespace homeless {

auto ReadChineseInterfaceFont() -> std::vector<std::byte> {
    const auto path = atom::fs::AssetPath::Parse("menu://Fonts/MicrosoftYaHei.ttc");
    if (!path) {
        LOG_ERROR(atom::log::asset::Resource, path.error().Message());
        return {};
    }

    std::unique_ptr<atom::fs::IFile> file;
    const auto opened = atom::fs::Vfs::GetInstance().OpenRead(*path, file);
    if (opened != atom::fs::Result::Success) {
        LOG_ERROR(atom::log::asset::Resource, atom::fs::ToError(opened, "OpenRead", path->String()).Message());
        return {};
    }
    std::vector<std::byte> bytes;
    const auto read = atom::fs::ReadAll(*file, bytes);
    if (read != atom::fs::Result::Success) {
        LOG_ERROR(atom::log::asset::Resource, atom::fs::ToError(read, "ReadAll", path->String()).Message());
        return {};
    }
    return bytes;
}

} // namespace homeless
