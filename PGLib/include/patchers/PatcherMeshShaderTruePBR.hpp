#pragma once

#include "PGPlugin.hpp"
#include "patchers/base/PatcherMeshShader.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGTypes.hpp"

#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Object3d.hpp"
#include "Shaders.hpp"
#include <nlohmann/json.hpp>
#include <nlohmann/json_fwd.hpp>

#include <array>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_map>
#include <vector>

/// @brief Length of the "textures\" prefix that is replaced with "textures\pbr\" in matched paths
constexpr unsigned textureStrLength = 9;

/**
 * @class PatcherMeshShaderTruePBR
 * @brief Shader patcher for True PBR, driven by the entries of the PBR JSON configs (PBRNifPatcher folder)
 *
 * An entry matches a shape by its normal or diffuse texture (match_normal, match_diffuse, path_contains) or by the
 * exact content of a slot (match1 ... match8). Every matching entry is applied in config order, each one setting the
 * shader flags, fields and texture slots its attributes ask for. The configs are loaded once with loadStatics().
 */
class PatcherMeshShaderTruePBR : public PatcherMeshShader {
private:
    // Static caches.

    /**
     * @struct TupleStrHash
     * @brief Key hash for storing a tuple of two strings
     */
    struct TupleStrHash {
        std::size_t operator()(const std::tuple<std::wstring,
                                                std::wstring>& t) const
        {
            const std::size_t hash1 = std::hash<std::wstring> { }(std::get<0>(t));
            const std::size_t hash2 = std::hash<std::wstring> { }(std::get<1>(t));

            // Combine the two hash values.
            return hash1 ^ (hash2 << 1);
        }
    };

    // Options.
    inline static bool s_checkPaths = true;
    inline static bool s_printNonExistentPaths = false;

public:
    /// @brief The extra data of a match of this patcher: its entries by their key in truePBRConfigs(), in the order
    /// they apply, each with the PBR prefix it matched
    using EntryData = std::map<size_t, std::tuple<nlohmann::json, std::wstring>>;

    /// @brief The shaders an entry can turn on that exclude each other, in the order an entry prefers them: multilayer,
    /// glint and fuzz all take the multilayer parallax shader type and its values
    static constexpr std::array<std::string_view, 3> exclusiveShaders = { "multilayer", "glint", "fuzz" };

    /**
     * @brief The exclusive shader an entry turns on: multilayer when "multilayer" is true, glint or fuzz when its
     * object is there, even empty
     *
     * @param entry Entry to check
     * @return The shader's key in exclusiveShaders, empty for none (the default PBR shader type)
     */
    [[nodiscard]] static std::string_view exclusiveShader(const nlohmann::json& entry);

    /**
     * @brief Whether the last of the matching entries decides a key on its own: every entry sets the shader type
     * (exclusiveShaders) and the hair flag, whether it has the key or not, so the entries before it do not count
     *
     * @param key Key of an entry
     * @return true for multilayer, glint, fuzz and hair
     */
    [[nodiscard]] static bool isLastEntryKey(std::string_view key);

    /**
     * @brief Get the True PBR Configs
     *
     * @return std::map<size_t, nlohmann::json>& JSON objects
     */
    static std::map<size_t,
                    nlohmann::json>&
    truePBRConfigs();

    /// @brief Where a loaded entry comes from: its config file, and its position among the entries of that file (the
    /// array, or "entries" of an object), counting the entries loadStatics() skipped.
    struct ConfigSource {
        std::filesystem::path file;
        size_t index = 0;
    };

    /**
     * @brief Get the source of every entry of truePBRConfigs(), by the same key
     *
     * @return std::map<size_t, ConfigSource>& Sources, filled by loadStatics()
     */
    static auto truePBRConfigSources() -> std::map<size_t,
                                                   ConfigSource>&;

    /**
     * @brief Prepares an entry of a config file as loadStatics() keeps it: the defaults of the file fill in the keys it
     * does not set, "texture" is copied to match_diffuse, "json" names the config, and the path keys get a leading
     * backslash
     *
     * @param entry Entry as the file has it
     * @param defaults The "default" object of the file, or null for a file that is a plain array
     * @param config Path of the config file
     * @param[out] skipReason Why the entry is skipped, for the log
     * @return The entry, or nothing for an entry loadStatics() skips: one that is not an object, or whose texture,
     * match, path_contains, nif_filter or rename key holds something other than a string
     */
    static std::optional<nlohmann::json> loadedEntry(nlohmann::json entry,
                                                     const nlohmann::json& defaults,
                                                     const std::filesystem::path& config,
                                                     std::string& skipReason);

