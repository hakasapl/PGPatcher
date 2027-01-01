#include "PGConfig.hpp"
#include "PGD3D.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGPatcher.hpp"
#include "PGRun.hpp"
#include "PGTranslation.hpp"
#include "patchers/PatcherMeshGlobalParticleLightsToLP.hpp"
#include "patchers/PatcherMeshPostFixSSS.hpp"
#include "patchers/PatcherMeshPostHairFlowMap.hpp"
#include "patchers/PatcherMeshPostRestoreDefaultShaders.hpp"
#include "patchers/PatcherMeshPreFixMeshLighting.hpp"
#include "patchers/PatcherMeshPreFixTextureSlotCount.hpp"
#include "patchers/PatcherMeshPreStockMarker.hpp"
#include "patchers/PatcherMeshShaderComplexMaterial.hpp"
#include "patchers/PatcherMeshShaderTransformParallaxToCM.hpp"
#include "patchers/PatcherMeshShaderTruePBR.hpp"
#include "patchers/PatcherMeshShaderVanillaParallax.hpp"
#include "patchers/PatcherTextureGlobalConvertToHDR.hpp"
#include "patchers/PatcherTextureHookConvertToCM.hpp"
#include "patchers/PatcherTextureHookFixSSS.hpp"
#include "patchers/base/PatcherUtil.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "util/ExceptionHandler.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include "NifFile.hpp"
#include <CLI/CLI.hpp>
#include <cpptrace/from_current.hpp>
#include <spdlog/common.h>
#include <spdlog/spdlog.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdlib>
#include <exception>
#include <filesystem>
#include <fstream>
#include <ios>
#include <iostream>
#include <ranges>
#include <stdexcept>
#include <string>
#include <system_error>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <windows.h>

namespace {
std::filesystem::path executablePath()
{
    std::array<wchar_t, MAX_PATH> buffer { };
    if (!GetModuleFileNameW(nullptr, buffer.data(), MAX_PATH)) {
        std::cerr << "Error getting executable path: " << GetLastError() << "\n";
        exit(1);
    }

    std::filesystem::path outPath = std::filesystem::path(buffer.data());

    if (std::filesystem::exists(outPath))
        return outPath;

    std::cerr << "Error getting executable path: path does not exist\n";
    exit(1);

    return { };
}

void configureDotnetLibDirectory(const std::filesystem::path& exeDir)
{
    const auto libDir = exeDir / "dotnetlib";
    if (!std::filesystem::exists(libDir))
        return;

    if (!SetDefaultDllDirectories(LOAD_LIBRARY_SEARCH_DEFAULT_DIRS | LOAD_LIBRARY_SEARCH_USER_DIRS)) {
        std::cerr << "Failed to configure DLL search directories.\n";
        exit(1);
    }

    if (!AddDllDirectory(libDir.c_str())) {
        std::cerr << "Failed to add dotnetlib directory to DLL search path.\n";
        exit(1);
    }
}

struct PGToolsCLIArgs {
    int verbosity = 0;
    bool multithreading = true;
    bool shortcut = false;

    struct Patch {
        CLI::App* subCommand = nullptr;
        std::unordered_set<std::string> patchers;
        std::filesystem::path source = ".";
        std::filesystem::path output = "ParallaxGen_Output";
        bool mapTexturesFromMeshes = false;
        bool highMem = false;
    } patch;

    struct Run {
        CLI::App* subCommand = nullptr;
        std::filesystem::path cfgDir;
        std::filesystem::path logDir;
        std::filesystem::path appDataDir;
        std::filesystem::path documentsDir;
        bool update = false;
        PGRun::Options options;
    } run;

    struct GenDiffBlocks {
        CLI::App* subCommand = nullptr;
        std::filesystem::path original;
        std::filesystem::path patched;
        std::filesystem::path output = "PGStock_Output";
    } genDiffBlocks;
};

std::vector<std::byte> readFileBytes(const std::filesystem::path& path)
{
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file)
        throw std::runtime_error("Unable to open file: " + StringUtil::utf16toUTF8(path.wstring()));

