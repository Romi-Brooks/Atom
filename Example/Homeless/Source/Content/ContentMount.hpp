#ifndef ATOM_HOMELESS_CONTENTMOUNT_HPP
#define ATOM_HOMELESS_CONTENTMOUNT_HPP

#include <filesystem>

namespace homeless {

auto MountMenuContent(const std::filesystem::path& directory) -> bool;
auto MountGameContent(const std::filesystem::path& directory) -> bool;

} // namespace homeless

#endif // ATOM_HOMELESS_CONTENTMOUNT_HPP
