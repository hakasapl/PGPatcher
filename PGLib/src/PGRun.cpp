#include "PGRun.hpp"

#include "PGConfig.hpp"
#include "PGD3D.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGModManager.hpp"
#include "PGPatcher.hpp"
#include "PGPlugin.hpp"
#include "PGRunCache.hpp"
#include "common/BethesdaGame.hpp"
#include "common/MO2DataFolder.hpp"
#include "patchers/PatcherMeshPostFixSSS.hpp"
#include "patchers/PatcherMeshPostHairFlowMap.hpp"
#include "patchers/PatcherMeshPostRestoreDefaultShaders.hpp"
#include "patchers/PatcherMeshPreFixMeshLighting.hpp"
#include "patchers/PatcherMeshPreFixTextureSlotCount.hpp"
#include "patchers/PatcherMeshPreStockMarker.hpp"
#include "patchers/PatcherMeshShaderComplexMaterial.hpp"
#include "patchers/PatcherMeshShaderDefault.hpp"
#include "patchers/PatcherMeshShaderTransformParallaxToCM.hpp"
#include "patchers/PatcherMeshShaderTruePBR.hpp"
#include "patchers/PatcherMeshShaderVanillaParallax.hpp"
#include "patchers/PatcherTextureHookConvertToCM.hpp"
#include "patchers/PatcherTextureHookFixSSS.hpp"
#include "patchers/base/PatcherUtil.hpp"
#include "util/ExceptionHandler.hpp"
#include "util/FileUtil.hpp"
#include "util/HashUtil.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"
#include "util/TaskQueue.hpp"

#include <boost/algorithm/string/join.hpp>
#include <boost/algorithm/string/predicate.hpp>
#include <miniz.h>
#include <miniz_zip.h>
#include <nlohmann/json.hpp>
#include <spdlog/logger.h>
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>
#include <spdlog/spdlog.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <system_error>
#include <vector>

