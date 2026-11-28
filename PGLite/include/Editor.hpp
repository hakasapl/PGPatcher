#pragma once

#include "PGPatcher.hpp"
#include "Runtime.hpp"

#include <nlohmann/json.hpp>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace PGLite {

/**
 * @brief The mesh editor that the pgedit console command opens: the shapes of a record's mesh, the shader PGLite gives
 * each one, and the values of the file that decides it, edited in game.
 *
 * The file is the one that wins in the load order, which the editor names and does not let change. For a PBR shape it
 * is the PBR JSON whose entries match the shape: the editor shows the file's defaults and every matching entry merged
 * in order, and a value changed goes into the last matching entry, the one applied last. For a complex material or a
 * parallax shape it is the JSON of the texture the shape is patched with, which is created when the texture has none.
 * A texture its JSON disabled is offered as well, so that it can be enabled again.
 *
 * Apply hands the changed values of the shown mesh to the patchers in memory, makes every family patch again at its
 * next load, and has MeshReloadFramework reload the loaded meshes the changed entry or texture applies to; their number
 * shows under the buttons. A PBR edit that needs a texture that does not exist is refused: the patcher would skip the
 * entry and the shapes would lose PBR, the editor's view of them with it. Auto update applies a changed value once it
 * is entered. Apply works on copies it takes as it starts: a value changed while it runs stays a change, for the next
 * Apply. Save to JSON applies what is not applied yet in the files of the shown mesh, then writes them, through the
 * game's data folder (a mod manager's virtual file system puts a new file where it puts every file a program creates).
 *
 * The values last the session, applied or not: a working copy with changes stays when the editor hides or edits
 * another mesh, and shows them again on every mesh that uses it. What Apply applied, the runtime keeps and applies
 * again after every Apply of the menu (Runtime::applyEdit()); what it did not stays in the editor only, until its own
 * Apply. The game's next start reads the files.
 *
 * The editor needs MeshReloadFramework, which is what shows an Apply: without it pgedit refuses, the editor's key does
 * nothing and the editor never opens. Everything runs on the thread that draws, except the reading of the meshes, the
 * counting of the loaded meshes and Apply, which run in the background.
 */
class Editor {
public:
    /// @brief The record model pgedit edits, with the name the console gave it.
    struct Target {
        const RE::TESModel* model = nullptr;
        std::string label;
    };

    explicit Editor(Runtime& runtime);
    ~Editor();
    Editor(const Editor&) = delete;
    Editor& operator=(const Editor&) = delete;
    Editor(Editor&&) = delete;
    Editor& operator=(Editor&&) = delete;

    /// @brief Shows the editor on a target and reads its mesh in the background; the shape last selected on the mesh
    /// is selected again. The thread that draws.
    void open(Target target);

    /// @brief Shows the editor on the target it had, which is none before the first pgedit. The thread that draws.
    void show();

    [[nodiscard]] bool isShown() const { return m_isShown; }

    void close() { m_isShown = false; }

    /// @brief Draws the window into the menu's frame and takes in what the background work finished. The thread that
    /// draws, inside a Dear ImGui frame.
    void draw();

private:
    enum class Kind : std::uint8_t { PBR, ComplexMaterial, Parallax };

    /// @brief A file a shape is edited in: the one that decides its shader, or the JSON of a texture its JSON disabled.
    struct Item {
        Kind kind = Kind::PBR;
        /// @brief The JSON, relative to the data folder, lower case.
        std::string file;
        /// @brief Complex material and parallax: the texture the JSON belongs to.
        std::string texture;
        /// @brief PBR: the positions among the entries of the file of the entries that match the shape, in the order
        /// they apply; the last is the edited one. The configs number the entries again at every Apply of the menu,
        /// so their keys there are looked up when they are needed.
        std::vector<std::size_t> entryIndexes;
        /// @brief The mod the file comes from, empty for none known or a file to create.
        std::string modName;
        /// @brief Parallax: the match is upgraded to complex material, which reads no complex material JSON.
        bool isUpgraded = false;
        /// @brief Whether its JSON disables the texture now, which the editor offers so that it can be enabled again.
        bool isTextureDisabled = false;

        /// @brief What tells two items apart: the file, and for PBR the edited entry.
        [[nodiscard]] std::string key() const;
    };