    /**
     * @brief Replaces a loaded entry, for an editor that changed the values of the entry in its file. The keys that
     * select shapes (texture, match_diffuse, match_normal, path_contains, match1 ... match8) must be the ones the entry
     * had: the lookup tables keep them. Not while a patch runs
     *
     * @param sequence Key of the entry in truePBRConfigs()
     * @param entry The entry as loadedEntry() prepares it
     * @return false if no entry has the key
     */
    static bool replaceEntry(size_t sequence,
                             nlohmann::json entry);

    /**
     * @brief The keys in truePBRConfigs() of the entries a match of this patcher applies, in the order it applies them
     *
     * @param match Match of shouldApply()
     * @return The keys, empty for a match without entries (a mesh that is PBR already)
     */
    static std::vector<size_t> matchedEntries(const PatcherMatch& match);

    /**
     * @brief The textures the entries of a match put in the slots that do not exist: while path checks are on
     * (checksPaths()), shouldApply() drops a match that has any. An entry that deletes the shape needs no textures
     *
     * @param oldSlots Slots of the shape, as shouldApply() takes them
     * @param match Match of shouldApply()
     * @param lastEntry The match's last entry as an editor changed it, prepared as loadedEntry() does; nullptr for
     * the entry the match has
     * @return The missing textures, in slot order
     */
    static std::vector<std::wstring> missingTextures(const PGTypes::TextureSet& oldSlots,
                                                     const PatcherMatch& match,
                                                     const nlohmann::json* lastEntry = nullptr);

    /// @brief Whether shouldApply() drops a match with a missing texture, see loadOptions(). Defined with the options
    /// it reads: an inline definition would read the copy of another module.
    [[nodiscard]] static bool checksPaths();

    /**
     * @brief Get the Path Lookup JSONs objects
     *
     * @return std::map<size_t, nlohmann::json>& JSON objects
     */
    static std::map<size_t,
                    nlohmann::json>&
    pathLookupJSONs();

    /**
     * @brief Get the Path Lookup Cache object
     *
     * @return std::unordered_map<std::tuple<std::wstring, std::wstring>, bool, TupleStrHash>& Cache results for path
     * lookups
     */
    static std::unordered_map<std::tuple<std::wstring,
                                         std::wstring>,
                              bool,
                              TupleStrHash>&
    pathLookupCache();

    /**
     * @brief Get the mutex for protecting the Path Lookup Cache
     *
     * @return std::mutex& Mutex for cache protection
     */
    static std::mutex& pathLookupCacheMutex();

    /**
     * @brief Get the True PBR Diffuse Inverse lookup table
     *
     * @return std::map<std::wstring, std::vector<size_t>>& Lookup
     */
    static std::map<std::wstring,
                    std::vector<size_t>>&
    truePBRDiffuseInverse();

    /**
     * @brief Get the True PBR Normal Inverse lookup table
     *
     * @return std::map<std::wstring, std::vector<size_t>>& Lookup
     */
    static std::map<std::wstring,
                    std::vector<size_t>>&
    truePBRNormalInverse();

    /**
     * @brief Get the True PBR Match X Map
     *
     * @return std::unordered_map<PGEnums::TextureSlots, std::unordered_map<std::wstring, std::vector<size_t>>>& Lookup
     */
    static std::unordered_map<PGEnums::TextureSlots,
                              std::unordered_map<std::wstring,
                                                 std::vector<size_t>>>&
    truePBRMatchXMap();

    /**
     * @brief Get the True PBR Config Filename Fields (fields that have paths)
     *
     * @return std::vector<std::string> Filename fields
     */
    static std::vector<std::string> truePBRConfigFilenameFields();

    /**
     * @brief Get the Factory object for this patcher
     *
     * @return PatcherShader::PatcherShaderFactory Factory object
     */
    static PatcherMeshShader::PatcherMeshShaderFactory factory();

    /**
     * @brief Load the PBR configs and build the lookup tables. Call once per process, before patching
     *
     * @param pbrJSONs PBR json files to load as PBR configs, in load order
     * @param shouldMultithread Read and parse the files on the task pool (entries keep the order of pbrJSONs).
     * @throws std::runtime_error on the calling thread if a config is missing from the file map or from its archive.
     * A config that cannot be opened or parsed is reported as an error and skipped. An entry that is not an object, or
     * whose texture, match, path_contains, nif_filter or rename key holds something other than a string, is reported as
     * a warning and skipped.
     */
    static void loadStatics(const std::vector<std::filesystem::path>& pbrJSONs,
                            const bool& shouldMultithread = true);

    /**
     * @brief Get the Shader Type object (TruePBR)
     *
     * @return PGEnums::ShapeShader Shader type (TruePBR)
     */
    static PGEnums::ShapeShader shaderType();

    /**
     * @brief Construct a new Patcher True PBR patcher
     *
     * @param nifPath NIF Path to be patched
     * @param nif NIF object to be patched
     */
    PatcherMeshShaderTruePBR(std::filesystem::path nifPath,
                             nifly::NifFile* nif);

