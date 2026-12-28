#include "common/BethesdaDirectory.hpp"

#include "pgutil/PGGamePath.hpp"
#include "util/Platform.hpp"

#include "common/BethesdaGame.hpp"
#include "util/ContainerUtil.hpp"
#include "util/FileUtil.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include <binary_io/any_stream.hpp>
#include <binary_io/memory_stream.hpp>
#include <boost/algorithm/string/case_conv.hpp>
#include <boost/algorithm/string/classification.hpp>
#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <boost/algorithm/string/split.hpp>
#include <boost/algorithm/string/trim.hpp>
#include <boost/crc.hpp>
#include <bsa/tes4.hpp>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <map>
#include <memory>
#include <mutex>
#include <shared_mutex>
#include <stdexcept>
#include <string>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <utility>
#include <vector>

BethesdaDirectory::BethesdaDirectory(BethesdaGame* bg,
                                     std::unordered_set<std::filesystem::path> foldersToMap,
                                     std::filesystem::path generatedPath)
    : m_dataDir(bg ? bg->gameDataPath() : std::filesystem::path())
    , m_generatedDir(std::move(generatedPath))
    , m_foldersToMap(std::move(foldersToMap))
    , m_bg(bg)
{
    if (!bg)
        throw std::invalid_argument("BethesdaGame is null");

    // Log starting message.
    Logger::info(L"Opening Data Folder \"{}\"", m_dataDir.wstring());
}

BethesdaDirectory::BethesdaDirectory(std::filesystem::path dataPath,
                                     std::unordered_set<std::filesystem::path> foldersToMap,
                                     std::filesystem::path generatedPath)
    : m_dataDir(std::move(dataPath))
    , m_generatedDir(std::move(generatedPath))
    , m_foldersToMap(std::move(foldersToMap))
    , m_bg(nullptr)
{
    // Log starting message.
    Logger::info(L"Opening Data Folder \"{}\"", m_dataDir.wstring());
}

//
// Constant Definitions.
//
std::vector<std::string> BethesdaDirectory::iniBSAFields()
{
    // These fields will be searched in ini files for manually specified BSA
    // loading.
    const static std::vector<std::string> fields
        = { "sResourceArchiveList", "sResourceArchiveList2", "sResourceArchiveListBeta" };

    return fields;
}

const std::vector<std::wstring>& BethesdaDirectory::extensionBlocklist()
{
    // Any file that ends with these strings will be ignored.
    // Allowed BSAs etc. to be hidden from the file map since this object is an
    // abstraction of the data directory that no longer factors BSAs for
    // downstream users.
    const static std::vector<std::wstring> extensionBlocklist = { L".bsa", L".esp", L".esl", L".esm" };

    return extensionBlocklist;
}

bool BethesdaDirectory::checkGlob(const std::wstring& str,
                                  const std::vector<std::wstring>& globList)
{
    // Convert wstring vector to const wchar_t* vector.
    std::vector<const wchar_t*> globListCstr = convertWStringToLPCWSTRVector(globList);

    // Convert wstring to const wchar_t*.
    const wchar_t* strCstr = str.c_str();

    // Check if string matches any glob.
    return std::ranges::any_of(globListCstr, [&](const wchar_t* glob) { return Platform::matchesGlob(strCstr, glob); });
}

void BethesdaDirectory::populateFileMap(bool includeBSAs,
                                        bool shouldMultithread)
{
    // Clear map before populating.
    {
        const std::unique_lock lock(m_fileMapMutex);
        m_fileMap.clear();
        m_generatedFileRestoreMap.clear();
    }

    // Archives and loose files do not depend on each other, so the archives can be read on a second thread while the
    // data folder is walked. Both add to the map in a way that lets a loose file win over an archived one, whichever
    // of the two is added first. bsaException is declared before the thread so that it outlives it if the walk throws.
    std::exception_ptr bsaException;
    std::jthread bsaThread;
    if (includeBSAs && (m_bg || m_archiveLoadOrder)) {
        if (shouldMultithread) {
            bsaThread = std::jthread([this, &bsaException] {
                try {
                    addBSAFilesToMap();
                } catch (...) {
                    bsaException = std::current_exception();
                }
            });
        } else {
            // Add BSA files to file map.
            addBSAFilesToMap();
        }
    }

    // Add loose files to file map.
    addLooseFilesToMap();

    // Anything the second thread threw is thrown from here, so a failure stops the caller like it does without it.
    if (bsaThread.joinable())
        bsaThread.join();
    if (bsaException)
        std::rethrow_exception(bsaException);
}

