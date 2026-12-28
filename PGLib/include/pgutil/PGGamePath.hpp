#pragma once

#include <filesystem>
#include <string>
#include <string_view>

/**
 * @brief Paths as the game names files: relative to the data folder, lower case and separated by backslashes, the way
 * archives and meshes store them. These name files on any platform; a file on disk is reached through toNative().
 */
namespace PGGamePath {

/**
 * @brief The game path as a relative path of the platform, to append to a folder on disk.
 */
[[nodiscard]] std::filesystem::path toNative(const std::filesystem::path& gamePath);

/**
 * @brief The folder part of a game path, empty for a file at the top.
 */
[[nodiscard]] std::wstring parent(std::wstring_view gamePath);

/**
 * @brief The first folder of a game path, the whole path for a file at the top.
 */
[[nodiscard]] std::wstring topFolder(std::wstring_view gamePath);

/**
 * @brief The file name of a game path.
 */
[[nodiscard]] std::wstring filename(std::wstring_view gamePath);

/**
 * @brief Whether a game path lies below a folder, given in lower case with either separator.
 */
[[nodiscard]] bool isBelow(std::wstring_view gamePath,
                           std::wstring_view folder);

} // namespace PGGamePath