    const auto size = static_cast<std::streamoff>(file.tellg());
    if (size < 0)
        throw std::runtime_error("Unable to read file: " + StringUtil::utf16toUTF8(path.wstring()));

    file.seekg(0, std::ios::beg);
    std::vector<std::byte> bytes(static_cast<size_t>(size));
    // NOLINTNEXTLINE(cppcoreguidelines-pro-type-reinterpret-cast)
    file.read(reinterpret_cast<char*>(bytes.data()), size);
    if (!file)
        throw std::runtime_error("Unable to read file: " + StringUtil::utf16toUTF8(path.wstring()));

    return bytes;
}

bool isNIFFile(const std::filesystem::path& path)
{
    std::error_code ec;
    return std::filesystem::is_regular_file(path, ec)
        && StringUtil::toLowerASCIIFast(path.extension().wstring()) == L".nif";
}

/**
 * @brief Checks whether a location is a folder or lies anywhere inside it
 *
 * @param subject Location to check (does not have to exist yet)
 * @param folder Folder to check against
 * @return true The location is the folder itself or one of its descendants
 * @return false The location is somewhere else
 */
bool isPathWithin(const std::filesystem::path& subject,
                  const std::filesystem::path& folder)
{
    std::error_code ec;
    const auto canonicalSubject = std::filesystem::weakly_canonical(subject, ec);
    if (ec)
        return false;

    const auto canonicalFolder = std::filesystem::weakly_canonical(folder, ec);
    if (ec)
        return false;

    // Locations on different roots have no relative path at all.
    const auto relative = canonicalSubject.lexically_relative(canonicalFolder);
    return !relative.empty() && *relative.begin() != "..";
}

/**
 * @brief Writes a copy of a patched mesh whose shapes carry PG_STOCK blocks for everything that differs from the
 * original mesh
 *
 * @param originalFile Unpatched mesh
 * @param patchedFile Patched mesh (left untouched)
 * @param outputFile Where the copy is written
 * @param[in,out] numMarkedShapes Incremented by the number of shapes that received a block
 * @return true The copy was written
 * @return false The meshes could not be processed (reported)
 */
bool markMeshPair(const std::filesystem::path& originalFile,
                  const std::filesystem::path& patchedFile,
                  const std::filesystem::path& outputFile,
                  size_t& numMarkedShapes)
{
    const auto label = StringUtil::utf16toUTF8(patchedFile.wstring());

    std::error_code ec;
    if (std::filesystem::exists(outputFile, ec)
        && (std::filesystem::equivalent(outputFile, patchedFile, ec)
            || std::filesystem::equivalent(outputFile, originalFile, ec))) {
        spdlog::error("{}: the output would overwrite an input mesh, skipping", label);
        return false;
    }

    nifly::NifFile originalNif;
    nifly::NifFile patchedNif;
    try {
        originalNif = PGNIFUtil::loadNIFFromBytes(readFileBytes(originalFile), false);
        patchedNif = PGNIFUtil::loadNIFFromBytes(readFileBytes(patchedFile), false);
    } catch (const std::exception& e) {
        spdlog::error("{}: unable to load the meshes: {}", label, e.what());
        return false;
    }

    const auto numMarked = PatcherMeshPreStockMarker::markPatchedShapes(originalNif, patchedNif, patchedFile.wstring());

    // The blocks keep their order: sorting them can renumber the shapes, which the plugin of the mod addresses by index
    // for its alternate textures. The new blocks simply follow the existing ones.
    std::filesystem::create_directories(outputFile.parent_path(), ec);
    if (patchedNif.Save(outputFile, { .optimize = false, .sortBlocks = false })) {
        spdlog::error("{}: unable to save {}", label, StringUtil::utf16toUTF8(outputFile.wstring()));
        return false;
    }

    // Only shapes of a mesh that was written count.
    numMarkedShapes += numMarked;
    return true;
}

/**
 * @brief Runs the gendiffblocks command
 *
 * @param args Command arguments
 * @return true Every mesh pair was written
 * @return false The arguments were rejected or at least one mesh pair could not be processed (reported)
 */