auto BethesdaDirectory::fileMap() const -> const std::map<std::filesystem::path,
                                                          BethesdaDirectory::BethesdaFile>&
{
    return m_fileMap;
}

std::vector<std::byte> BethesdaDirectory::file(const std::filesystem::path& relPath)
{
    // Find bsa/loose file to open.
    const BethesdaFile& file = fileFromMap(relPath);
    if (file.path.empty())
        throw std::runtime_error("File not found in file map");

    if (s_threadQueryObserver)
        s_threadQueryObserver->onGetFile(relPath, buildIdentity(file));

    if (m_fileReader) {
        // Every read goes through the installed reader, whatever the file's source.
        return m_fileReader(relPath);
    }

    std::vector<std::byte> outFileBytes;
    const std::shared_ptr<BSAFile> bsaStruct = file.bsaFile;
    if (!bsaStruct) {
        const std::filesystem::path filePath = file.isGenerated ? generatedFilePath(relPath) : file.diskPath;

        outFileBytes = FileUtil::fileBytes(filePath);
    } else {
        const std::filesystem::path bsaPath = bsaStruct->path;

        // This is a bsa archive file.
        const bsa::tes4::version& bsaVersion = bsaStruct->version;
        const bsa::tes4::archive& bsaObj = bsaStruct->archive;

        std::string parentPath = StringUtil::utf16toASCII(PGGamePath::parent(relPath.wstring()));
        std::string filename = StringUtil::utf16toASCII(PGGamePath::filename(relPath.wstring()));

        const auto& file = bsaObj[parentPath][filename];
        if (file) {
            binary_io::any_ostream aos { std::in_place_type<binary_io::memory_ostream> };
            // Read file from output stream.
            try {
                file->write(aos, bsaVersion);
            } catch (...) {
                Logger::error(L"Failed to read file: {}", relPath.wstring());
                return { };
            }

            auto& s = aos.get<binary_io::memory_ostream>();
            outFileBytes = s.rdbuf();
        } else {
            throw std::runtime_error("File not found in BSA archive");
        }
    }

    if (outFileBytes.empty())
        return { };

    return outFileBytes;
}

void BethesdaDirectory::addGeneratedFile(const std::filesystem::path& relPath)
{
    const std::unique_lock lock(m_fileMapMutex);

    const auto existingIt = m_fileMap.find(relPath);
    if (existingIt != m_fileMap.end() && !existingIt->second.isGenerated) {
        // Keep the original/native source so deletion of generated entries can restore it.
        m_generatedFileRestoreMap[relPath] = existingIt->second;
    }

    const BethesdaFile generatedFile
        = { .path = relPath, .bsaFile = nullptr, .isGenerated = true, .mtime = 0, .size = 0 };
    m_fileMap[relPath] = generatedFile;
}

void BethesdaDirectory::clearGeneratedFiles()
{
    const std::unique_lock lock(m_fileMapMutex);

    for (auto it = m_fileMap.begin(); it != m_fileMap.end();) {
        if (it->second.isGenerated) {
            const auto restoreIt = m_generatedFileRestoreMap.find(it->first);
            if (restoreIt != m_generatedFileRestoreMap.end()) {
                it->second = restoreIt->second;
                m_generatedFileRestoreMap.erase(restoreIt);
                ++it;
            } else {
                it = m_fileMap.erase(it);
            }
        } else {
            ++it;
        }
    }
}