namespace {

constexpr unsigned maxLogSize = 10490000; // 10 MB
constexpr unsigned maxLogFiles = 1000;

std::function<void(size_t,
                   size_t)>
stepProgressCallback(PGRunProgress& progress)
{
    return [&progress](size_t completed, size_t total) {
        progress.setStepProgress(static_cast<int>(completed), static_cast<int>(total), true);
    };
}

[[nodiscard]] bool addFileToZip(mz_zip_archive& zip,
                                const std::filesystem::path& filePath,
                                const std::filesystem::path& zipPath)
{
    // Ignore Zip file itself.
    if (filePath == zipPath)
        return true;

    // A file that cannot be read has no bytes.
    const std::vector<std::byte> buffer = FileUtil::fileBytes(filePath);
    if (buffer.size() != std::filesystem::file_size(filePath)) {
        Logger::critical(L"Error reading file for output zip: {}", filePath.wstring());
        return false;
    }

    const std::filesystem::path relativePath = filePath.lexically_relative(PGGlobals::pgd()->generatedPath());

    // Build ZIP path directly with forward slashes.
    std::string relativeFilePathUTF8;
    bool first = true;
    for (const auto& part : relativePath) {
        if (!first)
            relativeFilePathUTF8 += '/';
        first = false;
        relativeFilePathUTF8 += StringUtil::utf16toUTF8(part.wstring());
    }

    // Add file to Zip.
    if (!mz_zip_writer_add_mem(&zip, relativeFilePathUTF8.c_str(), buffer.data(), buffer.size(), MZ_NO_COMPRESSION)) {
        Logger::critical("Error creating output zip file");
        return false;
    }

    return true;
}

/**
 * @brief Zips a folder, without leaving an incomplete archive behind when it fails.
 *
 * @return true only when the archive holds every file and was written completely
 */
[[nodiscard]] bool zipDirectory(const std::filesystem::path& dirPath,
                                const std::filesystem::path& zipPath)
{
    mz_zip_archive zip;

    // Init to 0.
    memset(&zip, 0, sizeof(zip));

    // Check if file already exists and delete.
    if (std::filesystem::exists(zipPath)) {
        Logger::info(L"Deleting existing output Zip file: {}", zipPath.wstring());
        std::filesystem::remove(zipPath);
    }

    // Initialize file.
    const auto zipPathUTF8 = zipPath.u8string();
    const std::string zipPathString(zipPathUTF8.begin(), zipPathUTF8.end());
    if (!mz_zip_writer_init_file(&zip, zipPathString.c_str(), 0)) {
        Logger::critical(L"Error creating Zip file: {}", zipPath.wstring());
        return false;
    }
    std::unique_ptr<mz_zip_archive, decltype(&mz_zip_writer_end)> zipCloser(&zip, &mz_zip_writer_end);

    // Add each file in directory to Zip.
    bool isComplete = true;
    for (const auto& entry : std::filesystem::recursive_directory_iterator(dirPath)) {
        if (std::filesystem::is_regular_file(entry.path()) && !addFileToZip(zip, entry.path(), zipPath)) {
            isComplete = false;
            break;
        }
    }

    // Finalize Zip. Closing it writes what is still buffered, which can fail as well.
    if (isComplete) {
        isComplete = mz_zip_writer_finalize_archive(&zip) != MZ_FALSE;
        isComplete = mz_zip_writer_end(zipCloser.release()) != MZ_FALSE && isComplete;
        if (!isComplete)
            Logger::critical(L"Error finalizing Zip archive: {}", zipPath.wstring());
    }
    zipCloser.reset();

    if (!isComplete) {
        std::error_code ec;
        std::filesystem::remove(zipPath, ec);
    }

    return isComplete;
}

void deployDynamicCubemapFile(const std::filesystem::path& outputDir,
                              const std::filesystem::path& exePath)
{
    Logger::info("Installing default dynamic cubemap file");

    // Create Directory.
    const std::filesystem::path outputCubemapPath
        = outputDir / PatcherMeshShaderComplexMaterial::s_dynCubemapPath.parent_path();
    std::filesystem::create_directories(outputCubemapPath);

    const std::filesystem::path assetPath = std::filesystem::path(exePath) / "assets/dynamic1pxcubemap_black.dds";
    const std::filesystem::path outputPath
        = std::filesystem::path(outputDir) / PatcherMeshShaderComplexMaterial::s_dynCubemapPath;

    // Move File.
    std::filesystem::copy_file(assetPath, outputPath, std::filesystem::copy_options::overwrite_existing);

    // Add any files to ignore as generated files.
    PGGlobals::pgd()->addGeneratedFile(PatcherMeshShaderComplexMaterial::s_dynCubemapPath);
}

constexpr auto numPreparingSteps = 10;
constexpr auto numFinalizingSteps = 5;
constexpr auto numTotalSteps = 6;

/**
 * @brief Fingerprint of every run setting that influences what is written for a mesh.
 *
 * When this differs from the fingerprint stored in the update cache, every mesh is re-patched (the classification
 * caches, which do not depend on settings, are still reused). Settings that only influence plugin saving or logging
 * are excluded on purpose.
 */
uint64_t computeConfigFingerprint(const PGParams& params,
                                  const PGRun::Options& options)
{
    HashUtil::Fnv1a64 hasher;

    hasher.add(std::string(PG_FULL_VERSION));

    hasher.add(params.game.type);
    hasher.add(StringUtil::toLowerASCII(params.game.dir.wstring()));

    hasher.add(params.modManager.type);
    hasher.add(StringUtil::toLowerASCII(params.modManager.mo2InstanceDir.wstring()));

    hasher.add(params.processing.enableModDevMode);
    hasher.add(params.processing.isPGLiteMode);
    hasher.add(params.processing.shouldPatchShapeData);

    std::vector<uint8_t> recTypes;
    for (const auto& recType : params.processing.allowedModelRecordTypes)
        recTypes.push_back(static_cast<uint8_t>(recType));
    std::ranges::sort(recTypes);
    hasher.add(static_cast<uint64_t>(recTypes.size()));
    for (const auto& recType : recTypes)
        hasher.add(recType);

    hasher.add(static_cast<uint64_t>(params.processing.vanillaBSAList.size()));
    for (const auto& bsa : params.processing.vanillaBSAList)
        hasher.add(StringUtil::toLowerASCII(bsa));

    hasher.add(static_cast<uint64_t>(params.processing.textureMaps.size()));
    for (const auto& [texture, type] : params.processing.textureMaps) {
        hasher.add(StringUtil::toLowerASCII(texture));
        hasher.add(type);
    }

    hasher.add(static_cast<uint64_t>(params.processing.allowList.size()));
    for (const auto& entry : params.processing.allowList)
        hasher.add(StringUtil::toLowerASCII(entry));

    hasher.add(static_cast<uint64_t>(params.processing.blockList.size()));
    for (const auto& entry : params.processing.blockList)
        hasher.add(StringUtil::toLowerASCII(entry));

    hasher.add(params.prePatcher.isFixMeshLightingEnabled);
    hasher.add(params.shaderPatcher.isParallaxEnabled);
    hasher.add(params.shaderPatcher.isComplexMaterialEnabled);
    hasher.add(params.shaderPatcher.isTruePBREnabled);
    hasher.add(params.shaderTransforms.isParallaxToCMEnabled);
    hasher.add(params.postPatcher.disablePrePatchedMaterials);
    hasher.add(params.postPatcher.isFixSSSEnabled);
    hasher.add(params.postPatcher.isHairFlowMapEnabled);
    hasher.add(params.globalPatcher.isRecalculateBoundsEnabled);

    hasher.add(options.considerAllMeshes);
    hasher.add(options.disableDynCubemap);
    hasher.add(options.forceAlwaysCM);
    hasher.add(options.excludeFacegens);

    return hasher.value();
}

/**
 * @brief Fingerprint of the active plugin load order: plugin names in order plus each plugin's size and write time.
 */
uint64_t computePluginFingerprint(const BethesdaGame& bg,
                                  const std::vector<std::wstring>& activePlugins)
{
    HashUtil::Fnv1a64 hasher;
    hasher.add(bg.gameType());
    hasher.add(static_cast<uint64_t>(activePlugins.size()));

    for (const auto& plugin : activePlugins) {
        hasher.add(StringUtil::toLowerASCII(plugin));

        const auto pluginPath = bg.gameDataPath() / plugin;
        std::error_code ec;
        const auto mtime = std::filesystem::last_write_time(pluginPath, ec);
        if (ec) {
            hasher.add(static_cast<uint8_t>(0));
            continue;
        }

        hasher.add(static_cast<uint8_t>(1));
        hasher.add(static_cast<int64_t>(mtime.time_since_epoch().count()));

        ec.clear();
        const auto size = std::filesystem::file_size(pluginPath, ec);
        hasher.add(static_cast<uint64_t>(ec ? 0 : size));
    }

    return hasher.value();
}

} // namespace