bool runGenDiffBlocks(const PGToolsCLIArgs::GenDiffBlocks& args)
{
    const auto original = std::filesystem::absolute(args.original);
    const auto patched = std::filesystem::absolute(args.patched);
    const auto output = std::filesystem::absolute(args.output);

    if (!std::filesystem::exists(original) || !std::filesystem::exists(patched)) {
        spdlog::critical("The original and the patched path must both exist");
        return false;
    }

    const bool isOriginalFolder = std::filesystem::is_directory(original);
    if (isOriginalFolder != std::filesystem::is_directory(patched)) {
        spdlog::critical("The original and the patched path must both be folders or both be mesh files");
        return false;
    }

    // Original mesh, patched mesh and the path of the output relative to the output folder.
    std::vector<std::tuple<std::filesystem::path, std::filesystem::path, std::filesystem::path>> meshPairs;
    if (!isOriginalFolder) {
        meshPairs.emplace_back(original, patched, patched.filename());
    } else {
        // An output inside an input folder would be taken for input by the next run.
        if (isPathWithin(output, original) || isPathWithin(output, patched)) {
            spdlog::critical(
                "The output folder must not be the original or the patched folder, nor lie inside one of them");
            return false;
        }

        // Every patched mesh with an original counterpart is a pair. A mesh that only exists on one side is reported.
        std::unordered_set<std::wstring> patchedRelPaths;
        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 patched, std::filesystem::directory_options::skip_permission_denied)) {
            if (!isNIFFile(entry.path()))
                continue;

            const auto relPath = entry.path().lexically_relative(patched);
            patchedRelPaths.insert(StringUtil::toLowerASCIIFast(relPath.wstring()));

            const auto originalFile = original / relPath;
            if (isNIFFile(originalFile)) {
                meshPairs.emplace_back(originalFile, entry.path(), relPath);
            } else {
                spdlog::warn("{} only exists in the patched folder, skipping it",
                             StringUtil::utf16toUTF8(relPath.wstring()));
            }
        }

        for (const auto& entry : std::filesystem::recursive_directory_iterator(
                 original, std::filesystem::directory_options::skip_permission_denied)) {
            if (!isNIFFile(entry.path()))
                continue;

            const auto relPath = entry.path().lexically_relative(original);
            if (!patchedRelPaths.contains(StringUtil::toLowerASCIIFast(relPath.wstring()))) {
                spdlog::warn("{} only exists in the original folder, skipping it",
                             StringUtil::utf16toUTF8(relPath.wstring()));
            }
        }
    }

    size_t numWritten = 0;
    size_t numMarkedShapes = 0;
    size_t numFailed = 0;
    for (const auto& [originalFile, patchedFile, relPath] : meshPairs)
        if (markMeshPair(originalFile, patchedFile, output / relPath, numMarkedShapes))
            numWritten++;
        else
            numFailed++;

    spdlog::info("Wrote {} meshes with {} marked shapes to {}",
                 numWritten,
                 numMarkedShapes,
                 StringUtil::utf16toUTF8(output.wstring()));
    if (numFailed)
        spdlog::warn("{} meshes could not be processed", numFailed);

    return numFailed == 0;
}

/// @brief Logs the steps of a run. Their progress is left to the task trackers' own log lines.
class LogRunProgress : public PGRunProgress {
public:
    void setMainLabel(const std::string& key) override
    {
        if (!key.empty())
            Logger::info("{}", PGTranslation::tr(key));
    }

    void setStepLabel(const std::string& key) override
    {
        if (!key.empty())
            Logger::info("{}", PGTranslation::tr(key));
    }

    void setMainProgress(int /*done*/,
                         int /*total*/) override
    {
    }

    void setStepProgress(int /*done*/,
                         int /*total*/,
                         bool /*shouldAddToLabel*/) override
    {
    }
};

/**
 * @brief Runs PGPatcher with its saved settings.
 *
 * @param args Parsed arguments
 * @param exePath Folder of pgtools
 * @return Exit code of the process
 */
