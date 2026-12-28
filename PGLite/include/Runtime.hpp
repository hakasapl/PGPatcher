#pragma once

#include "ClassificationCache.hpp"
#include "Environment.hpp"
#include "MeshReloadFramework.h"
#include "OfflineOutput.hpp"
#include "PGParams.hpp"
#include "PGPatcher.hpp"
#include "PGTextures.hpp"
#include "PatchStream.hpp"
#include "Plan.hpp"
#include "RecordEdits.hpp"
#include "Settings.hpp"
#include "ShaderFrameworks.hpp"
#include "TextureGenerator.hpp"
#include "Uses.hpp"

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace PGLite {

class Menu;

/**
 * @brief The lifecycle of the plugin (DESIGN.md sections 4.1, 4.8 and 4.9): the checks at plugin load, the data-load
 * work that reads the uses, plans and registers the streams, the background initialization of the environment, the
 * bytes every stream serves, and Apply.
 */
class Runtime final : public PatchStream::Provider {
public:
    /// @brief What the GUI shows about the state of the plugin.
    struct Status {
        bool isActive = false;
        bool isReady = false;
        /// @brief The toggle of the status page: false means every stream serves the original mesh.
        bool isEnabled = true;
        std::optional<std::string> disableReason;
        std::size_t uses = 0;
        std::size_t usedMeshes = 0;
        std::size_t families = 0;
        std::size_t facegenFamilies = 0;
        std::size_t patchedFamilies = 0;
        std::size_t variants = 0;
        std::size_t streams = 0;
        std::size_t textureSets = 0;
        /// @brief The generated textures of the session (DESIGN.md section 4.12).
        std::size_t texturesFromCache = 0;
        std::size_t texturesGenerated = 0;
        std::size_t texturesFailed = 0;
        std::filesystem::path mo2Instance;
        /// @brief What the restoration of an enabled offline output did (DESIGN.md section 4.14), nothing without
        /// one.
        std::optional<OfflineOutput::Result> offlineOutput;
        /// @brief The step the background initialization or Apply is at as a translation key, nullptr when neither
        /// runs.
        const char* stage = nullptr;
    };

    /// @brief What setMeshBlocked() did to the mesh block list.
    enum class BlockListChange : std::uint8_t { Added, Removed, Unchanged, NotWritten };

    /// @brief The one runtime of the process. It lives for the session and is never destroyed.
    static Runtime& instance();

    /**
     * @brief Plugin load: the log, the ini and the conditions that disable PGLite before the game exists. Always
     * returns true so that SKSE keeps the plugin loaded, disabled or not.
     */
    bool load();

    /// @brief The record model uses of the loaded game, empty before the data-load work ran.
    [[nodiscard]] const Uses& uses() const { return m_uses; }

    /// @brief The values of PGLite.ini.
    [[nodiscard]] const Settings::Ini& ini() const { return m_ini; }

    /// @brief The parameters the current plan and environment were built from, with the mesh block list as the
    /// console commands changed it since (setMeshBlocked).
    [[nodiscard]] PGParams params() const;

    /// @brief The shader frameworks found at data load: what the patcher options of the menu can offer.
    [[nodiscard]] const ShaderFrameworks::Detected& shaderFrameworks() const { return m_shaderFrameworks; }

    /// @brief Why PGLite is disabled, or nothing while it is active.
    [[nodiscard]] std::optional<std::string> disableReason() const;

    /// @brief Whether the data-load work registered its streams.
    [[nodiscard]] bool isActive() const { return m_isActive; }

    /// @brief Whether the background initialization finished, so patches can run.
    [[nodiscard]] bool isReady() const { return m_isReady; }

    /// @brief The toggle of the status page, persisted in settings.json. Any thread.
    [[nodiscard]] bool isEnabled() const { return m_isEnabled; }

    /// @brief The menu once its hooks are in place, nullptr before data load and when they could not be installed.
    /// Any thread.
    [[nodiscard]] Menu* menu() const { return m_installedMenu; }

    /// @brief Whether the menu key of PGLite.ini opens and closes the menu; a plugin that opens the menu with its own
    /// keys turns it off for the session (Exports). Any thread.
    [[nodiscard]] bool isMenuKeyEnabled() const { return m_isMenuKeyEnabled; }
    void setMenuKeyEnabled(bool isEnabled);

    /// @brief The generation of the current plan; deferred record edits of an older plan do nothing.
    [[nodiscard]] unsigned planGeneration() const { return m_planGeneration; }

    /// @brief The current environment, nullptr before the background initialization finished and while PGLite is
    /// disabled in the settings. Main thread.
    [[nodiscard]] Environment* environment() const { return m_environment.get(); }

    /// @brief The snapshot of the record fields, which every model string write goes through (RecordSnapshot).
    [[nodiscard]] RecordSnapshot& snapshot() { return m_snapshot; }

    [[nodiscard]] Status status() const;

    /// @brief The step the background initialization or Apply is at as a translation key, nullptr when neither runs.
    /// Any thread.
    [[nodiscard]] const char* stage() const { return m_stage; }

    /// @brief The progress of the step when it reports one (the meshes read so far and the meshes to read), zero
    /// totals otherwise. Any thread.
    [[nodiscard]] std::pair<std::size_t,
                            std::size_t>
    progress() const
    {
        return { m_progressDone, m_progressTotal };
    }

    /**
     * @brief The main-thread half of Apply, right before apply() starts on the menu's worker: with MeshReloadFramework
     * loaded, records the models the loaded game shows, so that apply() has the ones whose meshes it changes reloaded.
     */
    void prepareApply();

    /// @brief Whether the last Apply checked the loaded models and had the changed ones reloaded. Any thread.
    [[nodiscard]] bool didCheckLoadedMeshes() const { return m_didCheckLoadedMeshes; }

    /**
     * @brief The frames the menu holds an Apply for MeshReloadFramework's done reports at most, counted at the
     * interface draw of Main::Render, where the framework counts its own frames. More than the longest wait the
     * framework bounds itself, 3600 frames of retries while the engine is busy with grass. A wait it does not bound (an
     * open menu that loads its own models, an actor far away that has to come near to build its head) ends the hold
     * here.
     */
    static constexpr unsigned maxReloadWaitFrames = 6000;

    /**
     * @brief Whether MeshReloadFramework has yet to report done a reload the last Apply asked it for: the menu holds
     * the Apply until it reported them all, while the game's frames run its reload passes. Any thread.
     */
    [[nodiscard]] bool isReloadPending() const;

    /**
     * @brief Gives up on the reloads of the last Apply that MeshReloadFramework has not reported done, with a warning,
     * so that the Apply ends; the menu calls it once it held the Apply for maxReloadWaitFrames. The menu then does not
     * say the loaded meshes were reloaded. Any thread.
     */
    void abandonPendingReloads();

    /// @brief The reloads of the last Apply MeshReloadFramework reported done, and the reloads it was asked for. Any
    /// thread.
    [[nodiscard]] std::pair<std::size_t,
                            std::size_t>
    reloadProgress() const;

    /**
     * @brief Apply (DESIGN.md section 4.8): restores the records, rebuilds the environment and the plan with fresh
     * variant numbers and registers the new variant streams. The caller saves the settings first and calls
     * prepareApply(). Runs on the menu's worker thread while the game's main thread waits inside Present, so no 3D is
     * built while the records change; blocks until in-flight patches finished. The loaded models whose meshes changed
     * are reloaded right after, after a failed apply too: the reloads run in the frames that follow, and are pending
     * until MeshReloadFramework reports them done (isReloadPending()).
     *
     * @param isEnabled false restores the records and installs an empty plan instead, so every stream serves the
     * original mesh until the next apply with true.
     * @return false if PGLite is not ready or the apply failed; a failed apply restores the records, installs an empty
     * plan and leaves PGLite disabled until the next apply.
     */
    bool apply(const PGParams& requestedParams,
               bool isEnabled);

    /**
     * @brief The mesh a record model names: the original file of the family when PGLite pointed the record at a
     * variant path, the record's own path otherwise. Lower case with the meshes\ prefix, as the uses are keyed. Main
     * thread.
     *
     * @return The path, empty for a model without one.
     */
    [[nodiscard]] std::filesystem::path originalMeshPath(const RE::TESModel& model);

    /**
     * @brief Adds the rule of one mesh to the mesh block list, or removes it, and writes the list to settings.json.
     * The rule is the path itself; rules with wildcards are left alone. The plan and the environment keep the rules
     * they were built with: the change takes effect at the next Apply, which the menu starts with the list as changed
     * here, or at the next game start. Main thread.
     *
     * @param meshPath Lower case with the meshes\ prefix, as originalMeshPath() returns it.
     * @param isBlocked true adds the rule, false removes it.
     */
    BlockListChange setMeshBlocked(const std::filesystem::path& meshPath,
                                   bool isBlocked);

    /// @brief The path a record model loads now, lower case with the meshes\ prefix, spelled as streams are registered.
    [[nodiscard]] static std::string loadPath(const RE::TESModel& model);

    /// @brief The shapes of a mesh as the editor shows them (shapeMatchesOf()).
    struct MeshShapes {
        /// @brief The file of the family the path serves, which the shapes are read from.
        std::string basePath;
        /// @brief The patchable shapes, each with the match PGLite gives it in the path's context.
        std::vector<PGPatcher::ShapeMatch> shapes;
        /// @brief Why there are none, a translation key; nullptr when there are.
        const char* reason = nullptr;
    };

    /**
     * @brief The patchable shapes of the mesh a registered path serves, each with the shader match the patch gives it
     * in the context of the path's member (PGPatcher::shapeMatches()): the alternate textures, the single pass material
     * and the record type of its first use. Any thread; takes the shared pipeline lock.
     */
    [[nodiscard]] MeshShapes shapeMatchesOf(const std::string& path);

    /// @brief One edit of what the patchers read, as the editor applies it: a PBR entry or the JSON of a texture.
    struct Edit {
        /// @brief What the edit changes; an edit with the key of an earlier one replaces it.
        std::string key;
        /// @brief Puts the edit into the patchers' tables and the directory. Runs while no patch runs.
        std::function<void()> change;
    };

    /**
     * @brief Applies edits of what the patchers read (a PBR entry, a complex material JSON, a disabled texture): runs
     * their changes while no patch runs and makes every family patch again at its next load. The meshes of the paths
     * are patched here, and MeshReloadFramework reloads them with those bytes, so the reloads do not patch on the main
     * thread and stall the game's frames.
     *
     * The edits last the session: every Apply of the menu reads the files again and runs their changes after it, until
     * the game restarts. Waits for the patches that run, so not on the thread that draws.
     *
     * @return The keys of the edits whose change threw (logged), which are not kept; the others are applied.
     */
    std::vector<std::string> applyEdit(std::vector<Edit> edits,
                                       const std::vector<std::string>& reloadPaths);

    /// @brief The registered paths the loaded game shows (MRF_ForEachLoadedModel), each once; empty without
    /// MeshReloadFramework. Main thread.
    [[nodiscard]] std::vector<std::string> loadedRegisteredPaths();

    /// @brief Whether MeshReloadFramework is there to reload what an edit changes. Any thread.
    [[nodiscard]] static bool canReloadMeshes();

    /// @brief Keeps Apply from replacing the plan and the patchers' tables while the lock lives, for reading them. Any
    /// thread, and never on a thread that holds it already.
    [[nodiscard]] std::shared_lock<std::shared_mutex> sharedPipeline() { return std::shared_lock(m_pipelineLock); }

    // PatchStream::Provider.
    [[nodiscard]] std::shared_ptr<const std::vector<std::byte>> bytesFor(const std::string& path,
                                                                         SourceStream& source) override;

private:
    struct StreamEntry {
        RE::BSTSmartPointer<RE::BSResource::Stream> stream;
        std::shared_ptr<SourceStream> source;
    };

    /// @brief What a registered path serves under the current plan.
    struct ProducedMesh {
        std::shared_ptr<const std::vector<std::byte>> bytes;
        /// @brief Whether the bytes are the engine's original because no current family serves the path.
        bool isOriginal = false;
        /// @brief The path the records of the served member load once the patch pointed merged members at their group
        /// (Family::groupPath), which serves the same bytes; empty when it is the served path.
        std::string groupPath;
    };

    /// @brief The served content of a path whose bytes are not settled: no mesh has it, so the next Apply finds the
    /// path changed whatever it serves then.
    static constexpr std::uint64_t unknownContent = ~std::uint64_t { 0 };
    /// @brief The served content of the engine's original. No mesh has it either: a key holds the size in its upper
    /// half, and no mesh is 4 GB large.
    static constexpr std::uint64_t originalServed = ~std::uint64_t { 1 };

    /// @brief A model the loaded game showed when Apply was asked for (MRF_ForEachLoadedModel).
    struct LoadedModel {
        std::string path;
        const RE::TESModel* model = nullptr;
        RE::FormID formID = 0;
        bool isWeightCounterpart = false;
        /// @brief The served content of what it shows.
        std::uint64_t shown = originalServed;
        /// @brief Its record's alternate textures, by shape index.
        std::vector<std::pair<std::int32_t, const RE::BGSTextureSet*>> alternateTextures;
    };

    Runtime();

    static void onMessage(SKSE::MessagingInterface::Message* message);

    /// @brief The data-load work, after onMessage() checked the disable conditions: the uses, the plan, the streams,
    /// the background thread.
    void onDataLoaded();

    /**
     * @brief Registers with MeshReloadFramework, when it is loaded: the callback of its done reports, which Apply holds
     * for, and PGLite as the watch provider of the paths it serves, so that a watch of such a path reloads it when a
     * mesh file it is patched from changes. At data load, once the streams are registered.
     */
    void connectMeshReloadFramework();

    /// @brief MeshReloadFramework's report of finished reloads (MRF_ReloadDoneCallback): the reloads Apply asked for
    /// that it names are done. Main thread.
    static void onReloadDone(const MRF_ReloadDone& done,
                             void* context);

    /// @brief The watch provider's watch (MRF_WatchProviderWatchFn): MeshReloadFramework watches a path PGLite serves.
    static bool onWatch(const char* path,
                        void* context);

    /// @brief The watch provider's unwatch (MRF_WatchProviderUnwatchFn): no watch is left for a path.
    static void onUnwatch(const char* path,
                          void* context);

    /// @brief MRF_FileChangedFn: a mesh file a watched path is patched from changed. MeshReloadFramework's watcher
    /// thread.
    static void onFileChanged(const char* file,
                              void* context);

    /**
     * @brief Takes MeshReloadFramework's watch of a path PGLite serves: watches the loose mesh files its bytes are
     * patched from (looseInputs()).
     *
     * @return false, declining the watch, for a path patched from no loose file, or not a mesh stream of PGLite's.
     */
    bool watchPath(const std::string& path);

    /// @brief Ends the watch of a path, and the watches of the files no other watched path is patched from.
    void unwatchPath(const std::string& path);

    /**
     * @brief The loose mesh files under Data the bytes of a registered path are patched from: the file its stream
     * reads and the other file of its family's weighted pair, which the family's patch reads too. Spelled as
     * MeshReloadFramework spells files; a file only in an archive is left out, since the engine reads the archive.
     */
    [[nodiscard]] std::vector<std::string> looseInputs(const std::string& path);

    /**
     * @brief A mesh file watched paths are patched from changed: the families patched from it forget their patch, and
     * MeshReloadFramework reloads the watched paths (MRF_NotifyStreamChanged) and the other loaded paths made of it.
     */
    void reloadChangedFile(const std::string& file);

    /**
     * @brief The input-loaded work, before the engine loads the plugins: the settings and, with PGLite enabled, the
     * environment on a background thread. It needs no record and its file map takes the longest of the startup, so
     * it is built while the plugins load; the data-load work joins it (initializeInBackground).
     */
    void onInputLoaded();

    /**
     * @brief Waits for the environment build started at the input load, if one runs: what it threw is logged. For
     * the paths that end the initialization without initializeInBackground(), which joins it itself.
     */
    void waitForEarlyInitialization();

    /// @brief Detects the shader frameworks once; the SKSE plugins and ENB's proxy are loaded before the input is.
    void detectShaderFrameworks();

    /// @brief Reads settings.json, or the first-start defaults, and the enabled flag, once.
    void readSettings();

    /**
     * @brief Blocks the data-load handler until the background initialization is done, so the main menu opens with
     * PGLite ready (DESIGN.md section 4.1). Gives up with a warning after a long wait.
     */
    void waitForInitialization() const;

    /// @brief The conditions of DESIGN.md section 4.9 that need the loaded game, or nothing.
    [[nodiscard]] std::optional<std::string> detectDisableCondition() const;

    /// @brief Logs the reason, shows the notice (on the main thread, once the game runs its tasks) and keeps PGLite
    /// inert: whoever waits for the initialization is released and every stream serves the original mesh.
    void disable(const std::string& reason,
                 bool shouldShowInGame);

    /**
     * @brief The engine's own stream for a path, resolved before any registration of the path replaced it.
     *
     * @return The source, or nullptr if the engine cannot resolve the path.
     */
    [[nodiscard]] std::shared_ptr<SourceStream> resolveSource(const std::filesystem::path& path);

    /// @brief The engine's own stream of a registered path, nullptr for a path nothing is registered for.
    [[nodiscard]] std::shared_ptr<SourceStream> registeredSource(const std::string& path) const;

    /**
     * @brief Registers a stream for a path unless one is registered already.
     */
    void registerStream(const std::filesystem::path& path,
                        std::shared_ptr<SourceStream> source);

    /// @brief Resolves the sources of every family of the plan and registers the streams of their members.
    void registerPlanStreams();

    /// @brief Adds the facegen families to the plan and registers their streams.
    void registerFacegenStreams();

    /// @brief The facegen paths of every NPC form. At data load, before the game runs.
    [[nodiscard]] std::vector<std::filesystem::path> facegenPaths() const;

    /**
     * @brief The background initialization of the data-load work: the facegen streams, then the environment, joined
     * from the input-loaded thread when it was started there and built here otherwise.
     */
    void initializeInBackground();

    /// @brief The texture reader, the observer and the environment (buildEnvironment), on whichever thread builds them.
    void prepareEnvironment();
    void reportStage(const char* stage);
    void reportProgress(std::size_t done,
                        std::size_t total);

    /**
     * @brief Builds and installs the environment of the current parameters: the classification cache is read for its
     * mesh reading pass and dropped from memory once the pass saved it, and the generated textures of the session are
     * made known to the new directory. While no patch runs.
     */
    void buildEnvironment(const std::function<void(const char*)>& reportStage,
                          const Environment::ProgressCallback& reportProgress);

    /**
     * @brief Blocks until the background initialization finished, for as long as the main menu is held at most.
     *
     * @return false if it did not finish in time: the original mesh is served then, and later calls do not wait
     * again until it finishes.
     */
    [[nodiscard]] bool waitUntilReady();

    /**
     * @brief The bytes a registered path serves under the current plan: what the family of its target produces, or the
     * original mesh for a path of no current family. Under the pipeline lock, shared for an open and exclusive for
     * Apply.
     */
    [[nodiscard]] ProducedMesh produce(const std::string& path,
                                       SourceStream& source);

    /// @brief The original mesh of a stream, or nullptr if the engine's stream cannot be read.
    [[nodiscard]] static std::shared_ptr<const std::vector<std::byte>> readOriginal(const std::string& path,
                                                                                    SourceStream& source);

    /// @brief The size and the CRC32 of mesh bytes, which tell two versions of a mesh apart.
    [[nodiscard]] static std::uint64_t contentKey(const std::vector<std::byte>& bytes);

    /**
     * @brief The content key of the original mesh of a path: read through the engine's own stream of a registered
     * path, or through the engine for any other path.
     *
     * @return The key, or nothing if the mesh cannot be read.
     */
    [[nodiscard]] std::optional<std::uint64_t> originalContent(const std::string& path);

    /// @brief The alternate textures of a captured record, by shape index.
    [[nodiscard]] std::vector<std::pair<std::int32_t,
                                        const RE::BGSTextureSet*>>
    alternateTextures(const RE::TESModel& model) const;

    /**
     * @brief Patches the paths the loaded models load now and has MeshReloadFramework reload the changed ones: a path
     * whose bytes differ from what a model shows, and the record of a model whose alternate textures changed. A path
     * whose bytes are not settled (a first patch that could not read an input) is left as it is. A failure only logs.
     * Apply's worker, under the exclusive pipeline lock, after the new plan is in place.
     */
    void reloadChangedMeshes(const std::optional<std::vector<LoadedModel>>& models);

    Settings::Ini m_ini;
    PGParams m_params;
    ShaderFrameworks::Detected m_shaderFrameworks;
    std::optional<OfflineOutput::Result> m_offlineOutput;
    mutable std::mutex m_stateMutex;
    std::optional<std::string> m_disableReason;

    Uses m_uses;
    RecordSnapshot m_snapshot;
    std::vector<std::filesystem::path> m_facegenPaths;
    std::unique_ptr<Plan> m_plan;
    std::atomic<unsigned> m_planGeneration { 0 };
    unsigned m_variantCounter = 0;
    TextureSetFactory m_textureSets;
    TextureGenerator m_textures;

    PGTextures m_textureReader;
    ClassificationCache m_cache;
    std::unique_ptr<Environment> m_environment;
    std::unique_ptr<Menu> m_menu;
    /// @brief m_menu once its hooks are in place, for the plugins that open and close it from their threads (Exports).
    std::atomic<Menu*> m_installedMenu { nullptr };
    std::atomic<bool> m_isMenuKeyEnabled { true };
    /// @brief The environment build started at input load, joined by the data-load work; invalid when none was.
    std::future<void> m_earlyInitialization;
    bool m_didDetectShaderFrameworks = false;
    bool m_areSettingsRead = false;

    std::unordered_map<std::string, StreamEntry> m_streams;
    mutable std::mutex m_streamsMutex;

    /// @brief Shared by every patch, exclusive for Apply.
    std::shared_mutex m_pipelineLock;
    /// @brief The changes of the editor's edits by key, which every Apply runs again (applyEdit()). Guarded by
    /// m_pipelineLock.
    std::map<std::string, std::function<void()>> m_edits;

    /// @brief What prepareApply() found the loaded game shows, used by the apply() that follows.
    std::optional<std::vector<LoadedModel>> m_loadedModels;
    /// @brief The content key PGLite last served each path: originalServed for the engine's original, unknownContent
    /// for bytes not settled. A path without an entry was never served. Recorded with MeshReloadFramework loaded only.
    std::unordered_map<std::string, std::uint64_t> m_servedContent;
    /// @brief The bytes of the changed paths Apply patched, served once to the reload's load.
    std::unordered_map<std::string, std::shared_ptr<const std::vector<std::byte>>> m_reloadBytes;
    /// @brief Guards m_servedContent and m_reloadBytes.
    std::mutex m_contentMutex;
    /// @brief See didCheckLoadedMeshes().
    std::atomic<bool> m_didCheckLoadedMeshes { false };

    /// @brief The reloads the last Apply asked MeshReloadFramework for that it has not reported done (onReloadDone).
    struct PendingReloads {
        /// @brief Spelled as the framework reports them.
        std::unordered_set<std::string> paths;
        std::unordered_set<RE::FormID> bases;
        /// @brief The reloads asked for, done or not.
        std::size_t askedCount = 0;
        std::chrono::steady_clock::time_point askedTime;

        /// @brief Whether every reload asked for is reported done.
        [[nodiscard]] bool isEmpty() const { return paths.empty() && bases.empty(); }

        /// @brief The reloads not reported done.
        [[nodiscard]] std::size_t remainingCount() const { return paths.size() + bases.size(); }
    };
    PendingReloads m_pendingReloads;
    mutable std::mutex m_pendingReloadsMutex;

    /// @brief The paths MeshReloadFramework watches through PGLite's streams, as it spells them, with the files each
    /// one is patched from (looseInputs()).
    std::unordered_map<std::string, std::vector<std::string>> m_watchedPaths;
    /// @brief Guards m_watchedPaths, and is held while the framework's file watches change, so that the file watches
    /// always match the watched paths.
    std::mutex m_watchedPathsMutex;

    std::atomic<bool> m_isActive { false };
    std::atomic<bool> m_isReady { false };
    /// @brief Whether an open waited the whole hold for the initialization in vain.
    std::atomic<bool> m_didInitializationExpire { false };
    std::atomic<bool> m_isEnabled { true };
    std::atomic<const char*> m_stage { nullptr };
    std::atomic<std::size_t> m_progressDone { 0 };
    std::atomic<std::size_t> m_progressTotal { 0 };
    std::mutex m_readyMutex;
    std::condition_variable m_readyCondition;
};

}