bool BethesdaDirectory::isLooseFile(const std::filesystem::path& relPath)
{
    if (m_fileMap.empty())
        throw std::runtime_error("File map was not populated");
    const BethesdaFile file = fileFromMap(relPath);
    return !file.path.empty() && !file.bsaFile;
}

bool BethesdaDirectory::isBSAFile(const std::filesystem::path& relPath)
{
    if (m_fileMap.empty())
        throw std::runtime_error("File map was not populated");

    const BethesdaFile file = fileFromMap(relPath);
    return !file.path.empty() && file.bsaFile;
}

bool BethesdaDirectory::isFile(const std::filesystem::path& relPath)
{
    if (m_fileMap.empty())
        throw std::runtime_error("File map was not populated");

    const BethesdaFile file = fileFromMap(relPath);
    const bool exists = !file.path.empty();

    if (s_threadQueryObserver)
        s_threadQueryObserver->onIsFile(relPath, exists, exists && file.isGenerated);

    return exists;
}

auto BethesdaDirectory::buildIdentity(const BethesdaFile& file) -> FileIdentity
{
    FileIdentity identity;

    if (file.path.empty()) {
        identity.kind = FileIdentity::Kind::None;
        return identity;
    }

    if (file.isGenerated) {
        identity.kind = FileIdentity::Kind::Generated;
        return identity;
    }

    if (file.bsaFile) {
        identity.kind = FileIdentity::Kind::BSA;
        identity.bsaRelPath = file.bsaFile->relPath.wstring();
        identity.bsaMtime = file.bsaFile->mtime;
        identity.bsaSize = file.bsaFile->size;
        return identity;
    }

    identity.kind = FileIdentity::Kind::Loose;
    identity.mtime = file.mtime;
    identity.size = file.size;
    return identity;
}

auto BethesdaDirectory::fileIdentity(const std::filesystem::path& relPath) -> FileIdentity
{
    const BethesdaFile file = fileFromMap(relPath);
    return buildIdentity(file);
}

void BethesdaDirectory::setThreadFileQueryObserver(FileQueryObserver* observer) { s_threadQueryObserver = observer; }

bool BethesdaDirectory::isGenerated(const std::filesystem::path& relPath)
{
    if (m_fileMap.empty())
        throw std::runtime_error("File map was not populated");

    const BethesdaFile file = fileFromMap(relPath);
    return !file.path.empty() && file.isGenerated;
}

std::filesystem::path BethesdaDirectory::looseFileFullPath(const std::filesystem::path& relPath)
{
    if (m_fileMap.empty())
        throw std::runtime_error("File map was not populated");

    const BethesdaFile file = fileFromMap(relPath);

    if (file.isGenerated)
        return generatedFilePath(relPath);

    return file.diskPath.empty() ? m_dataDir / PGGamePath::toNative(relPath) : file.diskPath;
}

std::filesystem::path BethesdaDirectory::dataPath() const { return m_dataDir; }

std::filesystem::path BethesdaDirectory::generatedPath() const { return m_generatedDir; }

std::filesystem::path BethesdaDirectory::generatedFilePath(const std::filesystem::path& relPath) const
{
    return m_generatedDir / PGGamePath::toNative(relPath);
}

void BethesdaDirectory::addBSAFilesToMap()
{
    if (!m_bg && !m_archiveLoadOrder)
        throw std::runtime_error("BethesdaGame object is not set which is required to load BSA files");

    Logger::info("Adding BSA files to file map.");

    // Get list of BSA files.
    const std::vector<std::wstring> bsaFiles = bsaLoadOrder();

    // Loop through each BSA file.
    for (const auto& bsaName : bsaFiles) {
        // Add bsa to file map.
        addBSAToFileMap(bsaName);
    }
}