    /**
     * @brief Every shape can take True PBR
     *
     * @return true always
     */
    bool canApply(nifly::NiShape& nifShape,
                  bool isSinglepassMATO,
                  const PGPlugin::ModelRecordType& modelRecordType) override;

    /**
     * @brief Find the matches for a shape's texture set. A shape that already has the PBR flag and an existing RMAOS
     * texture gets a match without extra data first, which keeps it as it is
     *
     * @param nifShape Shape to check
     * @param[out] matches Matches found
     * @return true Found matches
     * @return false Didn't find matches
     */
    bool shouldApply(nifly::NiShape& nifShape,
                     std::vector<PatcherMatch>& matches) override;

    /**
     * @brief Find the PBR config entries that match the slots, grouped by config file
     *
     * Each match stands for one config file and carries its matching entries (in config order) as extra data. A match
     * whose resulting textures do not all exist is dropped unless path checks are disabled. Slots that already hold an
     * RMAOS texture without any matching entry get a match without extra data.
     *
     * @param oldSlots Slots to check
     * @param[out] matches Matches found, sorted so that the earliest config wins
     * @return true Found matches
     * @return false Didn't find matches
     */
    bool shouldApply(const PGTypes::TextureSet& oldSlots,
                     std::vector<PatcherMatch>& matches) override;

    /**
     * @brief Apply every entry of a match to a shape, in config order. A match without extra data leaves the shape
     * alone (pre-patched mesh)
     *
     * @param[in,out] slots Slots of the shape, updated by the entries
     * @param nifShape Shape to patch
     * @param match Match to apply
     */
    void applyPatch(PGTypes::TextureSet& slots,
                    nifly::NiShape& nifShape,
                    const PatcherMatch& match) override;

    /**
     * @brief Apply the slot changes of every entry of a match, in config order
     *
     * @param[in,out] slots Slots to patch
     * @param match Match to apply
     */
    void applyPatchSlots(PGTypes::TextureSet& slots,
                         const PatcherMatch& match) override;

    /**
     * @brief Set the plain PBR shader (default type with the PBR flag) on a shape and take the controllers off the
     * shader, as applyPatch() does. Only used when a plugin use needs the generic PBR shader; entries apply their own
     * shader through applyPatch()
     *
     * @param nifShape Shape to apply shader to
     */
    void applyShader(nifly::NiShape& nifShape) override;

    /**
     * @brief Hash of the PBR config entries and matched prefixes attached to a match (in application order)
     */
    [[nodiscard]] uint64_t matchExtraDataHash(const PatcherMatch& match) const override;

    /**
     * @brief Load options for this patcher from pgtools option strings
     *
     * @param optionsStr Options by name; "no_path_check" disables the texture existence check of matches,
     * "print_nonexistent_paths" logs a warning for every texture a match refers to that does not exist
     */
    static void loadOptions(std::unordered_map<std::string,
                                               std::string>& optionsStr);

    /**
     * @brief Load options for this patcher
     *
     * @param checkPaths Drop matches whose textures do not exist
     * @param shouldPrintNonExistentPaths Log a warning for every texture a match refers to that does not exist
     */
    static void loadOptions(const bool& checkPaths,
                            const bool& shouldPrintNonExistentPaths);

private:
    /// @brief A shape "smooth_angle" was applied to
    struct SmoothedShape {
        nifly::NiShape* shape;
        float angle; /** In degrees. */
        std::vector<nifly::Vector3> originalNormals; /** The ones of the mesh, before any smoothing. */
        std::vector<nifly::Vector3> normals; /** Its own smoothed ones, before other shapes were taken into account. */
    };

    /// @brief The shapes of the mesh "smooth_angle" was applied to so far
    std::vector<SmoothedShape> m_smoothedShapes;

    /**
     * @brief Closes the seams that smoothing one shape at a time opens: where the normals of two smoothed shapes agreed
     * in the mesh, a surface split into one shape per texture, they are smoothed across the shapes as well
     *
     * @param nifShape Shape whose own normals were just smoothed
     * @param smoothAngle Its "smooth_angle"
     * @param originalNormals Its normals before that
     */
    void smoothAcrossShapes(nifly::NiShape& nifShape,
                            float smoothAngle,
                            std::vector<nifly::Vector3> originalNormals);