PGRun::Session::Session(const PGParams& params,
                        const std::filesystem::path& appDataDir,
                        const std::filesystem::path& documentsDir)
    : m_bg(params.game.type,
           params.game.dir,
           appDataDir,
           documentsDir)
    , m_pgmm(params.modManager.type)
    , m_pgd(&m_bg,
            params.output.dir)
{
    PGGlobals::setBG(&m_bg);
    PGGlobals::setPGMM(&m_pgmm);
    PGGlobals::setPGD(&m_pgd);
    PGGlobals::setPGD3D(&m_pgd3d);
}

bool PGRun::prepare(const Options& options,
                    const PGParams& params,
                    bool updateOutput,
                    const std::filesystem::path& exePath,
                    PGRunProgress& progress)
{
    const auto progressCallback = stepProgressCallback(progress);

    // Initialize "Preparing" Step.
    progress.setMainLabel("progress.steps.preparing");
    progress.setStepLabel("");
    progress.setMainProgress(0, numTotalSteps);
    progress.setStepProgress(0, numPreparingSteps, false);

    auto* bg = PGGlobals::bg();
    auto* pgd = PGGlobals::pgd();
    auto* pgd3d = PGGlobals::pgD3D();
    auto* pgmm = PGGlobals::pgmm();

    // A configured instance whose profile is not the game's (PGPatcher runs under another instance or profile) would
    // attribute the mods wrongly. The game's Plugins.txt is the profile's only through the virtual file system.
    if (params.modManager.type == PGModManager::ModManagerType::ModOrganizer2
        && !params.modManager.mo2InstanceDir.empty() && !PGModManager::mo2DirFromUSVFS().empty()
        && !PGModManager::matchesActivePlugins(params.modManager.mo2InstanceDir, bg->pluginsFile())) {
        Logger::warn(L"The active plugins of the Mod Organizer 2 instance {} are not the game's: PGPatcher runs under "
                     L"another instance or profile; set the instance it runs under in the launcher",
                     params.modManager.mo2InstanceDir.wstring());
    }

    //
    // GPU INITIALIZATION.
    //
    progress.setStepLabel("progress.steps.initGpu");

    // Nothing uses the GPU before the file map is populated, so it is initialized in the background until then.
    // The task sets isGPUReady, which is read once the queue has been shut down. It is declared before the queue so
    // that it outlives the worker thread on every way out of this function.
    bool isGPUReady = false;
    TaskQueue gpuInit;
    const auto initGPUTask = [pgd3d, &isGPUReady] {
        // Check if GPU needs to be initialized.
        Logger::info("Initializing GPU");
        if (!pgd3d->initGPU()) {
            Logger::critical("Failed to initialize GPU. Exiting.");
            return;
        }

        if (!pgd3d->initShaders()) {
            Logger::critical("Failed to initialize internal shaders. Exiting.");
            return;
        }

        isGPUReady = true;
    };
    if (params.processing.multithread)
        gpuInit.queueTask(initGPUTask);
    else
        initGPUTask();

    progress.setStepProgress(1, numPreparingSteps, false);
    //
    // END GPU INITIALIZATION.
    //

    //
    // OUTPUT DIRECTORY INITIALIZATION.
    //
    progress.setStepLabel("progress.steps.outputDir");

    // Print output location.
    Logger::info(L"PGPatcher output directory: {}", params.output.dir.wstring());

    // Create output directory.
    try {
        if (std::filesystem::create_directories(params.output.dir))
            Logger::debug(L"Output directory created: {}", params.output.dir.wstring());
    } catch (const std::filesystem::filesystem_error& e) {
        Logger::critical("Failed to create output directory: {}", e.what());
        return false;
    }

    // If output dir is the same as data dir meshes might get overwritten.
    if (std::filesystem::equivalent(params.output.dir, pgd->dataPath())) {
        Logger::critical("Output directory cannot be the same directory as your data folder. "
                         "Exiting.");
        return false;
    }

    // If output dir is a subdirectory of data dir vfs issues can occur.
    if (boost::istarts_with(params.output.dir.wstring(), bg->gameDataPath().wstring() + L"\\")) {
        Logger::critical("Output directory cannot be a subdirectory of your data folder. Exiting.");
        return false;
    }

    // Update cache: "Update Output" re-patches only what changed since the previous output in the output directory,
    // "Start Patching" regenerates everything. Zipped outputs are always generated from scratch and leave no cache.
    if (updateOutput && params.output.zip)
        Logger::warn("Zip output is enabled, so the previous output cannot be updated and is generated from scratch");

    // Nothing reads the cache before the file map is populated, so a previous output is loaded in the background
    // until then.
    TaskQueue cacheInit;
    const auto initCacheTask = [&params, &options, &updateOutput] {
        PGRunCache::initialize(params.output.dir / PGRunCache::s_cacheFilename, !params.output.zip, !updateOutput);
        PGRunCache::setConfigFingerprint(computeConfigFingerprint(params, options));
    };
    if (params.processing.multithread)
        cacheInit.queueTask(initCacheTask);
    else
        initCacheTask();

    progress.setStepProgress(2, numPreparingSteps, false);
    //
    // END OUTPUT DIRECTORY INITIALIZATION.
    //

    //
    // PlUGIN VALIDATION.
    //
    progress.setStepLabel("progress.steps.validatingPlugins");

    // Check if dyndolod.esp exists.
    const auto activePlugins = bg->activePlugins(false, true);
    if (std::ranges::find(activePlugins, L"dyndolod.esp") != activePlugins.end()) {
        Logger::critical(
            "DynDoLOD and TexGen outputs must be disabled prior to running PGPatcher. It is recommended to "
            "generate LODs after running PGPatcher with the PGPatcher output enabled.");
        return false;
    }

    // Log active plugins.
    const std::wstring loadOrderStr = boost::algorithm::join(activePlugins, L",");
    Logger::debug(L"Active Plugin Load Order: {}", loadOrderStr);

    // Update cache: mesh uses can be reused from the previous run if no plugin changed. The cache is given the
    // fingerprint once it has been loaded.
    const auto pluginFingerprint = computePluginFingerprint(*bg, activePlugins);

    progress.setStepProgress(3, numPreparingSteps, false);
    //
    // END PLUGIN VALIDATION.
    //

    //
    // PLUGIN INITIALIZATION.
    //
    progress.setStepLabel("progress.steps.initPluginPatching");

    TaskQueue pluginInit;

    // Init PGP library.
    Logger::info("Initializing plugin patching");
    if (params.processing.multithread) {
        pluginInit.queueTask([&bg, &exePath, &params] {
            PGPlugin::initialize(*bg, exePath, params.output.pluginLang);
            PGPlugin::populateObjs(params.output.dir / "PGPatcher.esp");
        });
    } else {
        PGPlugin::initialize(*bg, exePath, params.output.pluginLang);
        PGPlugin::populateObjs(params.output.dir / "PGPatcher.esp");
    }

    progress.setStepProgress(4, numPreparingSteps, false);
    //
    // END PLUGIN INITIALIZATION.
    //

    //
    // MOD MANAGER INITIALIZATION.
    //
    progress.setStepLabel("progress.steps.initModManager");

    // Populate mod info.
    nlohmann::json modJSON;
    const auto modListFile = PGConfig::modConfigFile();
    if (FileUtil::getJSON(modListFile, modJSON))
        pgmm->loadJSON(modJSON);

    // Under MO2's virtual file system the view of an instance (its mod folders, listed in parallel, and the real data
    // folder) is also the file map's source, since listing the data folder through usvfs merges it file by file: the
    // configured instance's view when that instance is the one PGPatcher runs under, else the view of the instance
    // that launched PGPatcher (PGModManager::fileMapInstanceDir), whatever the configured mod manager, else the
    // listing as before. The configured MO2 instance's view is the mod list's in every case, and outlives the task
    // queue that fills it.
    const bool isMO2Configured = params.modManager.type == PGModManager::ModManagerType::ModOrganizer2
        && !params.modManager.mo2InstanceDir.empty();
    const auto mo2Dir = PGModManager::mo2DirFromUSVFS();
    const auto fileMapInstanceDir = PGModManager::fileMapInstanceDir(
        isMO2Configured ? params.modManager.mo2InstanceDir : std::filesystem::path(), bg->pluginsFile());
    std::error_code ec;
    const bool isConfiguredTheFileMaps = isMO2Configured && !fileMapInstanceDir.empty()
        && std::filesystem::equivalent(fileMapInstanceDir, params.modManager.mo2InstanceDir, ec);
    if (!fileMapInstanceDir.empty()) {
        Logger::info(L"The file map is built from the Mod Organizer 2 instance {}", fileMapInstanceDir.wstring());
    } else if (!mo2Dir.empty()) {
        Logger::info("The file map is listed through Mod Organizer 2's virtual file system, no known instance is the "
                     "one PGPatcher runs under");
    }
    std::unique_ptr<MO2DataFolder> mo2View;
    bool didPopulateMods = true;
    TaskQueue modManagerInit;

    if (isMO2Configured) {
        // Make sure running is USVFS.
        if (!options.ignoreMO2Check && mo2Dir.empty()) {
            Logger::critical("Please verify that you are launching PGPatcher from MO2, VFS not detected.");
            return false;
        }

        const auto populateMO2 = [&pgmm, &params, &bg, &mo2View, &didPopulateMods, isConfiguredTheFileMaps] {
            mo2View = std::make_unique<MO2DataFolder>(
                MO2DataFolder::read(params.modManager.mo2InstanceDir,
                                    bg->gameDataPath(),
                                    {
                                        .foldersToMap = PGGlobals::s_foldersToMap,
                                        .shouldMultithread = params.processing.multithread,
                                        .shouldListDataFolder = isConfiguredTheFileMaps,
                                    }));
            didPopulateMods = pgmm->populateModFileMapMO2(*mo2View, params.output.dir);
        };
        if (params.processing.multithread)
            modManagerInit.queueTask(populateMO2);
        else
            populateMO2();
    } else if (params.modManager.type == PGModManager::ModManagerType::Vortex) {
        // Vortex.
        if (params.processing.multithread)
            modManagerInit.queueTask([&pgmm, &bg] { pgmm->populateModFileMapVortex(bg->gameDataPath()); });
        else
            pgmm->populateModFileMapVortex(bg->gameDataPath());
    }

    progress.setStepProgress(5, numPreparingSteps, false);
    //
    // END MOD MANAGER INITIALIZATION.
    //

    //
    // POPULATING FILE MAP.
    //
    progress.setStepLabel("progress.steps.populatingFileMap");

    // Init file map, from a view when an instance's one is what the virtual file system serves: the configured
    // instance's (read by the mod manager task; a read that failed is latched and stops the preparation below), or
    // the one of the instance that launched PGPatcher, read here.
    std::unique_ptr<MO2DataFolder> fileMapView;
    if (!fileMapInstanceDir.empty()) {
        if (isConfiguredTheFileMaps) {
            // Joined, as the other queues are.
            modManagerInit.waitForCompletion();
            modManagerInit.shutdown();
            if (mo2View)
                pgd->setLooseFileSource(mo2View.get());
        } else {
            try {
                fileMapView = std::make_unique<MO2DataFolder>(MO2DataFolder::read(
                    fileMapInstanceDir,
                    bg->gameDataPath(),
                    { .foldersToMap = PGGlobals::s_foldersToMap, .shouldMultithread = params.processing.multithread }));
                pgd->setLooseFileSource(fileMapView.get());
            } catch (const std::exception& e) {
                Logger::warn("Unable to read the Mod Organizer 2 instance that launched PGPatcher, the data folder is "
                             "listed through the virtual file system: {}",
                             e.what());
            }
        }
    }
    pgd->populateFileMap(true, params.processing.multithread);
    pgd->setLooseFileSource(nullptr);

    // The GPU and the update cache are needed from here on.
    gpuInit.waitForCompletion();
    gpuInit.shutdown();
    cacheInit.waitForCompletion();
    cacheInit.shutdown();
    if (ExceptionHandler::hasException()) {
        // A worker thread's exception is latched instead of thrown here. The preparation stops before the patch phase
        // deletes the previous output; the main thread reports the exception once the dialog closes.
        return false;
    }
    if (!isGPUReady) {
        // GPU initialization failed, which the task has reported, or it never ran. Either way the preparation ends
        // here, like it did when the GPU was initialized on this thread.
        return false;
    }

    PGRunCache::setPluginFingerprint(pluginFingerprint);

    // Update cache: texture metadata of unchanged textures does not need to be read again.
    PGRunCache::seedTextureMetadata();

    progress.setStepProgress(6, numPreparingSteps, false);
    //
    // END POPULATING FILE MAP.
    //

    //
    // VALIDATING DATA FILES.
    //
    progress.setStepLabel("progress.steps.validatingDataFiles");

    // Check if PGPatcheroutput already exists in data directory.
    // FIXME: Check using PGD instead.
    const std::filesystem::path pgStateFilePath = bg->gameDataPath() / "ParallaxGen_Diff.json";
    if (std::filesystem::exists(pgStateFilePath)) {
        Logger::critical("PGPatcher meshes exist in your data directory, please delete before "
                         "re-running.");
        return false;
    }

    // Check if VRAMR Output is enabled.
    if (params.modManager.type != PGModManager::ModManagerType::None && pgd->isFile("vramroutput.tmp")) {
        Logger::critical("Please disable VRAMr output mod before running PGPatcher.");
        return false;
    }

    progress.setStepProgress(7, numPreparingSteps, false);
    //
    // END VALIDATING DATA FILES.
    //

    //
    // PATCHER INITIALIZATION.
    //
    progress.setStepLabel("progress.steps.initPatchers");

    // Create patcher factory.
    PatcherUtil::PatcherMeshSet meshPatchers;
    // The stock marker reverts pre-patched shapes to stock, so it has to run before every other patcher. In PGLite
    // mode it also records the stock state of every patched shape, which PGLite reverts the output's meshes from.
    meshPatchers.prePatchers.emplace_back(PatcherMeshPreStockMarker::factory());
    PatcherMeshPreStockMarker::loadOptions(params.processing.isPGLiteMode);
    if (params.prePatcher.isFixMeshLightingEnabled) {
        Logger::debug("Adding Mesh Lighting Fix pre-patcher");
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixMeshLighting::factory());
    }
    if (params.shaderPatcher.isParallaxEnabled || params.shaderPatcher.isComplexMaterialEnabled
        || params.shaderPatcher.isTruePBREnabled || params.postPatcher.isHairFlowMapEnabled) {
        // The slot count fix is only needed for patchers that write slots a short texture set does not have.
        Logger::debug("Adding Texture Slot Count Fix pre-patcher");
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixTextureSlotCount::factory());
    }

    meshPatchers.shaderPatchers.emplace(PatcherMeshShaderDefault::shaderType(), PatcherMeshShaderDefault::factory());
    if (params.shaderPatcher.isParallaxEnabled) {
        Logger::debug("Adding Parallax shader patcher");
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderVanillaParallax::shaderType(),
                                            PatcherMeshShaderVanillaParallax::factory());
    }
    if (params.shaderPatcher.isComplexMaterialEnabled) {
        Logger::debug("Adding Complex Material shader patcher");
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderComplexMaterial::shaderType(),
                                            PatcherMeshShaderComplexMaterial::factory());
        PatcherMeshShaderComplexMaterial::loadOptions(options.disableDynCubemap);
    }
    if (params.shaderPatcher.isTruePBREnabled) {
        Logger::debug("Adding True PBR shader patcher");
        meshPatchers.shaderPatchers.emplace(PatcherMeshShaderTruePBR::shaderType(),
                                            PatcherMeshShaderTruePBR::factory());
        PatcherMeshShaderTruePBR::loadOptions(true, params.processing.enableModDevMode);
    }
    if (params.shaderTransforms.isParallaxToCMEnabled) {
        Logger::debug("Adding Parallax to Complex Material shader transform patcher");
        meshPatchers.shaderTransformPatchers[PatcherMeshShaderTransformParallaxToCM::fromShader()]
            = { PatcherMeshShaderTransformParallaxToCM::toShader(), PatcherMeshShaderTransformParallaxToCM::factory() };
        PatcherMeshShaderTransformParallaxToCM::loadOptions(!options.forceAlwaysCM);

        // Initialize patcher hooks.
        if (!PatcherTextureHookConvertToCM::initShader()) {
            Logger::critical("Failed to initialize ConvertToCM shader");
            return false;
        }
    }
    if (params.postPatcher.disablePrePatchedMaterials) {
        Logger::debug("Adding Disable Pre-Patched Materials post-patcher");
        meshPatchers.postPatchers.emplace_back(PatcherMeshPostRestoreDefaultShaders::factory());
    }
    if (params.postPatcher.isFixSSSEnabled) {
        Logger::debug("Adding SSS fix post-patcher");
        meshPatchers.postPatchers.emplace_back(PatcherMeshPostFixSSS::factory());

        if (!PatcherTextureHookFixSSS::initShader()) {
            Logger::critical("Failed to initialize FixSSS shader");
            return false;
        }
    }
    if (params.postPatcher.isHairFlowMapEnabled) {
        Logger::debug("Adding Hair Flow Map post-patcher");
        meshPatchers.postPatchers.emplace_back(PatcherMeshPostHairFlowMap::factory());
    }

    const PatcherUtil::PatcherTextureSet texPatchers;
    PGPatcher::loadPatchers(meshPatchers, texPatchers);

    progress.setStepProgress(8, numPreparingSteps, false);
    //
    // END PATCHER INITIALIZATION.
    //

    progress.setStepLabel("progress.steps.waitPluginInit");

    // Plugins required for map files.
    pluginInit.waitForCompletion();
    pluginInit.shutdown();
    if (ExceptionHandler::hasException())
        return false;

    progress.setStepProgress(9, numPreparingSteps, false);

    //
    // END OUTPUT DIRECTORY CLEANUP.
    //

    progress.setStepLabel("progress.steps.waitModManagerInit");

    // Mods required for map files.
    modManagerInit.waitForCompletion();
    modManagerInit.shutdown();
    if (ExceptionHandler::hasException() || !didPopulateMods)
        return false;

    progress.setStepProgress(10, numPreparingSteps, false);

    // Initialize "Loading meshes" Step.
    progress.setMainLabel("progress.steps.loadingMeshes");
    progress.setStepLabel("progress.steps.readingNifs");
    progress.setMainProgress(1, numTotalSteps);
    progress.setStepProgress(0, 1, false);

    // Map files.
    pgd->mapFiles(params.processing.blockList,
                  params.processing.allowList,
                  params.processing.textureMaps,
                  params.processing.vanillaBSAList,
                  params.processing.multithread,
                  progressCallback);
    if (ExceptionHandler::hasException()) {
        // The mapping tasks latch their exceptions as well.
        return false;
    }

    // Any patcher initialization that requires PGD.
    if (params.shaderPatcher.isTruePBREnabled)
        PatcherMeshShaderTruePBR::loadStatics(pgd->pbrJSONs(), params.processing.multithread);

    // Extended texture classification (complex material detection) runs on a background
    // queue and adds shader types to mods as it completes. Wait for it here so mod enable
    // state and priorities below are computed from complete shader data, and so we do not
    // race the classification threads while reading mod shader sets.
    progress.setStepLabel("progress.steps.classifyingTextures");
    pgd->waitForCMClassification();

    // The plugin mesh use lookups run on a background queue as well. Waiting for them here lets a failed lookup stop
    // the preparation before the patch phase deletes the previous output; the wait in patchMeshes then returns at once.
    pgd->waitForMeshMapping();
    if (ExceptionHandler::hasException())
        return false;

    // Assign new mod priorities for new mods.
    pgmm->updateStateFromModlist(params.modManager.shouldUseMO2LooseFileOrder);

    // Re-runs of the patching step log again what they log (see patch()), but not what the preparation logged
    Logger::markRunStart();

    // The modrules.json file is deliberately not saved here: the state computed above is re-derived on every
    // run, and the file must only change when the user applies changes in the conflict manager.
    return true;
}