void BethesdaDirectory::addLooseFilesToMap()
{
    Logger::info("Adding loose files to file map.");

    if (m_looseFileSource) {
        // The source stands in for the listing below: the same files, the same rules.
        m_looseFileSource->forEachLooseFile([this](const LooseFile& file) {
            if (m_shouldSkipHiddenFiles && (file.isHidden || file.isInHiddenFolder))
                return;
            if (!isMappedPath(file.relPath) || !isFileAllowed(file.relPath))
                return;

            const std::filesystem::path relativePath = boost::to_lower_copy(file.relPath);
            updateFileMap(
                relativePath, nullptr, false, file.mtime, file.size, m_dataDir / PGGamePath::toNative(file.relPath));
        });
        return;
    }

    // Everything needed about an entry (hidden attribute, size, write time) comes with the directory listing, so no
    // file is queried on its own.
    const auto addEntry = [this](const std::wstring& relPath, const FileUtil::DirectoryEntry& entry) {
        // Check type of file, skip BSAs and ESPs.
        if (!isFileAllowed(entry.name))
            return;

        const std::filesystem::path relativePath = boost::to_lower_copy(relPath);
        updateFileMap(relativePath, nullptr, false, entry.mtime, entry.size, m_dataDir / PGGamePath::toNative(relPath));
    };

    // Map the top level files and walk the folders to map, matched by name in any case.
    std::vector<std::wstring> foldersToWalk;
    for (const auto& entry : FileUtil::listDirectory(m_dataDir, true)) {
        if (entry.isDirectory) {
            if (m_foldersToMap.contains(StringUtil::toLowerASCIIFast(entry.name)))
                foldersToWalk.push_back(entry.name);
            continue;
        }
        if (m_shouldSkipHiddenFiles && isHidden(entry))
            continue;

        addEntry(entry.name, entry);
    }

    for (const auto& folder : foldersToWalk) {
        const std::wstring folderPrefix = folder + L'\\';
        FileUtil::walkDirectory(
            m_dataDir / folder,
            [this, &addEntry, &folderPrefix](const std::wstring& relPath, const FileUtil::DirectoryEntry& entry) {
                if (m_shouldSkipHiddenFiles && isHidden(entry)) {
                    // If it's a directory, don't recurse into it.
                    return false;
                }

                // Only files are mapped; a directory is only walked.
                if (!entry.isDirectory)
                    addEntry(folderPrefix + relPath, entry);
                return true;
            });
    }
}

