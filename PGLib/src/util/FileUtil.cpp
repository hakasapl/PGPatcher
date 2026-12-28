#include "util/FileUtil.hpp"

#include "util/Platform.hpp"
#include "util/StringUtil.hpp"

#include <nlohmann/detail/output/serializer.hpp>
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace FileUtil {
std::vector<std::byte> fileBytes(const std::filesystem::path& filePath)
{
    std::ifstream inputFile(filePath, std::ios::binary | std::ios::ate);
    if (!inputFile.is_open()) {
        // Unable to open file.
        return { };
    }

    const auto length = inputFile.tellg();
    if (length == -1) {
        // Unable to find length.
        inputFile.close();
        return { };
    }

    inputFile.seekg(0, std::ios::beg);

    // Make a buffer of the exact size of the file and read the data into it.
    std::vector<std::byte> buffer(length);
    inputFile.read(reinterpret_cast<char*>(buffer.data()), // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
                   length);

    inputFile.close();

    return buffer;
}

bool getJSON(const std::filesystem::path& filePath,
             nlohmann::json& json)
{
    std::ifstream inputFile(filePath);
    if (!inputFile.is_open()) {
        // Unable to open file.
        return false;
    }

    try {
        inputFile >> json;
    } catch (...) {
        // Handle JSON parsing error.
        return false;
    }

    inputFile.close();
    return true;
}

bool getJSONFromBytes(const std::vector<std::byte>& bytes,
                      nlohmann::json& json)
{
    try {
        // Convert vector of bytes to string.
        std::string jsonString(bytes.size(), '\0');
        std::memcpy(jsonString.data(), bytes.data(), bytes.size());

        // Parse the JSON string.
        json = nlohmann::json::parse(jsonString);
    } catch (...) {
        // Handle JSON parsing error.
        return false;
    }

    return true;
}

void saveJSON(const std::filesystem::path& filePath,
              const nlohmann::json& json,
              const bool& shouldBeReadable)
{
    std::ofstream outputFile(filePath, std::ios::binary);
    if (!outputFile.is_open()) {
        // The callers rely on this throw: a configuration or output file that cannot be written has to be reported.
        throw std::filesystem::filesystem_error(
            "Unable to open file for writing", filePath, std::error_code(errno, std::generic_category()));
    }

    // Write errors throw as well.
    outputFile.exceptions(std::ios::failbit | std::ios::badbit);

    if (shouldBeReadable)
        outputFile << json.dump(2, ' ', false, nlohmann::detail::error_handler_t::replace);
    else
        outputFile << json.dump(-1, ' ', false, nlohmann::detail::error_handler_t::replace);

    outputFile.close();
}

std::vector<DirectoryEntry> listDirectory(const std::filesystem::path& directory,
                                          const bool& shouldSkipPermissionDenied)
{
    return Platform::listDirectory(directory, shouldSkipPermissionDenied);
}

std::filesystem::path childPath(const std::filesystem::path& directory,
                                const std::wstring& name)
{
    auto path = directory / name;
    std::error_code ec;
    if (std::filesystem::exists(path, ec) || !std::filesystem::is_directory(directory, ec))
        return path;

    const auto lowerName = StringUtil::toLowerASCII(name);
    for (const auto& entry : listDirectory(directory, true))
        if (StringUtil::toLowerASCII(entry.name) == lowerName)
            return directory / entry.name;
    return path;
}

void walkDirectory(const std::filesystem::path& root,
                   const DirectoryVisitor& visitor)
{
    // Directories that still have to be listed, each with its path relative to root (ending with a separator).
    std::vector<std::pair<std::filesystem::path, std::wstring>> pendingDirectories;
    pendingDirectories.emplace_back(root, std::wstring());

    while (!pendingDirectories.empty()) {
        const auto [directory, relPrefix] = std::move(pendingDirectories.back());
        pendingDirectories.pop_back();

        for (const auto& entry : listDirectory(directory, true)) {
            const std::wstring relPath = relPrefix + entry.name;
            const bool shouldEnter = visitor(relPath, entry);

            // Links are visited but never followed.
            if (shouldEnter && entry.isDirectory && !entry.isLink)
                pendingDirectories.emplace_back(directory / entry.name, relPath + L'\\');
        }
    }
}
}