bool PGRun::patch(const Options& options,
                  const PGParams& params,
                  const std::filesystem::path& exePath,
                  PGRunProgress& progress)
{
    const auto progressCallback = stepProgressCallback(progress);

    if (ExceptionHandler::hasException()) {
        // A preparation thread failed: nothing is patched and the previous output stays as it is.
        return false;
    }

    // Make sure the state is clean for the patch.
    PGPatcher::resetRunState();
    PGPlugin::resetPatchingState();
    PGGlobals::pgd()->clearGeneratedFiles();
    // Messages of a previous patching step must be logged again when the step is re-run (the completion dialog only
    // shows messages of the latest step), including messages replayed for meshes that did not need re-patching.
    Logger::resetToRunStart();
    PGRunCache::beginRun();

    //
    // OUTPUT DIRECTORY CLEANUP.
    //

    // Delete existing output.
    // We delete after pluginInit is done because we need to make sure it had a chance to read the old plugin.
    if (PGRunCache::hasPreviousRun()) {
        // Updating a previous output: meshes and textures are kept and pruned per mesh during patching.
        if (!PGPatcher::deleteOutputDir(true, true))
            return false;
        PGRunCache::snapshotOutputDirectory();
    } else if (!PGPatcher::deleteOutputDir()) {
        return false;
    }

    if (params.shaderPatcher.isComplexMaterialEnabled && !options.disableDynCubemap) {
        // Deployed after patching, must not be treated as a stale output.
        PGRunCache::addProtectedOutput(PatcherMeshShaderComplexMaterial::s_dynCubemapPath);
    }

    progress.setMainLabel("progress.steps.patchingMeshes");
    progress.setStepLabel("");
    progress.setMainProgress(3, numTotalSteps);
    progress.setStepProgress(0, 1, false);

    progress.setStepLabel("progress.steps.processingNifs");

    // Updating a previous output evaluates every mesh before patching, and both passes report to the step progress
    // bar. Each pass gets its own label so the bar is not seen filling twice under the same status.
    const auto meshPatchStageCallback = [&progress](PGPatcher::MeshPatchStage stage) {
        progress.setStepLabel(stage == PGPatcher::MeshPatchStage::EvaluatingPreviousOutput
                                  ? "progress.steps.evaluatingPreviousOutput"
                                  : "progress.steps.processingNifs");
        progress.setStepProgress(0, 1, false);
    };

    PGPatcher::patchMeshes(params.processing.multithread,
                           options.considerAllMeshes,
                           params.processing.allowedModelRecordTypes,
                           true,
                           options.excludeFacegens,
                           params.processing.shouldPatchShapeData,
                           params.processing.isPGLiteMode,
                           progressCallback,
                           meshPatchStageCallback,
                           params.globalPatcher.isRecalculateBoundsEnabled);

    progress.setMainLabel("progress.steps.patchingTextures");
    progress.setStepLabel("progress.steps.processingTextures");
    progress.setMainProgress(4, numTotalSteps);
    progress.setStepProgress(0, 1, false);

    PGPatcher::patchTextures(params.processing.multithread, progressCallback);

    progress.setMainLabel("progress.steps.finalizing");
    progress.setStepLabel("");
    progress.setMainProgress(5, numTotalSteps);
    progress.setStepProgress(0, numFinalizingSteps, false);

    //
    // FINISH WRITING FILES.
    //
    progress.setStepLabel("progress.steps.finishingWritingFiles");

    // Wait for file saver to complete.
    if (PGGlobals::fileSaver().isWorking()) {
        Logger::info("Waiting for files to finish saving...");
        PGGlobals::fileSaver().waitForCompletion();
    }

    progress.setStepProgress(1, numFinalizingSteps, false);
    //
    // END FINISH WRITING FILES.
    //

    if (ExceptionHandler::hasException()) {
        // A failed patch pass saves no plugin and is not recorded as a complete run; the main thread reports the
        // exception once the dialog closes.
        return false;
    }

    // Check for empty output. Record overrides count: a run whose only changes are OBND overrides writes no file but
    // the plugin.
    if (PGPatcher::isOutputEmpty() && !PGPlugin::hasModifiedRecords()) {
        // Output is empty, there is no previous output to update anymore.
        PGRunCache::discard();
        Logger::warn("Output directory is empty. No files were generated.");
        return true;
    }

    //
    // SAVING PLUGINS.
    //
    progress.setStepLabel("progress.steps.savingPlugins");

    Logger::info("Saving Plugins");
    auto esmMode = PGPlugin::ESMMode::PGPatcherOnly;
    if (options.esmAll)
        esmMode = PGPlugin::ESMMode::All;
    else if (options.noEsm)
        esmMode = PGPlugin::ESMMode::None;
    PGPlugin::savePlugin(params.output.dir, esmMode);

    if (params.processing.isPGLiteMode) {
        // The stock records PGLite puts the records back from when it runs next to this output, with the textures
        // the run generated, which PGLite keeps out of its inputs (the dynamic cubemap is deployed below, not
        // generated).
        std::vector<std::filesystem::path> generatedTextures;
        const auto texturesDir = params.output.dir / "textures";
        if (std::filesystem::is_directory(texturesDir)) {
            for (const auto& entry : std::filesystem::recursive_directory_iterator(texturesDir)) {
                if (!entry.is_regular_file())
                    continue;

                const std::filesystem::path relPath
                    = StringUtil::toLowerASCII(entry.path().lexically_relative(params.output.dir).wstring());
                if (relPath != PatcherMeshShaderComplexMaterial::s_dynCubemapPath)
                    generatedTextures.push_back(relPath);
            }
        }
        PGPlugin::saveStockRecords(params.output.dir, generatedTextures);
        PGGlobals::pgd()->addGeneratedFile(PGPlugin::stockRecordsFile);
    }

    progress.setStepProgress(2, numFinalizingSteps, false);

    //
    // END SAVING PLUGINS.
    //

    //
    // DEPLOY ASSETS.
    //
    progress.setStepLabel("progress.steps.deployingAssets");

    if (params.shaderPatcher.isComplexMaterialEnabled && !options.disableDynCubemap) {
        // Deploy Assets.
        deployDynamicCubemapFile(params.output.dir, exePath);
    }

    progress.setStepProgress(3, numFinalizingSteps, false);
    //
    // END DEPLOY ASSETS.
    //

    //
    // SAVING DIFF JSON.
    //
    progress.setStepLabel("progress.steps.savingDiffJson");

    // Save diff json.
    const auto diffJSON = PGPatcher::diffJSON();
    if (!diffJSON.empty()) {
        const std::filesystem::path diffJSONPath = params.output.dir / "ParallaxGen_Diff.json";
        FileUtil::saveJSON(diffJSONPath, diffJSON, true);

        PGGlobals::pgd()->addGeneratedFile("ParallaxGen_Diff.json");
    }

    progress.setStepProgress(4, numFinalizingSteps, false);
    //
    // END SAVING DIFF JSON.
    //

    //
    // SAVING UPDATE CACHE.
    //
    // Describes this output so the next run into this directory only re-patches what changed (disabled when zipping).
    progress.setStepLabel("progress.steps.savingUpdateCache");

    PGRunCache::finishRun(!params.output.zip);
    //
    // END SAVING UPDATE CACHE.
    //

    // Archive.
    if (params.output.zip) {
        //
        // OUTPUT ZIP.
        //
        progress.setStepLabel("progress.steps.creatingZipArchive");

        Logger::info("Creating output Zip archive");
        const auto zipPath = params.output.dir / "PGPatcher_Output.zip";
        // The loose files are the only output until the archive is complete.
        if (!zipDirectory(params.output.dir, zipPath) || !PGPatcher::deleteOutputDir(false))
            return false;

        progress.setStepProgress(5, numFinalizingSteps, false);
        //
        // END OUTPUT ZIP.
        //
    }

    progress.setMainProgress(6, numTotalSteps);
    return true;
}