void BethesdaDirectory::addBSAToFileMap(const std::wstring& bsaName)
{
    // Log message.
    Logger::debug(L"Adding files from {} to file map.", bsaName);

    bsa::tes4::archive bsaObj;
    const std::filesystem::path bsaPath = m_dataDir / bsaName;

    // Skip BSA if it doesn't exist (can happen if it's in the ini but not in the
    // data folder).
    if (!std::filesystem::exists(bsaPath)) {
        Logger::warn(L"BSA is in INI but does not exist: {}", bsaPath.wstring());
        return;
    }

    bsa::tes4::version bsaVersion = bsa::tes4::version::tes5;
    try {
        bsaVersion = bsaObj.read(bsaPath);
    } catch (...) {
        Logger::error(L"Failed to read BSA file version: {}", bsaName);
        return;
    }

    // Archive identity (used to detect changed archives without reading their contents).
    std::error_code ec;
    const auto bsaMtime
        = static_cast<int64_t>(std::filesystem::last_write_time(bsaPath, ec).time_since_epoch().count());
    ec.clear();
    const auto bsaSizeRaw = std::filesystem::file_size(bsaPath, ec);
    const uint64_t bsaSize = ec ? 0 : bsaSizeRaw;

    // The archive is handed over to the struct, which keeps it for as long as any of its files is in the file map.
    const std::shared_ptr<BSAFile> bsaStructPtr = std::make_shared<BSAFile>(
        bsaPath, boost::to_lower_copy(bsaName), bsaVersion, std::move(bsaObj), bsaMtime, bsaSize);

    const auto& blocklist = extensionBlocklist();
    const auto containsOnlyAscii = [](std::string_view str) {
        return std::ranges::all_of(str, [](char ch) { return static_cast<unsigned char>(ch) <= asciiUpperBound; });
    };

    // Lower case paths of the files of one folder.
    std::vector<std::wstring> folderFiles;

    // Loop iterator.
    for (const auto& [folderKey, folder] : bsaStructPtr->archive) {
        // Get file entry from pointer.
        try {
            const std::string_view folderNameRaw = folderKey.name();
            const bool isFolderAscii = containsOnlyAscii(folderNameRaw);

            // Get folder name within the BSA vfs. Everything about the folder is the same for all of its files, and
            // most archived files live in folders that are not mapped at all (voices, sounds, scripts).
            std::filesystem::path folderName;
            bool isFolderMapped = false;
            std::wstring folderPrefix;
            if (isFolderAscii) {
                const std::wstring folder(folderNameRaw.begin(), folderNameRaw.end());
                folderName = folder;
                const std::wstring topFolder = folder.substr(0, folder.find(L'\\'));
                isFolderMapped = !topFolder.empty() && m_foldersToMap.contains(topFolder);
                folderPrefix = StringUtil::toLowerASCIIFast(folder + L'\\');
            }

            // Loop through files in folder.
            folderFiles.clear();
            for (const auto& [fileKey, file] : folder) {
                const std::string_view fileNameRaw = fileKey.name();
                if (!isFolderAscii || !containsOnlyAscii(fileNameRaw)) {
                    Logger::warn(L"File {}\\{} in BSA {} contains non-ascii characters",
                                 StringUtil::windows1252toUTF16(std::string(folderNameRaw)),
                                 StringUtil::windows1252toUTF16(std::string(fileNameRaw)),
                                 bsaName);

                    continue;
                }

                if (!isFolderMapped) {
                    // Skip if folder is not in the list of folders to map.
                    continue;
                }

                // Get name of file. A plain file name is appended to the folder as is; anything that operator/ would
                // treat specially (a root name or root directory) goes through it.
                std::wstring curPath;
                if (fileNameRaw.starts_with('\\') || fileNameRaw.starts_with('/')
                    || fileNameRaw.find(':') != std::string_view::npos) {
                    const std::wstring curEntry(fileNameRaw.begin(), fileNameRaw.end());
                    curPath = (folderName / curEntry).wstring();
                } else {
                    curPath = folderPrefix;
                    curPath.append(fileNameRaw.begin(), fileNameRaw.end());
                }
                StringUtil::toLowerASCIIFastInPlace(curPath);

                // Check if we should ignore this file. Only a path that ends with an ignored extension can be ignored.
                const bool hasIgnoredSuffix = std::ranges::any_of(
                    blocklist, [&curPath](const std::wstring& extension) { return curPath.ends_with(extension); });
                if (hasIgnoredSuffix && !isFileAllowed(curPath))
                    continue;

                if (!m_excludedFiles.empty() && m_excludedFiles.contains(curPath))
                    continue;

                folderFiles.push_back(std::move(curPath));
            }

            // Add to filemap. The files of a folder are neighbours in the file map, so in sorted order each one is
            // inserted right behind the previous one instead of being searched for in the whole map.
            std::ranges::sort(folderFiles);

            const std::unique_lock lock(m_fileMapMutex);
            auto hint = m_fileMap.end();
            for (auto& curPath : folderFiles) {
                const auto it = m_fileMap.try_emplace(hint, std::filesystem::path(std::move(curPath)));
                hint = std::next(it);

                // A file of a later archive replaces the one of an earlier archive. A loose file always wins over an
                // archived one, whichever of the two is added to the map first.
                auto& mapped = it->second;
                if (!mapped.path.empty() && !mapped.bsaFile)
                    continue;

                mapped = BethesdaFile {
                    .path = it->first,
                    .bsaFile = bsaStructPtr,
                    .isGenerated = false,
                    .mtime = 0,
                    .size = 0,
                };
            }
        } catch (...) {
            Logger::error(L"Failed to get file pointer from BSA: {}", bsaName);
            continue;
        }
    }
}