    /// @brief One patchable shape of the target's mesh, with what it is edited in.
    struct Shape {
        PGPatcher::ShapeMatch match;
        /// @brief A translation key for the shader, and one for why nothing can be edited (nullptr when something can).
        const char* shaderKey = nullptr;
        const char* noteKey = nullptr;
        std::vector<Item> items;
    };

    /// @brief A JSON file as the editor edits it.
    struct WorkingFile {
        nlohmann::ordered_json json;
        /// @brief The text the file had, for its indentation and line ends; empty for a file to create.
        std::string originalText;
        bool doesExist = false;
        /// @brief Whether the file cannot be parsed, so it is shown and not edited.
        bool isBroken = false;
        /// @brief The JSON as the file holds it, read or last saved; an object for a file to create.
        nlohmann::ordered_json savedJson;
        /// @brief The items whose entry holds values the file on disk does not, by key: a change made and reset is
        /// none.
        std::set<std::string> changedEntries;

        /// @brief Whether the working copy holds values the file on disk does not.
        [[nodiscard]] bool isUnsaved() const { return !changedEntries.empty(); }
    };

    /// @brief What the background reading of the target's mesh found, with the files of its items the editor did not
    /// read yet.
    struct Analysis {
        Runtime::MeshShapes mesh;
        std::vector<Shape> shapes;
        std::map<std::string, WorkingFile> files;
    };

    /// @brief How a value of an entry is edited. Presence is an object whose presence turns a shader on (glint, fuzz),
    /// whatever it holds.
    enum class FieldType : std::uint8_t { Bool, Number, Integer, Color3, Color4, Text, Presence };

    /// @brief A key of an entry the editor offers, with the value it shows while the key is not set.
    struct Field {
        const char* key = nullptr;
        FieldType type = FieldType::Bool;
        double unsetValue = 0;
        /// @brief Integer: the largest value, the smallest being 0.
        int maximum = 0;
        /// @brief The object the key sits in (glint, fuzz), nullptr for the entry itself.
        const char* parent = nullptr;
    };

    /// @brief A group of fields under a heading.
    struct Section {
        const char* titleKey = nullptr;
        std::vector<Field> fields;
    };

    /// @brief A shape a PBR entry applies to, as the patcher matched it: its slots and the match of the entry's file.
    struct ShapeCheck {
        PGTypes::TextureSet slots;
        PatcherMeshShader::PatcherMatch match;
    };

    /// @brief What an item applies to among the loaded meshes: their paths, and for PBR the shapes, which an edit of
    /// the entry must not make lose their match.
    struct Affected {
        std::vector<std::string> paths;
        std::vector<ShapeCheck> shapes;
    };

    /**
     * @brief The loaded meshes of one generation of counts: their paths, listed once on the thread that draws, and the
     * shapes of each, read once for every item counted. forgetCounts() marks it stale, which the counts that run see
     * and stop at.
     */
    struct LoadedMeshes {
        using Shapes = std::shared_ptr<const std::vector<PGPatcher::ShapeMatch>>;

        std::vector<std::string> paths;
        std::atomic<bool> isStale { false };
        std::mutex mutex;
        /// @brief The shapes of each path a count asked for, guarded by mutex; a read that runs is waited for.
        std::map<std::string, std::shared_future<Shapes>> byPath;

        /// @brief The shape matches of a loaded path, read by the first count that asks for them. Throws what the read
        /// threw. Background.
        [[nodiscard]] Shapes shapesOf(Runtime& runtime,
                                      const std::string& path);
    };

    /// @brief A count of the loaded meshes an item applies to, which keeps its result only if no forgetCounts() came
    /// between.
    struct Counting {
        unsigned generation = 0;
        std::future<Affected> affected;
    };

    /// @brief What a PBR edit is checked with before it is applied: the edited entry and the shapes it applies to.
    struct EntryCheck {
        std::string file;
        nlohmann::json entry;
        nlohmann::json defaults;
        std::vector<ShapeCheck> shapes;
    };

    /// @brief One edit of an Apply, with the loaded paths it reloads and, for PBR, its check.
    struct ApplyTask {
        Runtime::Edit edit;
        std::vector<std::string> paths;
        std::optional<EntryCheck> check;
    };

    /// @brief What an Apply did: the loaded meshes it reloads, and the edits it refused with the textures they lack,
    /// none for an edit that failed (logged).
    struct ApplyResult {
        std::size_t appliedCount = 0;
        std::size_t reloadCount = 0;
        std::map<std::string, std::vector<std::string>> refused;
    };

