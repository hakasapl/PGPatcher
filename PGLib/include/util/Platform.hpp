#pragma once

#include "util/FileUtil.hpp"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <istream>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace nifly {
class NifFile;
}

/**
 * @brief What PGLib asks of the operating system, implemented once per platform (src/platform).
 */
namespace Platform {

constexpr unsigned codePageUTF8 = 65001;
constexpr unsigned codePageUSASCII = 20127;
constexpr unsigned codePageWindows1252 = 1252;

/**
 * @brief Converts a narrow string of the given code page to a wide string.
 */
[[nodiscard]] std::wstring toWide(unsigned codePage,
                                  std::string_view str);

/**
 * @brief Converts a wide string to a narrow string of the given code page. A character the code page cannot represent
 * takes its best fit character where the platform has one and is dropped otherwise.
 */
[[nodiscard]] std::string fromWide(unsigned codePage,
                                   std::wstring_view str);

/**
 * @brief Whether a path matches a wildcard pattern (`*` and `?`), without regard to case.
 */
[[nodiscard]] bool matchesGlob(const wchar_t* str,
                               const wchar_t* glob);

/**
 * @brief Lists a directory, see FileUtil::listDirectory().
 */
[[nodiscard]] std::vector<FileUtil::DirectoryEntry> listDirectory(const std::filesystem::path& directory,
                                                                  bool shouldSkipPermissionDenied);

/// @brief Lists a directory given relative to a folder, nothing when it cannot be listed.
using DirectoryLister
    = std::function<std::optional<std::vector<FileUtil::DirectoryEntry>>(const std::filesystem::path&)>;

/**
 * @brief A lister of what a folder holds on disk, beneath any virtual file system of the process (usvfs), or nothing
 * when the platform has no such view of the folder.
 */
[[nodiscard]] std::optional<DirectoryLister> onDiskLister(const std::filesystem::path& folder);

enum class KnownFolder : uint8_t { Documents, LocalAppData };

/**
 * @brief The user's folder of that kind, empty where the platform has none.
 */
[[nodiscard]] std::filesystem::path knownFolder(KnownFolder folder);

enum class RegistryRoot : uint8_t { CurrentUser, LocalMachine };

/**
 * @brief A string value of the Windows registry, empty when it is missing or the platform has no registry.
 */
[[nodiscard]] std::wstring registryString(RegistryRoot root,
                                          const std::wstring& key,
                                          const std::wstring& value);

/**
 * @brief The folder of a module loaded into this process, by file name without regard to case; empty when none is.
 */
[[nodiscard]] std::filesystem::path loadedModuleFolder(const std::wstring& moduleName);

/**
 * @brief Loads a NIF from a stream, false when nifly faults on it where the platform can catch that.
 */
[[nodiscard]] bool loadNIF(nifly::NifFile& nif,
                           std::istream& stream);

/**
 * @brief The message of an HRESULT, as the system words it where it can
 */
[[nodiscard]] std::wstring errorMessage(std::int32_t hr);

/**
 * @brief Whether a DirectXTex file result says a file that is there could not be opened or read, as opposed to not
 * being a DDS file or not being there. Outside Windows DirectXTex reports every file failure alike, so this is false
 */
[[nodiscard]] bool isFileReadError(std::int32_t hr);

} // namespace Platform