std::vector<std::wstring> BethesdaDirectory::bsaLoadOrder() const
{
    if (m_archiveLoadOrder) {
        // An injected order replaces the one derived from the INI files and the plugins.
        return *m_archiveLoadOrder;
    }

    if (!m_bg)
        throw std::runtime_error("BethesdaGame object is not set which is required to determine the BSA load order");

    // Get bsa files not loaded from esp (also initializes output vector).
    std::vector<std::wstring> outBSAOrder = bsaFilesFromINIs();

    // Get esp priority list.
    const std::vector<std::wstring> loadOrder = m_bg->activePlugins(true);

    // List BSA files in data directory.
    const std::vector<std::wstring> allBSAFiles = bsaFilesInDirectory();

    // Loop through each esp in the priority list.
    for (const auto& plugin : loadOrder) {
        // Add any BSAs to list.
        const std::vector<std::wstring> curFoundBSAs = findBSAFilesFromPluginName(allBSAFiles, plugin);
        ContainerUtil::concatenateVectorsWithoutDuplicates(outBSAOrder, curFoundBSAs);
    }

    // Log output.
    for (const auto& bsa : allBSAFiles)
        if (!ContainerUtil::isInVector(outBSAOrder, bsa))
            Logger::warn(L"BSA file {} not loaded by any active plugin or INI.", bsa);

    return outBSAOrder;
}

std::filesystem::path BethesdaDirectory::modLookupFile(const std::filesystem::path& relPath)
{
    // Get file.
    const BethesdaFile& file = fileFromMap(relPath);
    if (file.bsaFile)
        return file.bsaFile->relPath;

    return relPath;
}

std::vector<std::wstring> BethesdaDirectory::bsaFilesFromINIs() const
{
    // Output vector.
    std::vector<std::wstring> bsaFiles;

    // Find ini paths.
    const BethesdaGame::ININame iniLocs = m_bg->iniPaths();

    std::vector<std::filesystem::path> iniFileOrder = { iniLocs.ini, iniLocs.iniCustom };

    // Find INIs in data folder.
    for (const auto& entry :
         std::filesystem::directory_iterator(m_dataDir, std::filesystem::directory_options::skip_permission_denied)) {
        if (entry.is_regular_file() && StringUtil::toLowerASCII(entry.path().extension().wstring()) == L".ini")
            iniFileOrder.push_back(entry.path());
    }

    // Loop through each field.
    for (const auto& field : iniBSAFields()) {
        // Loop through each ini file.
        std::wstring iniVal;
        for (const auto& iniPath : iniFileOrder) {
            const std::wstring curVal = readINIValue(iniPath, L"Archive", StringUtil::asciitoUTF16(field));
            if (curVal.empty())
                continue;

            iniVal = curVal;
        }

        if (iniVal.empty())
            continue;

        // Split into components.
        std::vector<std::wstring> iniComponents;
        boost::split(iniComponents, iniVal, boost::is_any_of(","));
        for (auto& bsa : iniComponents) {
            // Remove leading/trailing whitespace.
            boost::trim(bsa);

            // Add to output.
            ContainerUtil::addUniqueElement(bsaFiles, bsa);
        }
    }

    return bsaFiles;
}

std::vector<std::wstring> BethesdaDirectory::bsaFilesInDirectory() const
{
    std::vector<std::wstring> bsaFiles;

    for (const auto& entry : std::filesystem::directory_iterator(this->m_dataDir)) {
        if (entry.is_regular_file()) {
            const auto fileExtension = entry.path().extension().wstring();
            // Only interested in BSA files.
            if (!boost::iequals(fileExtension, ".bsa"))
                continue;

            // Add to output.
            bsaFiles.push_back(entry.path().filename().wstring());
        }
    }

    return bsaFiles;
}