int runPatcher(const PGToolsCLIArgs& args,
               const std::filesystem::path& exePath)
{
    const auto& run = args.run;
    PGConfig::loadStatics(exePath,
                          run.cfgDir.empty() ? std::filesystem::path() : std::filesystem::absolute(run.cfgDir));
    auto pgc = PGConfig();
    // A run without the launcher must not fall back to settings nobody has seen.
    std::string configError;
    bool isConfigLoaded = false;
    try {
        isConfigLoaded = pgc.loadConfig(&configError);
    } catch (const std::exception& e) {
        configError = e.what();
    }
    if (!isConfigLoaded) {
        std::cerr << "Failed to load settings file " << StringUtil::utf16toUTF8(PGConfig::userConfigFile().wstring())
                  << ": " << configError << "\n";
        return 1;
    }
    PGTranslation::init(exePath / "translations", pgc.uiLanguage());

    auto params = pgc.params();
    std::vector<std::string> errors;
    const auto appDataDir = run.appDataDir.empty() ? run.appDataDir : std::filesystem::absolute(run.appDataDir);
    const auto documentsDir = run.documentsDir.empty() ? run.documentsDir : std::filesystem::absolute(run.documentsDir);
    if (!PGConfig::prepareRunParams(params, errors, appDataDir)) {
        std::cerr << "Configuration is invalid:\n";
        for (const auto& error : errors)
            std::cerr << "- " << error << "\n";
        return 1;
    }

    const auto logDir = run.logDir.empty() ? exePath / "log" : std::filesystem::absolute(run.logDir);
    PGRun::initLogger(logDir / "PGPatcher.log",
                      params.processing.enableDebugLogging || args.verbosity >= 1,
                      params.processing.enableTraceLogging || args.verbosity >= 2);
    Logger::info("Welcome to PGPatcher version {}!", PG_FULL_VERSION);

    const PGRun::Session session(params, appDataDir, documentsDir);

    const auto startTime = std::chrono::high_resolution_clock::now();
    LogRunProgress progress;
    if (!PGRun::prepare(run.options, params, run.update, exePath, progress)
        || !PGRun::patch(run.options, params, exePath, progress)) {
        Logger::error("PGPatcher did not complete");
        return 1;
    }

    const auto timeTaken
        = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::high_resolution_clock::now() - startTime);
    Logger::info("PGPatcher took {} seconds to complete", timeTaken.count());
    return 0;
}

/**
 * @brief Runs the parsed command
 *
 * @param args Parsed arguments
 * @return Exit code of the process
 */