    [[nodiscard]] static const std::vector<Section>& pbrSections();
    [[nodiscard]] static const std::vector<Section>& complexMaterialSections();
    [[nodiscard]] static const std::vector<Section>& parallaxSections();

    /// @brief Reads the target's mesh in the background.
    void analyze();

    /// @brief The shapes of the mesh with their items, and the files of the items that are not among the known ones.
    /// Background; takes the shared pipeline lock.
    [[nodiscard]] static Analysis analysisOf(Runtime& runtime,
                                             const std::string& path,
                                             const std::vector<std::string>& knownFiles);

    /// @brief Reads a file as the editor edits it. Under the shared pipeline lock.
    [[nodiscard]] static WorkingFile readWorkingFile(const std::string& file,
                                                     Kind kind);

    /// @brief Starts counting the loaded meshes an item applies to, in the background, unless that runs or ran.
    void countAffected(const Item& item);

    /// @brief Drops the counts, for the loaded meshes or what the patches match changed; counts that run then are
    /// dropped as they finish.
    void forgetCounts();

    /// @brief The loaded paths whose mesh has a shape the item applies to, with those shapes for PBR. Background.
    [[nodiscard]] static Affected affectedOf(Runtime& runtime,
                                             const Item& item,
                                             LoadedMeshes& meshes);

    /**
     * @brief The textures the edited entry of a check needs on its shapes that do not exist, which would make the PBR
     * patcher drop the shapes' match (PatcherMeshShaderTruePBR::missingTextures()); empty while it checks no paths.
     * Under the shared pipeline lock.
     */
    [[nodiscard]] static std::vector<std::string> missingTexturesOf(const EntryCheck& check);

    /**
     * @brief Whether an item applies to a shape: its match uses the entry or the texture, or the texture is one the
     * shape would match if enabled.
     *
     * @param sequence PBR: the key of the edited entry in the configs now.
     */
    [[nodiscard]] static bool isAffected(const Item& item,
                                         std::optional<std::size_t> sequence,
                                         const PGPatcher::ShapeMatch& shape);

    /// @brief The keys of the changed items of the shapes shown that Apply can apply: not one it refused, until it
    /// changes again.
    [[nodiscard]] std::vector<std::string> shownPendingKeys() const;

    /// @brief The textures the first refused item of the shapes shown lacks, none for an item whose Apply failed;
    /// nullptr when no item of the shapes is refused.
    [[nodiscard]] const std::vector<std::string>* shownRefusal() const;

    /// @brief The files of the shapes shown that hold changes not saved, which Save to JSON writes.
    [[nodiscard]] std::set<std::string> shownUnsavedFiles() const;

    /// @brief Adds the loaded paths the changes of the keys reload, and starts the counts that are missing. Returns
    /// whether every count is done.
    bool getReloadPaths(const std::vector<std::string>& keys,
                        std::set<std::string>& paths);

    /// @brief The working copy of an item's file, nullptr when the analysis did not read it. The thread that draws.
    [[nodiscard]] WorkingFile* workingFile(const Item& item);

    /// @brief The shape selected on the mesh shown, 0 until one is.
    [[nodiscard]] std::size_t& selectedShape() { return m_selectedShapes[m_loadPath]; }

    /// @brief The entry a value changed goes into: the edited PBR entry, or the whole JSON of a texture.
    [[nodiscard]] nlohmann::ordered_json* editedEntry(const Item& item);

    /// @brief The edited entry as the file on disk holds it, as read or as last saved, which Reset goes back to.
    [[nodiscard]] const nlohmann::ordered_json* savedEntry(const Item& item);

    /**
     * @brief The values the fields show: for PBR the file's defaults and the matching entries merged in the order they
     * apply, for a texture its JSON.
     *
     * @param isLastEntryOnly PBR: the edited entry alone with the defaults, for the keys the last entry decides
     * (PatcherMeshShaderTruePBR::isLastEntryKey()).
     */
    [[nodiscard]] nlohmann::ordered_json valuesOf(const Item& item,
                                                  bool isLastEntryOnly);

    /// @brief What the window holds: the target, the shape with its files and fields, and the buttons under them.
    void drawWindow();

    /// @brief The shader of a shape and the files it is edited in, above the shape's list.
    void drawShapeInfo(const Shape& shape);
    void drawItemInfo(const Item& item);