std::vector<std::wstring> BethesdaDirectory::findBSAFilesFromPluginName(const std::vector<std::wstring>& bsaFileList,
                                                                        const std::wstring& pluginPrefix)
{
    std::vector<std::wstring> bsaFilesFound;
    const std::wstring pluginPrefixLower = boost::to_lower_copy(pluginPrefix);

    for (const std::wstring& bsa : bsaFileList) {
        const std::wstring bsaLower = boost::to_lower_copy(bsa);
        if (bsaLower.starts_with(pluginPrefixLower)) {
            if (bsaLower == pluginPrefixLower + L".bsa") {
                // Load bsa with the plugin name before any others.
                bsaFilesFound.insert(bsaFilesFound.begin(), bsa);
                continue;
            }

            // Skip any BSAs that may start with the prefix but belong to a different.
            // Plugin.
            std::wstring afterPrefix = bsa.substr(pluginPrefix.length());

            // FIXME: Is this actually how the game handles BSA files? Example:
            // 3DNPC0.bsa, 3DNPC1.bsa, 3DNPC2.bsa are loaded, but 3DNPC -
            // textures.bsa is also loaded, whats the logic there?
            if (afterPrefix.starts_with(L' ') && !afterPrefix.starts_with(L" -"))
                continue;

            // Only the ASCII digits count ("ModA1.bsa"); iswdigit would also accept other Unicode digits.
            const bool isDigit = afterPrefix[0] >= L'0' && afterPrefix[0] <= L'9';
            if (!afterPrefix.starts_with(L' ') && !isDigit)
                continue;

            bsaFilesFound.push_back(bsa);
        }
    }

    return bsaFilesFound;
}

bool BethesdaDirectory::isMappedPath(const std::wstring& relPath) const
{
    const auto separator = relPath.find_first_of(L"\\/");
    if (separator == std::wstring::npos)
        return true;

    return m_foldersToMap.contains(StringUtil::toLowerASCIIFast(relPath.substr(0, separator)));
}

bool BethesdaDirectory::isFileAllowed(const std::filesystem::path& filePath)
{
    std::wstring fileExtension = filePath.extension().wstring();
    boost::algorithm::to_lower(fileExtension);

    return !ContainerUtil::isInVector(extensionBlocklist(), fileExtension);
}

void BethesdaDirectory::setFileReader(FileReader reader) { m_fileReader = std::move(reader); }

void BethesdaDirectory::setLooseFileSource(const LooseFileSource* source) { m_looseFileSource = source; }

void BethesdaDirectory::setArchiveLoadOrder(std::vector<std::wstring> archives)
{
    m_archiveLoadOrder = std::move(archives);
}

void BethesdaDirectory::dropArchiveContents()
{
    const std::unique_lock lock(m_fileMapMutex);
    for (auto& [path, file] : m_fileMap)
        if (file.bsaFile)
            file.bsaFile->archive.clear();
}

void BethesdaDirectory::setShouldSkipHiddenFiles(bool shouldSkip) { m_shouldSkipHiddenFiles = shouldSkip; }

void BethesdaDirectory::setFoldersToMap(std::unordered_set<std::filesystem::path> foldersToMap)
{
    m_foldersToMap = std::move(foldersToMap);
}

void BethesdaDirectory::setExcludedFiles(std::unordered_set<std::filesystem::path> files)
{
    m_excludedFiles = std::move(files);
}

// Helpers.

bool BethesdaDirectory::isPathAscii(const std::filesystem::path& path)
{
    return std::ranges::all_of(path.wstring(), [](wchar_t wc) { return wc <= asciiUpperBound; });
}

auto BethesdaDirectory::fileFromMap(const std::filesystem::path& filePath) -> BethesdaFile
{
    // const filesystem::path lowerPath = getAsciiPathLower(filePath);

    const std::shared_lock lock(m_fileMapMutex);
    const auto it = m_fileMap.find(filePath);
    if (it == m_fileMap.end()) {
        return BethesdaFile {
            .path = std::filesystem::path(),
            .bsaFile = nullptr,
            .isGenerated = false,
            .mtime = 0,
            .size = 0,
        };
    }

    return it->second;
}