int mainRunner(PGToolsCLIArgs& args)
{
    // Welcome Message.
    spdlog::info("Welcome to PGTools version {}!", PG_FULL_VERSION);

    // Get EXE path.
    const auto exePath = executablePath().parent_path();

#if defined(PG_PRERELEASE) && (PG_PRERELEASE > 0)
    // Post test message for test builds.
    spdlog::warn("This is an EXPERIMENTAL pre-release build of PGTools");
#endif

    ExceptionHandler::setMainThread();
    ExceptionHandler::setTaskGuard(ExceptionHandler::cppTraceGuard);

    if (args.run.subCommand->parsed())
        return runPatcher(args, exePath);

    // Check if gendiffblocks subcommand was used.
    if (args.genDiffBlocks.subCommand->parsed())
        return runGenDiffBlocks(args.genDiffBlocks) ? 0 : 1;

    // Check if patch subcommand was used.
    if (args.patch.subCommand->parsed()) {
        // Get current time to compare later.
        const auto startTime = std::chrono::high_resolution_clock::now();
        long long timeTaken = 0;

        args.patch.source = std::filesystem::absolute(args.patch.source);
        args.patch.output = std::filesystem::absolute(args.patch.output);

        auto pgd = PGDirectory(args.patch.source, args.patch.output);
        PGGlobals::setPGD(&pgd);
        auto pgd3D = PGD3D();
        PGGlobals::setPGD3D(&pgd3D);

        // Check if GPU needs to be initialized.
        if (!pgd3D.initGPU())
            spdlog::critical("Failed to initialize GPU. Exiting.");

        if (!pgd3D.initShaders())
            spdlog::critical("Failed to initialize internal shaders. Exiting.");

        // Create output directory.
        try {
            std::filesystem::create_directories(args.patch.output);
        } catch (const std::filesystem::filesystem_error& e) {
            spdlog::critical("Failed to create output directory: {}", e.what());
            exit(1);
        }

        // If output dir is the same as data dir meshes might get overwritten.
        if (std::filesystem::equivalent(args.patch.output, pgd.dataPath())) {
            spdlog::critical("Output directory cannot be the same directory as your data folder. "
                             "Exiting.");
            exit(1);
        }

        // Delete existing output.
        if (!PGPatcher::deleteOutputDir())
            return 1;

        // Init file map.
        pgd.populateFileMap(false);

        // Map files.
        pgd.mapFiles({ }, { }, { }, { }, args.multithreading);

        // Split patchers into names and options.
        std::unordered_map<std::string, std::unordered_map<std::string, std::string>> patcherDefs;
        for (const auto& patcher : args.patch.patchers) {
            const auto openBracket = patcher.find('[');
            const auto closeBracket = patcher.find(']');
            if (openBracket == std::string::npos || closeBracket == std::string::npos) {
                patcherDefs[patcher] = { };
                continue;
            }

            // Get substring between brackets.
            auto options = patcher.substr(openBracket + 1, closeBracket - openBracket - 1);
            // Split options by | into unordered set.
            std::unordered_map<std::string, std::string> optionSet;
            for (const auto& option : options | std::views::split('|')) {
                // Check if = in option string.
                const auto optionStr = std::string(option.begin(), option.end());
                const auto eqPos = optionStr.find('=');
                if (eqPos != std::string::npos) {
                    optionSet[optionStr.substr(0, eqPos)] = optionStr.substr(eqPos + 1);
                    continue;
                }

                optionSet[optionStr] = "";
            }

            // Add to set.
            patcherDefs[patcher.substr(0, openBracket)] = optionSet;
        }

        // Create patcher factory.
        PatcherUtil::PatcherMeshSet meshPatchers;
        // The stock marker reverts pre-patched shapes to stock, so it has to run before every other patcher.
        meshPatchers.prePatchers.emplace_back(PatcherMeshPreStockMarker::factory());
        if (patcherDefs.contains("fixmeshlighting"))
            meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixMeshLighting::factory());
        if (patcherDefs.contains("fixtextureslotcount"))
            meshPatchers.prePatchers.emplace_back(PatcherMeshPreFixTextureSlotCount::factory());
        if (patcherDefs.contains("parallax")) {
            meshPatchers.shaderPatchers.emplace(PatcherMeshShaderVanillaParallax::shaderType(),
                                                PatcherMeshShaderVanillaParallax::factory());
        }
        if (patcherDefs.contains("complexmaterial")) {
            meshPatchers.shaderPatchers.emplace(PatcherMeshShaderComplexMaterial::shaderType(),
                                                PatcherMeshShaderComplexMaterial::factory());
            PatcherMeshShaderComplexMaterial::loadOptions(patcherDefs["complexmaterial"]);
        }
        if (patcherDefs.contains("truepbr")) {
            meshPatchers.shaderPatchers.emplace(PatcherMeshShaderTruePBR::shaderType(),
                                                PatcherMeshShaderTruePBR::factory());
            PatcherMeshShaderTruePBR::loadStatics(pgd.pbrJSONs(), args.multithreading);
            PatcherMeshShaderTruePBR::loadOptions(patcherDefs["truepbr"]);
        }
        if (patcherDefs.contains("parallaxtocm")) {
            meshPatchers.shaderTransformPatchers[PatcherMeshShaderTransformParallaxToCM::fromShader()]
                = { PatcherMeshShaderTransformParallaxToCM::toShader(),
                    PatcherMeshShaderTransformParallaxToCM::factory() };

            PatcherTextureHookConvertToCM::initShader();
        }
        if (patcherDefs.contains("particlelightstolp"))
            meshPatchers.globalPatchers.emplace_back(PatcherMeshGlobalParticleLightsToLP::factory());

        if (patcherDefs.contains("restoredefaultshaders"))
            meshPatchers.postPatchers.emplace_back(PatcherMeshPostRestoreDefaultShaders::factory());
        if (patcherDefs.contains("fixsss")) {
            meshPatchers.postPatchers.emplace_back(PatcherMeshPostFixSSS::factory());

            PatcherTextureHookFixSSS::initShader();
        }
        if (patcherDefs.contains("hairflowmap"))
            meshPatchers.postPatchers.emplace_back(PatcherMeshPostHairFlowMap::factory());

        PatcherUtil::PatcherTextureSet texPatchers;
        if (patcherDefs.contains("converttohdr")) {
            PatcherTextureGlobalConvertToHDR::initShader();

            texPatchers.globalPatchers.emplace_back(PatcherTextureGlobalConvertToHDR::factory());
            PatcherTextureGlobalConvertToHDR::loadOptions(patcherDefs["converttohdr"]);
        }

        PGPatcher::loadPatchers(meshPatchers, texPatchers);
        PGPatcher::patchMeshes(args.multithreading,
                               true,
                               { },
                               false,
                               false,
                               true,
                               false,
                               { },
                               { },
                               patcherDefs.contains("recalculatebounds"));
        PGPatcher::patchTextures(args.multithreading);

        // Finalize step.
        if (patcherDefs.contains("particlelightstolp"))
            PatcherMeshGlobalParticleLightsToLP::finalize();

        // Check if dynamic cubemap file is needed.
        if (args.patch.patchers.contains("complexmaterial")
            && !patcherDefs["complexmaterial"].contains("disable_dyncubemap")) {
            // Install default cubemap file if needed.
            static const std::filesystem::path dynCubeMapPath = "textures/cubemaps/dynamic1pxcubemap_black.dds";

            spdlog::info("Installing default dynamic cubemap file");

            // Create Directory.
            const std::filesystem::path outputCubemapPath = args.patch.output / dynCubeMapPath.parent_path();
            std::filesystem::create_directories(outputCubemapPath);

            const std::filesystem::path assetPath
                = std::filesystem::path(exePath) / "assets/dynamic1pxcubemap_black.dds";
            const std::filesystem::path outputPath = std::filesystem::path(args.patch.output) / dynCubeMapPath;

            // Move File.
            std::filesystem::copy_file(assetPath, outputPath, std::filesystem::copy_options::overwrite_existing);
        }

        const auto endTime = std::chrono::high_resolution_clock::now();
        timeTaken += std::chrono::duration_cast<std::chrono::seconds>(endTime - startTime).count();

        spdlog::info("PGPatcher took {} seconds to complete", timeTaken);
    }

    return 0;
}