    /**
     * @brief Applies a single config entry to a shape: geometry attributes (delete, smooth_angle, auto_uv, vertex
     * colors), shader fields, then enableTruePBROnShape(). The shader loses its controllers: a PBR entry cannot animate
     * a shader, and the controllers of other shader types do not fit a PBR one
     *
     * @param nifShape Shape to patch
     * @param truePBRData Entry to apply
     * @param matchedPath Matched path (PBR prefix)
     * @param[in,out] newSlots Slots of the shape, updated by the entry
     * @return true if the shape changed
     */
    bool applyOnePatch(nifly::NiShape* nifShape,
                       nlohmann::json& truePBRData,
                       const std::wstring& matchedPath,
                       PGTypes::TextureSet& newSlots);

    /**
     * @brief Applies the slot changes of a single config entry: the PBR textures derived from the matched path unless
     * locked, then the explicit slot1 ... slot8 attributes
     *
     * @param[in,out] slots Slots to patch
     * @param truePBRData Entry to apply
     * @param matchedPath Matched path (PBR prefix)
     */
    static void applyOnePatchSlots(PGTypes::TextureSet& slots,
                                   const nlohmann::json& truePBRData,
                                   const std::wstring& matchedPath);

    /**
     * @brief Enables True PBR on a shape for a config entry: applies its slots, sets the PBR flag, clears the flags of
     * other shaders and sets the shader type and fields of the entry's multilayer, glint or fuzz attributes
     *
     * @param nifShader Shader of shape
     * @param nifShaderBSLSP The same shader as a BSLightingShaderProperty
     * @param truePBRData Entry to apply
     * @param matchedPath Matched path (PBR prefix)
     * @param[in,out] newSlots Slots of the shape, updated by the entry
     * @return true if the shader changed
     */
    static bool enableTruePBROnShape(nifly::NiShader* nifShader,
                                     nifly::BSLightingShaderProperty* nifShaderBSLSP,
                                     nlohmann::json& truePBRData,
                                     const std::wstring& matchedPath,
                                     PGTypes::TextureSet& newSlots);

    // TruePBR Helpers.

    /**
     * @brief Calculate ABS of 2-element vector
     *
     * @param v vector to calculate abs of
     * @return nifly::Vector2 ABS of vector
     */
    static nifly::Vector2 abs2(nifly::Vector2 v);

    /**
     * @brief Calculates the UV scale that gives a shape a uniform texel density (the "auto_uv" attribute)
     *
     * @param uvs UVs of shape
     * @param verts Vertices of shape
     * @param tris Triangles of shape
     * @return nifly::Vector2 UV scale, the same in both directions
     */
    static nifly::Vector2 autoUVScale(const std::vector<nifly::Vector2>* uvs,
                                      const std::vector<nifly::Vector3>* verts,
                                      std::vector<nifly::Triangle>& tris);

    /**
     * @brief Get the Slot Match for a given lookup (diffuse or normal)
     *
     * @param[out] truePBRData Data that matched
     * @param texName Texture name to match
     * @param lookup Lookup table to use
     * @param nifFilterPath NIF path the "nif_filter" attribute is matched against, empty if the filter does not apply
     */
    static void getSlotMatch(std::map<size_t,
                                      std::tuple<nlohmann::json,
                                                 std::wstring>>& truePBRData,
                             const std::wstring& texName,
                             const std::map<std::wstring,
                                            std::vector<size_t>>& lookup,
                             const std::wstring& nifFilterPath);

    /**
     * @brief Get path contains match for diffuse
     *
     * @param[out] truePBRData Data that matched
     * @param[out] diffuse Texture name to patch
     * @param nifFilterPath NIF path the "nif_filter" attribute is matched against, empty if the filter does not apply
     */
    static void getPathContainsMatch(std::map<size_t,
                                              std::tuple<nlohmann::json,
                                                         std::wstring>>& truePBRData,
                                     const std::wstring& diffuse,
                                     const std::wstring& nifFilterPath);

    /**
     * @brief Get matchX match for a given lookup
     *
     * @param[out] truePBRData Data that matched
     * @param oldSlots Old slots to match
     * @param nifFilterPath NIF path the "nif_filter" attribute is matched against, empty if the filter does not apply
     */
    static void getMatchXMatch(std::map<size_t,
                                        std::tuple<nlohmann::json,
                                                   std::wstring>>& truePBRData,
                               const PGTypes::TextureSet& oldSlots,
                               const std::wstring& nifFilterPath);

    /**
     * @brief Inserts truepbr data if criteria is met
     *
     * @param[out] truePBRData Data to update
     * @param texName Texture name to insert
     * @param cfg Config ID
     * @param nifFilterPath NIF path the "nif_filter" attribute is matched against. Empty when the mesh is not subject
     * to the filter (facegen and BodySlide ShapeData meshes), in which case every entry applies.
     */
    static void insertTruePBRData(std::map<size_t,
                                           std::tuple<nlohmann::json,
                                                      std::wstring>>& truePBRData,
                                  const std::wstring& texName,
                                  size_t cfg,
                                  const std::wstring& nifFilterPath);
};