void BethesdaDirectory::updateFileMap(const std::filesystem::path& filePath,
                                      std::shared_ptr<BethesdaDirectory::BSAFile> bsaFile,
                                      const bool& isGenerated,
                                      const int64_t& mtime,
                                      const uint64_t& size,
                                      const std::filesystem::path& diskPath)
{
    // const filesystem::path lowerPath = getAsciiPathLower(filePath);

    if (!m_excludedFiles.empty() && m_excludedFiles.contains(filePath))
        return;

    const std::unique_lock lock(m_fileMapMutex);

    const BethesdaFile newBFile = { .path = filePath,
                                    .bsaFile = std::move(bsaFile),
                                    .isGenerated = isGenerated,
                                    .mtime = mtime,
                                    .size = size,
                                    .diskPath = diskPath };

    const auto [it, isNew] = m_fileMap.try_emplace(filePath, newBFile);
    if (isNew)
        return;

    // An archived file never replaces a loose file. Archives can be read while the loose files are mapped, so the two
    // are added in either order.
    if (newBFile.bsaFile && !it->second.bsaFile)
        return;

    it->second = newBFile;
}

bool BethesdaDirectory::isFileInBSA(const std::filesystem::path& file,
                                    const std::vector<std::wstring>& bsaFiles)
{
    if (m_fileMap.empty())
        throw std::runtime_error("File map was not populated");

    BethesdaFile const bethFile = fileFromMap(file);
    if (bethFile.bsaFile) {
        std::filesystem::path const bsaFilepath = bethFile.bsaFile->path.filename();
        const std::wstring bsaFilename = bsaFilepath.wstring();

        if (std::ranges::any_of(
                bsaFiles, [&bsaFilename](std::wstring const& file) { return boost::iequals(file, bsaFilename); })) {
            return true;
        }
    }
    return false;
}

std::vector<const wchar_t*> BethesdaDirectory::convertWStringToLPCWSTRVector(const std::vector<std::wstring>& original)
{
    std::vector<const wchar_t*> output(original.size());
    for (size_t i = 0; i < original.size(); i++)
        output[i] = original[i].c_str();

    return output;
}

bool BethesdaDirectory::checkGlob(const wchar_t* const& str,
                                  const wchar_t*& winningGlob,
                                  const std::vector<const wchar_t*>& globList)
{
    if (!boost::equals(winningGlob, L"") && Platform::matchesGlob(str, winningGlob)) {
        // No winning glob, check all globs.
        return true;
    }

    for (const auto& glob : globList) {
        if (glob != winningGlob && Platform::matchesGlob(str, glob)) {
            winningGlob = glob;
            return true;
        }
    }

    return false;
}

bool BethesdaDirectory::isHidden(const FileUtil::DirectoryEntry& entry)
{
    // Check if file is hidden in filesystem.
    if (entry.isHidden)
        return true;

    // Check if file is a dotfile.
    if (entry.name.starts_with(L'.'))
        return true;

    // Check if file ends in .mohidden (MO2 hidden file).
    if (boost::iequals(std::filesystem::path(entry.name).extension().wstring(), ".mohidden"))
        return true;

    return false;
}

std::wstring BethesdaDirectory::readINIValue(const std::filesystem::path& iniPath,
                                             const std::wstring& section,
                                             const std::wstring& key)
{
    if (!std::filesystem::exists(iniPath))
        return L"";

    std::ifstream f(iniPath);
    if (!f.is_open())
        return L"";

    std::string curLine;
    std::string curSection;
    bool foundSection = false;

    while (getline(f, curLine)) {
        boost::trim(curLine);

        // Ignore comments.
        if (curLine.empty() || curLine[0] == ';' || curLine[0] == '#')
            continue;

        // Check if it's a section.
        if (curLine.front() == '[' && curLine.back() == ']') {
            curSection = curLine.substr(1, curLine.size() - 2);
            continue;
        }

        // Check if it's the correct section.
        if (boost::iequals(curSection, section))
            foundSection = true;

        if (!boost::iequals(curSection, section)) {
            // Exit if already checked section.
            if (foundSection)
                break;
            continue;
        }

        // Check key.
        const size_t pos = curLine.find('=');
        if (pos != std::string::npos) {
            // Found key value pair.
            std::string curKey = curLine.substr(0, pos);
            boost::trim(curKey);
            if (boost::iequals(curKey, key)) {
                std::string curValue = curLine.substr(pos + 1);
                boost::trim(curValue);
                return StringUtil::utf8toUTF16(curValue);
            }
        }
    }

    return L"";
}
