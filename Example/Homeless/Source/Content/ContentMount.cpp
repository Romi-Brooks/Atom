#include "ContentMount.hpp"

#include <string_view>

#include <Atom/Resources/Filesystem/Vfs.hpp>
#include <Atom/Core/Log/LogSystem.hpp>
#include <Atom/Core/Utilities/Utf8/Utf8.hpp>

namespace homeless {

namespace {

auto MountContent(std::string_view mount, const std::filesystem::path& package) -> bool {
    const auto path = atom::PathToUtf8(package);
    const auto result = atom::fs::Vfs::GetInstance().MountPackage(mount, 200, path);
    if (result == atom::fs::Result::Success)
        return true;
    LOG_ERROR(atom::log::asset::Resource, atom::fs::ToError(result, "Mount Homeless package", path).Message());
    return false;
}

} // namespace

auto MountMenuContent(const std::filesystem::path& directory) -> bool {
    return MountContent("menu", directory / "Packages/HomelessMenu.apkg");
}

auto MountGameContent(const std::filesystem::path& directory) -> bool {
    return MountContent("res", directory / "Packages/Homeless.apkg");
}

} // namespace homeless
