#include "util/Platform.hpp"

#include <NifFile.hpp>
#include <boost/algorithm/string/predicate.hpp>

#include <algorithm>
#include <cstddef>
#include <cwchar>
#include <filesystem>
#include <functional>
#include <iterator>
#include <memory>
#include <optional>
#include <string>
#include <system_error>
#include <vector>

#include <windows.h>

#include <comdef.h>

#include <excpt.h>
#include <knownfolders.h>
#include <objbase.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <tlhelp32.h>

namespace {

constexpr unsigned moduleSnapshotMaxAttempts = 16U;

std::wstring multiByteToWide(unsigned codePage,
                             const std::string& str)
{
    if (str.empty())
        return { };

    const int sizeNeeded = MultiByteToWideChar(codePage, 0, str.data(), static_cast<int>(str.size()), nullptr, 0);
    if (sizeNeeded <= 0)
        return { };

    std::wstring wStr(static_cast<size_t>(sizeNeeded), 0);
    MultiByteToWideChar(codePage, 0, str.data(), static_cast<int>(str.size()), wStr.data(), sizeNeeded);
    return wStr;
}

std::string wideToMultiByte(unsigned codePage,
                            const std::wstring& wStr)
{
    if (wStr.empty())
        return { };

    // UTF-8 represents every character, and the API refuses a default character for it.
    const bool isUTF8 = codePage == CP_UTF8;
    constexpr char substitute = '\0';
    const char* const defaultChar = isUTF8 ? nullptr : &substitute;
    const int sizeNeeded = WideCharToMultiByte(
        codePage, 0, wStr.data(), static_cast<int>(wStr.size()), nullptr, 0, defaultChar, nullptr);
    if (sizeNeeded <= 0)
        return { };

    std::string str(static_cast<size_t>(sizeNeeded), 0);
    BOOL usedDefault = FALSE;
    WideCharToMultiByte(codePage,
                        0,
                        wStr.data(),
                        static_cast<int>(wStr.size()),
                        str.data(),
                        sizeNeeded,
                        defaultChar,
                        isUTF8 ? nullptr : &usedDefault);
    if (usedDefault)
        std::erase(str, substitute);

    return str;
}

std::vector<FileUtil::DirectoryEntry> listDirectoryWin(const std::filesystem::path& directory,
                                                       bool shouldSkipPermissionDenied)
{
    std::vector<FileUtil::DirectoryEntry> entries;

    // This is the call the std::filesystem iterators make. The basic info level leaves out the short (8.3) name.
    const std::filesystem::path pattern = directory / L"*";
    WIN32_FIND_DATAW findData { };
    HANDLE findHandle
        = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &findData, FindExSearchNameMatch, nullptr, 0);
    if (findHandle == INVALID_HANDLE_VALUE) {
        const DWORD error = GetLastError();
        if (error == ERROR_ACCESS_DENIED && shouldSkipPermissionDenied)
            return entries;

        if (error == ERROR_FILE_NOT_FOUND) {
            // A directory without any entry at all, which only the root of an empty volume is.
            std::error_code ec;
            if (std::filesystem::exists(directory, ec))
                return entries;
        }

        throw std::filesystem::filesystem_error(
            "Unable to list directory", directory, std::error_code(static_cast<int>(error), std::system_category()));
    }

    const std::unique_ptr<void, decltype(&FindClose)> findHandleCloser(findHandle, &FindClose);