void addArguments(CLI::App& app,
                  PGToolsCLIArgs& args)
{
    // Logging.
    app.add_flag("-v",
                 args.verbosity,
                 "Verbosity level -v for DEBUG data or -vv for TRACE data "
                 "(warning: TRACE data is very verbose)");
    app.add_flag("--no-multithreading{false}", args.multithreading, "Disable multithreading");
    app.add_flag("--shortcut",
                 args.shortcut,
                 "Keep pgtools running at the end (useful if you are running not in a terminal directly)");

    args.patch.subCommand = app.add_subcommand("patch", "Patch meshes");
    args.patch.subCommand->add_option("patcher", args.patch.patchers, "List of patchers to use")
        ->required()
        ->delimiter(',');
    args.patch.subCommand->add_option("source", args.patch.source, "Source directory")->default_str("");
    args.patch.subCommand->add_option("output", args.patch.output, "Output directory")
        ->default_str("ParallaxGen_Output");
    args.patch.subCommand->add_flag("--high-mem", args.patch.highMem, "High memory usage mode (default: false)");

    auto& run = args.run;
    run.subCommand = app.add_subcommand(
        "run", "Run PGPatcher over the load order with its saved settings, without its user interface");
    run.subCommand->footer(
        "Relative paths inside settings.json are relative to the folder of pgtools, also with --cfg.\n"
        "Exits with 0 when the run completed, also when there was nothing to patch, and with another "
        "code when it did not.");
    run.subCommand->add_option(
        "--cfg", run.cfgDir, "Folder of settings.json and modrules.json (default: cfg beside pgtools)");
    run.subCommand->add_option("--log", run.logDir, "Folder of PGPatcher.log (default: log beside pgtools)");
    run.subCommand->add_option("--appdata", run.appDataDir, "Folder of the game's plugins.txt (default: the system's)");
    run.subCommand->add_option(
        "--documents", run.documentsDir, "Folder of the game's INI files (default: the system's)");
    run.subCommand->add_flag(
        "--update", run.update, "Update the previous output in the output location instead of regenerating it");
    run.subCommand->add_flag("--consider-allmeshes",
                             run.options.considerAllMeshes,
                             "Consider all meshes, even those not in plugins, for patching");
    run.subCommand->add_flag("--ignore-mo2vfscheck", run.options.ignoreMO2Check, "Ignore MO2 VFS check");
    run.subCommand->add_flag(
        "--disable-dyncubemap", run.options.disableDynCubemap, "Do not apply dynamic cubemap to any Complex Material");
    run.subCommand->add_flag("--force-always-cm",
                             run.options.forceAlwaysCM,
                             "If upgrade to CM patcher is enabled, everything will be upgraded to CM no matter what");
    run.subCommand->add_flag("--exclude-facegens", run.options.excludeFacegens, "Do not patch facegen meshes");
    auto* const esmAllFlag = run.subCommand->add_flag(
        "--esm-all", run.options.esmAll, "ESM flag all output plugins, not just PGPatcher.esp");
    auto* const noEsmFlag = run.subCommand->add_flag("--no-esm", run.options.noEsm, "Do not ESM flag PGPatcher.esp");
    esmAllFlag->excludes(noEsmFlag);
    noEsmFlag->excludes(esmAllFlag);

    args.genDiffBlocks.subCommand = app.add_subcommand("gendiffblocks",
                                                       "Record the stock state of pre-patched meshes in PG_STOCK extra "
                                                       "data blocks, so that PGPatcher can patch them from stock");
    args.genDiffBlocks.subCommand
        ->add_option("original", args.genDiffBlocks.original, "Original (unpatched) mesh file or folder")
        ->required();
    args.genDiffBlocks.subCommand->add_option("patched", args.genDiffBlocks.patched, "Patched mesh file or folder")
        ->required();
    args.genDiffBlocks.subCommand
        ->add_option("output",
                     args.genDiffBlocks.output,
                     "Output folder that receives the patched meshes with their PG_STOCK blocks")
        ->default_str("PGStock_Output");
}
}