void PGRun::initLogger(const std::filesystem::path& logPath,
                       bool enableDebug,
                       bool enableTrace,
                       const std::vector<spdlog::sink_ptr>& extraSinks)
{
    // Delete the old logs, which are the files the sink below rotates through.
    for (unsigned i = 0; i <= maxLogFiles; i++) {
        std::error_code ec;
        std::filesystem::remove(spdlog::sinks::rotating_file_sink_mt::calc_filename(logPath.native(), i), ec);
        if (ec)
            std::cerr << "Failed to delete old log: " << ec.message() << "\n";
    }

    // Create loggers.
    std::vector<spdlog::sink_ptr> sinks;
    const auto consoleSink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    sinks.push_back(consoleSink);

    // Rotating file sink.
    const auto fileSink
        = std::make_shared<spdlog::sinks::rotating_file_sink_mt>(logPath.native(), maxLogSize, maxLogFiles);
    sinks.push_back(fileSink);

    sinks.insert(sinks.end(), extraSinks.begin(), extraSinks.end());

    const auto logger = std::make_shared<spdlog::logger>("PG", sinks.begin(), sinks.end());

    // Register logger parameters.
    spdlog::register_logger(logger);
    spdlog::set_default_logger(logger);
    spdlog::set_level(spdlog::level::info);
    spdlog::flush_on(spdlog::level::info);

    spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");

    if (enableDebug) {
        spdlog::set_level(spdlog::level::debug);
        spdlog::flush_on(spdlog::level::debug);
        Logger::debug("DEBUG logging enabled");
    }
    if (enableTrace) {
        spdlog::set_level(spdlog::level::trace);
        consoleSink->set_level(spdlog::level::debug);
        spdlog::flush_on(spdlog::level::trace);
        Logger::trace("TRACE logging enabled");
    }
}