    DWORD error = ERROR_SUCCESS;
    while (!error) {
        const std::wstring_view name = std::data(findData.cFileName);
        if (name != L"." && name != L"..") {
            FileUtil::DirectoryEntry entry;
            entry.name = name;
            entry.isHidden = (findData.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0U;

            if (findData.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                // The listing describes the link itself. Type, size and write time are those of its target, which is
                // what std::filesystem::directory_entry reports as well.
                //
                // Symbolic links and junctions are the two tags std::filesystem::recursive_directory_iterator does not
                // descend into. It enters a directory behind any other reparse tag, and so does walkDirectory().
                entry.isLink = findData.dwReserved0 == IO_REPARSE_TAG_SYMLINK
                    || findData.dwReserved0 == IO_REPARSE_TAG_MOUNT_POINT;

                const std::filesystem::path path = directory / entry.name;
                std::error_code ec;
                const auto status = std::filesystem::status(path, ec);
                entry.isDirectory = std::filesystem::is_directory(status);
                entry.isRegularFile = std::filesystem::is_regular_file(status);

                ec.clear();
                entry.mtime = std::filesystem::last_write_time(path, ec).time_since_epoch().count();

                ec.clear();
                const auto size = entry.isDirectory ? 0 : std::filesystem::file_size(path, ec);
                entry.size = ec ? 0 : size;
            } else {
                entry.isDirectory = (findData.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
                entry.isRegularFile = !entry.isDirectory;
                entry.mtime = (static_cast<int64_t>(findData.ftLastWriteTime.dwHighDateTime) << 32)
                    | static_cast<int64_t>(findData.ftLastWriteTime.dwLowDateTime);
                if (!entry.isDirectory) {
                    entry.size = (static_cast<uint64_t>(findData.nFileSizeHigh) << 32)
                        | static_cast<uint64_t>(findData.nFileSizeLow);
                }
            }

            entries.push_back(std::move(entry));
        }

        if (!FindNextFileW(findHandle, &findData))
            error = GetLastError();
    }

    if (error != ERROR_NO_MORE_FILES) {
        throw std::filesystem::filesystem_error(
            "Unable to list directory", directory, std::error_code(static_cast<int>(error), std::system_category()));
    }

    return entries;
}

/**
 * @brief The volume GUID path of a folder: the folder's path with the mount point replaced by the volume name,
 * \\?\Volume{...}\. Empty when the volume cannot be determined.
 *
 * usvfs matches the paths of the calls it hooks against its tree by drive letter, so a volume GUID path reaches the
 * folder on disk: it is neither redirected nor merged with the files of the mods.
 */
std::filesystem::path volumeGUIDPath(const std::filesystem::path& folder)
{
    std::wstring mount(MAX_PATH, L'\0');
    if (!GetVolumePathNameW(folder.c_str(), mount.data(), MAX_PATH))
        return { };
    mount.resize(std::wcslen(mount.c_str()));

    std::wstring volume(MAX_PATH, L'\0');
    if (!GetVolumeNameForVolumeMountPointW(mount.c_str(), volume.data(), MAX_PATH))
        return { };
    volume.resize(std::wcslen(volume.c_str()));

    // a \\?\ path is taken as written, so its separators must already be backslashes
    const auto folderStr = std::filesystem::path(folder).make_preferred().wstring();
    if (!boost::istarts_with(folderStr, mount))
        return { };

    return volume + folderStr.substr(mount.size());
}

/// @brief Opens a directory for listing, INVALID_HANDLE_VALUE on failure.
HANDLE openDirectory(const std::filesystem::path& path)
{
    return CreateFileW(path.c_str(),
                       FILE_LIST_DIRECTORY,
                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                       nullptr,
                       OPEN_EXISTING,
                       FILE_FLAG_BACKUP_SEMANTICS,
                       nullptr);
}

/// @brief The identity of an open file on its volume, nothing on failure.
std::optional<FILE_ID_INFO> identityOfHandle(HANDLE handle)
{
    FILE_ID_INFO identity { };
    if (!GetFileInformationByHandleEx(handle, FileIdInfo, &identity, sizeof(identity)))
        return std::nullopt;

    return identity;
}

/// @brief Whether two directories are the same one on disk, whatever the paths that opened them (a junction, a short
/// name or a substituted drive spell the same folder differently).
bool isSameDirectory(const std::filesystem::path& first,
                     const std::filesystem::path& second)
{
    HANDLE firstHandle = openDirectory(first);
    if (firstHandle == INVALID_HANDLE_VALUE)
        return false;
    const std::unique_ptr<void, decltype(&CloseHandle)> firstCloser(firstHandle, &CloseHandle);

    HANDLE secondHandle = openDirectory(second);
    if (secondHandle == INVALID_HANDLE_VALUE)
        return false;
    const std::unique_ptr<void, decltype(&CloseHandle)> secondCloser(secondHandle, &CloseHandle);

    const auto firstIdentity = identityOfHandle(firstHandle);
    const auto secondIdentity = identityOfHandle(secondHandle);
    if (!firstIdentity || !secondIdentity)
        return false;

    return firstIdentity->VolumeSerialNumber == secondIdentity->VolumeSerialNumber
        && std::ranges::equal(firstIdentity->FileId.Identifier, secondIdentity->FileId.Identifier);
}

/**
 * @brief Lists a directory through a handle on its volume GUID path, what the directory holds on disk.
 *
 * @param volumePath Volume GUID path of the directory.
 * @param path The directory's path as the process sees it, for the links in it.
 * @return The entries, as FileUtil::listDirectory() reports them, or nothing when the directory cannot be opened.
 */
std::optional<std::vector<FileUtil::DirectoryEntry>> listDirectoryOnDisk(const std::filesystem::path& volumePath,
                                                                         const std::filesystem::path& path)
{
    HANDLE handle = openDirectory(volumePath);
    if (handle == INVALID_HANDLE_VALUE)
        return std::nullopt;
    const std::unique_ptr<void, decltype(&CloseHandle)> handleCloser(handle, &CloseHandle);

    std::vector<FileUtil::DirectoryEntry> entries;
    std::vector<std::byte> buffer(static_cast<std::size_t>(64) * 1024);
    bool isFirst = true;
    while (true) {
        if (!GetFileInformationByHandleEx(handle,
                                          isFirst ? FileIdBothDirectoryRestartInfo : FileIdBothDirectoryInfo,
                                          buffer.data(),
                                          static_cast<DWORD>(buffer.size()))) {
            if (GetLastError() == ERROR_NO_MORE_FILES)
                break;
            return std::nullopt;
        }
        isFirst = false;

        std::size_t offset = 0;
        while (true) {
            const auto* info = static_cast<const FILE_ID_BOTH_DIR_INFO*>(
                static_cast<const void*>(std::next(buffer.data(), static_cast<std::ptrdiff_t>(offset))));
            const std::wstring_view name(std::data(info->FileName), info->FileNameLength / sizeof(wchar_t));
            if (name != L"." && name != L"..") {
                FileUtil::DirectoryEntry entry;
                entry.name = name;
                entry.isHidden = (info->FileAttributes & FILE_ATTRIBUTE_HIDDEN) != 0U;

                if (info->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                    // The same as FileUtil::listDirectory(): the entry is the link, type, size and write time are
                    // its target's, and only symbolic links and junctions count as links.
                    const auto tag = static_cast<DWORD>(info->EaSize);
                    entry.isLink = tag == IO_REPARSE_TAG_SYMLINK || tag == IO_REPARSE_TAG_MOUNT_POINT;

                    const std::filesystem::path linkPath = path / entry.name;
                    std::error_code ec;
                    const auto status = std::filesystem::status(linkPath, ec);
                    entry.isDirectory = std::filesystem::is_directory(status);
                    entry.isRegularFile = std::filesystem::is_regular_file(status);

                    ec.clear();
                    entry.mtime = std::filesystem::last_write_time(linkPath, ec).time_since_epoch().count();

                    ec.clear();
                    const auto size = entry.isDirectory ? 0 : std::filesystem::file_size(linkPath, ec);
                    entry.size = ec ? 0 : size;
                } else {
                    entry.isDirectory = (info->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0U;
                    entry.isRegularFile = !entry.isDirectory;
                    entry.mtime = info->LastWriteTime.QuadPart;
                    if (!entry.isDirectory)
                        entry.size = static_cast<uint64_t>(info->EndOfFile.QuadPart);
                }

                entries.push_back(std::move(entry));
            }

            if (!info->NextEntryOffset)
                break;
            offset += info->NextEntryOffset;
        }
    }

    return entries;
}

/// @brief A lister of the folder on disk, or nothing when the folder cannot be reached through its volume GUID path.
std::optional<Platform::DirectoryLister> onDiskListerWin(const std::filesystem::path& folder)
{
    const auto volumePath = volumeGUIDPath(folder);
    if (volumePath.empty())
        return std::nullopt;

    // The volume path has to open the folder itself (the game folder may be reached through a junction or a short
    // name), which the identities of the two directories tell.
    if (!isSameDirectory(volumePath, folder))
        return std::nullopt;

    return [volumePath, folder](const std::filesystem::path& relDir) {
        return listDirectoryOnDisk(relDir.empty() ? volumePath
                                                  : volumePath / std::filesystem::path(relDir).make_preferred(),
                                   relDir.empty() ? folder : folder / relDir);
    };
}

} // namespace

extern "C" bool loadNifWithSEH(nifly::NifFile* pNif,
                               std::istream* pStream)
{
    __try {
        pNif->Load(*pStream);
        return true;
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return false;
    }
}

namespace Platform {

std::wstring toWide(unsigned codePage,
                    std::string_view str)
{
    return multiByteToWide(codePage, std::string(str));
}

std::string fromWide(unsigned codePage,
                     std::wstring_view str)
{
    return wideToMultiByte(codePage, std::wstring(str));
}

bool matchesGlob(const wchar_t* str,
                 const wchar_t* glob)
{
    return PathMatchSpecW(str, glob) != FALSE;
}

std::vector<FileUtil::DirectoryEntry> listDirectory(const std::filesystem::path& directory,
                                                    bool shouldSkipPermissionDenied)
{
    return listDirectoryWin(directory, shouldSkipPermissionDenied);
}

std::optional<DirectoryLister> onDiskLister(const std::filesystem::path& folder) { return onDiskListerWin(folder); }

std::filesystem::path knownFolder(KnownFolder folder)
{
    const GUID& folderID = folder == KnownFolder::Documents ? FOLDERID_Documents : FOLDERID_LocalAppData;
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderID, 0, nullptr, &path)))
        return { };

