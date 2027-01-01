#pragma once

#include "PGD3D.hpp"
#include "PGDirectory.hpp"
#include "PGModManager.hpp"
#include "PGParams.hpp"
#include "common/BethesdaGame.hpp"

#include <spdlog/common.h>

#include <filesystem>
#include <string>
#include <vector>

/**
 * @brief Where a run reports how far it is, by translation key ("progress.steps.*"); an empty key clears a label.
 *
 * Called from worker threads as well as the thread that runs PGRun.
 */
class PGRunProgress {
public:
    PGRunProgress() = default;
    virtual ~PGRunProgress() = default;
    PGRunProgress(const PGRunProgress&) = delete;
    PGRunProgress& operator=(const PGRunProgress&) = delete;
    PGRunProgress(PGRunProgress&&) = delete;
    PGRunProgress& operator=(PGRunProgress&&) = delete;

    virtual void setMainLabel(const std::string& key) = 0;
    virtual void setStepLabel(const std::string& key) = 0;
    virtual void setMainProgress(int done,
                                 int total) = 0;

    /**
     * @param shouldAddToLabel Whether the count belongs in the step label, as for the per-file progress of a step
     */
    virtual void setStepProgress(int done,
                                 int total,
                                 bool shouldAddToLabel) = 0;
};

/**
 * @brief A PGPatcher run over the load order: preparation, then patching into the output folder.
 *
 * A Session must exist, and PGConfig's statics must be loaded (the mod rules are read from PGConfig::modConfigFile()).
 */
class PGRun {
public:
    /// @brief The run options that are not part of the config.
    struct Options {
        bool considerAllMeshes = false;
        bool ignoreMO2Check = false;
        bool disableDynCubemap = false;
        bool forceAlwaysCM = false;
        bool excludeFacegens = false;
        bool esmAll = false;
        bool noEsm = false;
    };

    /**
     * @brief The game, mod manager, directory and GPU of a run, which PGGlobals points to. It has to outlive the run.
     */
    class Session {
    private:
        BethesdaGame m_bg;
        PGModManager m_pgmm;
        PGDirectory m_pgd;
        PGD3D m_pgd3d;

    public:
        /**
         * @param params Params from PGConfig::prepareRunParams()
         * @param appDataDir Folder of the game's plugins.txt, the system's when empty
         * @param documentsDir Folder of the game's INI files, the system's when empty
         */
        explicit Session(const PGParams& params,
                         const std::filesystem::path& appDataDir = { },
                         const std::filesystem::path& documentsDir = { });
        ~Session() = default;
        Session(const Session&) = delete;
        Session& operator=(const Session&) = delete;
        Session(Session&&) = delete;
        Session& operator=(Session&&) = delete;
    };

    /**
     * @brief Sets up the default logger: the console, a rotating log file, and the given sinks.
     *
     * The log of an earlier run and its rotated files are deleted. Setting the pattern afterwards resets every sink's
     * formatter.
     */
    static void initLogger(const std::filesystem::path& logPath,
                           bool enableDebug,
                           bool enableTrace,
                           const std::vector<spdlog::sink_ptr>& extraSinks = { });

    /**
     * @brief Reads the load order and maps its files.
     *
     * @param updateOutput Whether the previous output in the output folder is updated rather than regenerated
     * @param exePath Folder that holds dotnetlib and assets
     * @return false when the preparation stopped early, after logging why; nothing may be patched then
     */
    [[nodiscard]] static bool prepare(const Options& options,
                                      const PGParams& params,
                                      bool updateOutput,
                                      const std::filesystem::path& exePath,
                                      PGRunProgress& progress);

    /**
     * @brief Patches after a successful prepare(); may run again after it to redo the patching.
     *
     * @return false when the output is not complete: an exception is recorded in ExceptionHandler, or why is logged. A
     * run that has nothing to patch succeeds.
     */
    [[nodiscard]] static bool patch(const Options& options,
                                    const PGParams& params,
                                    const std::filesystem::path& exePath,
                                    PGRunProgress& progress);
};