    /// @brief The fields of a shape's files, in the part of the window that scrolls.
    void drawShapeFields(const Shape& shape);

    /**
     * @brief The fields of one file of a shape.
     *
     * @param shouldName Whether the fields come under the file's name: when the shape is edited in more than one file.
     */
    void drawItemFields(const Item& item,
                        bool shouldName);

    /**
     * @brief Draws one field and puts a changed value into the edited entry. Returns whether it changed.
     *
     * @param excludedBy The exclusive shader that is on when the field belongs to another one (multilayer, glint,
     * fuzz): the field is locked then, and its toggle shows off. Empty otherwise.
     */
    bool drawField(const Item& item,
                   const Field& field,
                   const nlohmann::ordered_json& view,
                   std::string_view excludedBy);

    /// @brief What the bottom of the window shows for the shapes shown, worked out once a frame.
    struct ApplyState {
        /// @brief The changes Apply can apply, and the loaded meshes they reload once every count is done.
        std::vector<std::string> keys;
        std::size_t reloadCount = 0;
        bool isCounted = true;
        /// @brief See shownRefusal().
        const std::vector<std::string>* refusal = nullptr;
        /// @brief The files Save to JSON writes.
        std::set<std::string> unsavedFiles;
    };

    [[nodiscard]] ApplyState applyState();

    /// @brief The line under the buttons: what Apply does or did, or what Save to JSON did.
    [[nodiscard]] std::string status(const ApplyState& state) const;

    /// @brief Apply, Save to JSON and Auto update, with the status under them.
    void drawApplyRow(const ApplyState& state,
                      const std::string& status);

    /// @brief Starts what waits for its turn: the Apply of Save to JSON and the save after it, or the Apply of auto
    /// update once no field takes a value. Called after the window, while the frame is still begun.
    void advance();

    /// @brief Applies the changed items of the keys in memory and reloads what they apply to, in the background.
    void apply(const std::vector<std::string>& keys);

    /// @brief The change of an item for the runtime, made from copies of the edited entry and the file's defaults: it
    /// runs in the background, and again at every Apply of the menu.
    [[nodiscard]] static std::function<void()> changeOf(const Item& item,
                                                        nlohmann::json entry,
                                                        nlohmann::json defaults);

    /// @brief Writes the working copies of the files that hold changes. Save to JSON applies the changes of the files
    /// not applied yet first, and calls this once that Apply is done.
    void saveFiles(const std::set<std::string>& files);

    Runtime* m_runtime;
    /// @brief Read from other threads too, by the menu's isOpen().
    std::atomic<bool> m_isShown { false };
    Target m_target;
    std::string m_loadPath;
    unsigned m_planGeneration = 0;

    std::future<Analysis> m_analysisFuture;
    /// @brief Readings a newer one replaced, kept until they finish: destroying a future of std::async waits for it.
    std::vector<std::future<Analysis>> m_staleAnalyses;
    std::optional<Analysis> m_analysis;
    /// @brief The shape selected on each mesh, by load path, so that it is selected again when the mesh is.
    std::map<std::string, std::size_t> m_selectedShapes;
    /// @brief Whether each section is open, by its heading, the same for every shape and mesh.
    std::map<std::string, bool> m_openSections;

    /// @brief The working copies, by file.
    std::map<std::string, WorkingFile> m_files;
    /// @brief The items changed and not applied yet, by key, of every mesh edited.
    std::map<std::string, Item> m_pendingItems;

    /// @brief What each item applies to, by item, once counted, and the counts that run.
    std::map<std::string, Affected> m_affected;
    std::map<std::string, Counting> m_affectedFutures;
    unsigned m_countGeneration = 0;
    /// @brief The loaded meshes the counts of this generation read, nullptr until one starts.
    std::shared_ptr<LoadedMeshes> m_loadedMeshes;

    std::future<ApplyResult> m_applyFuture;
    /// @brief The items the running Apply applies, by key, for the ones it refuses to be changed items again.
    std::map<std::string, Item> m_applyingItems;
    /// @brief The changed items Apply refused, by key, with the textures they lack, until they change again.
    std::map<std::string, std::vector<std::string>> m_refusedItems;
    /// @brief Whether a changed value applies once it is entered.
    bool m_isAutoUpdate = true;
    /// @brief The files Save to JSON writes once the changes in them are applied, empty when it was not asked for.
    std::set<std::string> m_filesToSave;
    std::string m_message;
};

}