int main(int argC,
         char* const* argV)
{
// Block until enter only in debug mode.
#ifdef _DEBUG
    std::cout << "Press ENTER to start (DEBUG mode)...";
    std::cin.get();
#endif

    SetConsoleOutputCP(CP_UTF8);

    const auto exePath = executablePath().parent_path();
    configureDotnetLibDirectory(exePath);

    // CLI Arguments.
    PGToolsCLIArgs args;
    CLI::App app { "PGTools: A collection of tools for ParallaxGen" };
    addArguments(app, args);

    // Parse CLI Arguments (this is what exits on any validation issues).
    CLI11_PARSE(app, argC, argV);

    // Initialize Logger.
    spdlog::set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%^%l%$] %v");

    // Set logging mode.
    if (args.verbosity >= 1) {
        spdlog::set_level(spdlog::level::debug);
        spdlog::debug("DEBUG logging enabled");
    }

    if (args.verbosity >= 2) {
        spdlog::set_level(spdlog::level::trace);
        spdlog::trace("TRACE logging enabled");
    }

    // Main Runner (Catches all exceptions).
    int returnCode = 0;
    CPPTRACE_TRY { returnCode = mainRunner(args); }
    CPPTRACE_CATCH(const std::exception& e)
    {
        ExceptionHandler::setException(e, cpptrace::from_current_exception().to_string());
    }

    if (ExceptionHandler::hasException()) {
        ExceptionHandler::throwExceptionOnMainThread();
        returnCode = 1;
    }

    if (args.shortcut) {
        std::cout << "Press ENTER to exit...";
        std::cin.get();
    }

    return returnCode;
}