    std::filesystem::path outPath(path);
    CoTaskMemFree(path);
    return outPath;
}

std::wstring registryString(RegistryRoot root,
                            const std::wstring& key,
                            const std::wstring& value)
{
    HKEY rootKey = root == RegistryRoot::CurrentUser ? HKEY_CURRENT_USER : HKEY_LOCAL_MACHINE;
    DWORD size = 0;
    if (RegGetValueW(rootKey, key.c_str(), value.c_str(), RRF_RT_REG_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS)
        return { };

    std::wstring data(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(rootKey, key.c_str(), value.c_str(), RRF_RT_REG_SZ, nullptr, data.data(), &size) != ERROR_SUCCESS)
        return { };

    data.resize(wcsnlen(data.c_str(), data.size()));
    return data;
}

std::filesystem::path loadedModuleFolder(const std::wstring& moduleName)
{
    HANDLE hSnapshot = INVALID_HANDLE_VALUE;
    for (unsigned attempt = 0; attempt < moduleSnapshotMaxAttempts; ++attempt) {
        hSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, GetCurrentProcessId());
        if (hSnapshot != INVALID_HANDLE_VALUE || GetLastError() != ERROR_BAD_LENGTH)
            break;
        // Transient: the module list changed while the snapshot was taken, retry.
    }

    if (hSnapshot == INVALID_HANDLE_VALUE)
        return { };

    std::filesystem::path folder;
    MODULEENTRY32W me32 { };
    me32.dwSize = sizeof(MODULEENTRY32W);
    if (Module32FirstW(hSnapshot, &me32)) {
        do { // NOLINT(cppcoreguidelines-avoid-do-while)
            // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
            if (boost::iequals(std::wstring(me32.szModule), moduleName)) {
                // NOLINTNEXTLINE(cppcoreguidelines-pro-bounds-array-to-pointer-decay)
                folder = std::filesystem::path(me32.szExePath).parent_path();
                break;
            }
        } while (Module32NextW(hSnapshot, &me32));
    }

    CloseHandle(hSnapshot);
    return folder;
}

bool loadNIF(nifly::NifFile& nif,
             std::istream& stream)
{
    return loadNifWithSEH(&nif, &stream);
}

std::wstring errorMessage(std::int32_t hr) { return _com_error(static_cast<HRESULT>(hr)).ErrorMessage(); }

bool isFileReadError(std::int32_t hr)
{
    // DirectXTex returns the Win32 error of a file it could not open or read, and reports a file that is no DDS file
    // with E_FAIL or with the Win32 codes below. A file that is not there is not a read failure either: like a path
    // the engine cannot resolve at runtime, it is missing, not refused. Every other Win32 code is the file system's.
    if (HRESULT_FACILITY(hr) != FACILITY_WIN32)
        return false;

    switch (HRESULT_CODE(hr)) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DATA:
    case ERROR_NOT_SUPPORTED:
    case ERROR_HANDLE_EOF:
    case ERROR_FILE_TOO_LARGE:
    case ERROR_ARITHMETIC_OVERFLOW:
    case ERROR_CANNOT_MAKE:
        return false;
    default:
        return true;
    }
}

} // namespace Platform
