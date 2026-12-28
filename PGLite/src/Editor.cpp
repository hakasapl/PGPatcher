#include "PCH.h"

#include "Editor.hpp"

#include "ImGuiText.hpp"
#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGModManager.hpp"
#include "PGPatcher.hpp"
#include "Runtime.hpp"
#include "Settings.hpp"
#include "patchers/PatcherMeshShaderComplexMaterial.hpp"
#include "patchers/PatcherMeshShaderTruePBR.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace PGLite {

namespace {

using ImGuiText::formatText;
using ImGuiText::textColoredWrapped;
using ImGuiText::textDisabled;
using ImGuiText::textDisabledWrapped;
using ImGuiText::textWrapped;
using ImGuiText::tooltip;
using ImGuiText::tr;
using ImGuiText::trFormat;
using ImGuiText::warningColor;

/// @brief The number of digits a color component keeps when it is written, so that a picked color reads well in the
/// file.
constexpr double colorPrecision = 10000;

std::string toUTF8(const std::filesystem::path& path) { return StringUtil::utf16toUTF8(path.wstring()); }

std::string toUTF8(const std::wstring& text) { return StringUtil::utf16toUTF8(text); }

bool isSamePath(std::string_view a,
                std::string_view b)
{
    return std::ranges::equal(a, b, [](char left, char right) {
        const auto lower = [](char ch) {
            if (ch == '/')
                return '\\';
            return ch >= 'A' && ch <= 'Z' ? static_cast<char>(ch - 'A' + 'a') : ch;
        };
        return lower(left) == lower(right);
    });
}

/// @brief The JSON of a texture: its path with the extension replaced by .json, as the patchers look it up.
std::string jsonOf(const std::string& texture)
{
    std::filesystem::path path = StringUtil::utf8toUTF16(texture);
    path.replace_extension(L".json");
    return toUTF8(path);
}

template<class Value> bool isReady(const std::future<Value>& future)
{
    return future.valid() && future.wait_for(std::chrono::seconds(0)) == std::future_status::ready;
}

/// @brief The entries of a PBR file: the file itself when it is an array, its "entries" when it is an object.
nlohmann::ordered_json* pbrEntries(nlohmann::ordered_json& file)
{
    if (file.is_array())
        return &file;
    if (file.is_object() && file.contains("entries") && file["entries"].is_array())
        return &file["entries"];

    return nullptr;
}

/// @brief An entry of a PBR file by its position among the entries, nullptr when the file has no object there.
nlohmann::ordered_json* pbrEntryAt(nlohmann::ordered_json& file,
                                   std::size_t index)
{
    auto* const entries = pbrEntries(file);
    if (!entries || index >= entries->size() || !(*entries)[index].is_object())
        return nullptr;

    return &(*entries)[index];
}

/// @brief The defaults of a PBR file: its "default" object, nullptr for a file without one.
const nlohmann::ordered_json* pbrDefaults(const nlohmann::ordered_json& file)
{
    if (!file.is_object())
        return nullptr;

    const auto it = file.find("default");
    return it != file.end() && it->is_object() ? &*it : nullptr;
}

/// @brief The JSON as text, with the indentation and the line ends of the text the file had (two spaces and LF for
/// a new file).
std::string formatted(const nlohmann::ordered_json& json,
                      const std::string& originalText)
{
    char indentChar = ' ';
    int indent = 2;
    // The white space that starts the first indented line.
    for (std::size_t lineStart = originalText.find('\n'); lineStart != std::string::npos;
         lineStart = originalText.find('\n', lineStart + 1)) {
        std::size_t end = lineStart + 1;
        while (end < originalText.size() && (originalText.at(end) == ' ' || originalText.at(end) == '\t'))
            end++;
        if (end > lineStart + 1 && end < originalText.size() && originalText.at(end) != '\r'
            && originalText.at(end) != '\n') {
            indentChar = originalText.at(lineStart + 1);
            indent = static_cast<int>(end - lineStart - 1);
            break;
        }
    }

    auto text = json.dump(indent, indentChar) + "\n";
    if (originalText.contains("\r\n")) {
        std::string withCRLF;
        withCRLF.reserve(text.size() + (text.size() / 8));
        for (const char ch : text) {
            if (ch == '\n')
                withCRLF.push_back('\r');
            withCRLF.push_back(ch);
        }
        return withCRLF;
    }

    return text;
}

/// @brief The textures a shape would be patched with when they are enabled: the ones in its height and environment
/// mask slots, and the height map and environment mask named after its diffuse texture.
std::vector<std::wstring> candidateTextures(const PGTypes::TextureSet& slots)
{
    std::vector<std::wstring> textures;
    for (const auto slot : { PGEnums::TextureSlots::Parallax, PGEnums::TextureSlots::EnvMask }) {
        const auto& texture = slots.at(static_cast<std::size_t>(slot));
        if (!texture.empty())
            textures.push_back(texture);
    }
    if (const auto& diffuse = slots.at(static_cast<std::size_t>(PGEnums::TextureSlots::Diffuse)); !diffuse.empty()) {
        const auto base = PGNIFUtil::texBase(diffuse, PGEnums::TextureSlots::Diffuse);
        textures.push_back(base + L"_p.dds");
        textures.push_back(base + L"_m.dds");
    }

    return textures;
}

/// @brief The mod a file of the load order comes from, empty for none known.
std::string modNameOf(const std::filesystem::path& file)
{
    if (!PGGlobals::isPGMMSet())
        return { };

    const auto mod = PGGlobals::pgmm()->modByFileSmart(file);
    return mod ? toUTF8(mod->name) : std::string();
}

/// @brief A value of a field as the edited entry holds it, nullptr when it does not.
const nlohmann::ordered_json* valueIn(const nlohmann::ordered_json& entry,
                                      const char* parent,
                                      const char* key)
{
    const nlohmann::ordered_json* container = &entry;
    if (parent) {
        const auto it = entry.find(parent);
        container = it != entry.end() && it->is_object() ? &*it : nullptr;
    }
    if (!container || !container->is_object())
        return nullptr;

    const auto it = container->find(key);
    return it == container->end() ? nullptr : &*it;
}

/// @brief Whether two entries hold the same values, whatever the order of their keys and the type of their numbers: a
/// value typed back to what the file has is the same.
bool isSameValue(const nlohmann::ordered_json& a,
                 const nlohmann::ordered_json& b)
{
    return nlohmann::json(a) == nlohmann::json(b);
}

/// @brief The key the configs give an entry of a PBR file now: every Apply of the menu numbers the entries again.
/// Under the pipeline lock.
std::optional<std::size_t> sequenceOf(const std::string& file,
                                      std::size_t index)
{
    for (const auto& [sequence, source] : PatcherMeshShaderTruePBR::truePBRConfigSources())
        if (source.index == index && isSamePath(toUTF8(source.file), file))
            return sequence;

    return std::nullopt;
}

}

std::string Editor::Item::key() const
{
    return kind == Kind::PBR && !entryIndexes.empty() ? std::format("{}#{}", file, entryIndexes.back()) : file;
}

Editor::Editor(Runtime& runtime)
    : m_runtime(&runtime)
{
}

Editor::~Editor() = default;

const std::vector<Editor::Section>& Editor::pbrSections()
{
    static const std::vector<Section> sections = {
        { .titleKey = "pglite.editor.sectionGeneral",
          .fields = {
              { .key = "specular_level", .type = FieldType::Number, .unsetValue = 0.04 },
              { .key = "roughness_scale", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "uv_scale", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "auto_uv", .type = FieldType::Number },
              { .key = "smooth_angle", .type = FieldType::Number },
              { .key = "zbuffer_write", .type = FieldType::Bool, .unsetValue = 1 },
              { .key = "hair", .type = FieldType::Bool },
              { .key = "rename", .type = FieldType::Text },
              { .key = "delete", .type = FieldType::Bool },
          }, },
        { .titleKey = "pglite.editor.sectionTextures",
          .fields = {
              { .key = "lock_diffuse", .type = FieldType::Bool },
              { .key = "lock_normal", .type = FieldType::Bool },
              { .key = "lock_rmaos", .type = FieldType::Bool },
              { .key = "slot1", .type = FieldType::Text },
              { .key = "slot2", .type = FieldType::Text },
              { .key = "slot3", .type = FieldType::Text },
              { .key = "slot4", .type = FieldType::Text },
              { .key = "slot5", .type = FieldType::Text },
              { .key = "slot6", .type = FieldType::Text },
              { .key = "slot7", .type = FieldType::Text },
              { .key = "slot8", .type = FieldType::Text },
          }, },
        { .titleKey = "pglite.editor.sectionEmissive",
          .fields = {
              { .key = "emissive", .type = FieldType::Bool },
              { .key = "lock_emissive", .type = FieldType::Bool },
              { .key = "emissive_scale", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "emissive_color", .type = FieldType::Color4, .unsetValue = 1 },
          }, },
        { .titleKey = "pglite.editor.sectionParallax",
          .fields = {
              { .key = "parallax", .type = FieldType::Bool },
              { .key = "lock_parallax", .type = FieldType::Bool },
              { .key = "displacement_scale", .type = FieldType::Number, .unsetValue = 1 },
          }, },
        { .titleKey = "pglite.editor.sectionSubsurface",
          .fields = {
              { .key = "subsurface", .type = FieldType::Bool },
              { .key = "subsurface_foliage", .type = FieldType::Bool },
              { .key = "subsurface_color", .type = FieldType::Color3, .unsetValue = 1 },
              { .key = "subsurface_opacity", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "lock_subsurface", .type = FieldType::Bool },
          }, },
        { .titleKey = "pglite.editor.sectionMultilayer",
          .fields = {
              { .key = "multilayer", .type = FieldType::Bool },
              { .key = "coat_color", .type = FieldType::Color3, .unsetValue = 1 },
              { .key = "coat_specular_level", .type = FieldType::Number, .unsetValue = 0.04 },
              { .key = "coat_roughness", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "coat_strength", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "coat_diffuse", .type = FieldType::Bool },
              { .key = "coat_normal", .type = FieldType::Bool },
              { .key = "coat_parallax", .type = FieldType::Bool },
              { .key = "lock_cnr", .type = FieldType::Bool },
              { .key = "inner_uv_scale", .type = FieldType::Number, .unsetValue = 1 },
          }, },
        { .titleKey = "pglite.editor.sectionGlint",
          .fields = {
              { .key = "glint", .type = FieldType::Presence },
              { .key = "screen_space_scale", .type = FieldType::Number, .parent = "glint" },
              { .key = "log_microfacet_density", .type = FieldType::Number, .parent = "glint" },
              { .key = "microfacet_roughness", .type = FieldType::Number, .parent = "glint" },
              { .key = "density_randomization", .type = FieldType::Number, .parent = "glint" },
          }, },
        { .titleKey = "pglite.editor.sectionFuzz",
          .fields = {
              { .key = "fuzz", .type = FieldType::Presence },
              { .key = "texture", .type = FieldType::Bool, .parent = "fuzz" },
              { .key = "color", .type = FieldType::Color3, .unsetValue = 1, .parent = "fuzz" },
              { .key = "weight", .type = FieldType::Number, .unsetValue = 1, .parent = "fuzz" },
          }, },
        { .titleKey = "pglite.editor.sectionVertexColors",
          .fields = {
              { .key = "vertex_colors", .type = FieldType::Bool },
              { .key = "vertex_color_lum_mult", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "vertex_color_sat_mult", .type = FieldType::Number, .unsetValue = 1 },
          }, },
        { .titleKey = "pglite.editor.sectionAlpha",
          .fields = {
              { .key = "alphaprop_flags", .type = FieldType::Integer, .unsetValue = 4844, .maximum = 65535 },
              { .key = "alphaprop_thresh", .type = FieldType::Integer, .unsetValue = 128, .maximum = 255 },
              { .key = "alphaprop_create", .type = FieldType::Bool },
              { .key = "alphaprop_delete", .type = FieldType::Bool },
          }, },
    };
    return sections;
}

const std::vector<Editor::Section>& Editor::complexMaterialSections()
{
    static const std::vector<Section> sections = {
        { .titleKey = "pglite.editor.sectionComplexMaterial",
          .fields = {
              { .key = "disabled", .type = FieldType::Bool },
              { .key = "specular_enabled", .type = FieldType::Bool },
              { .key = "specular_color", .type = FieldType::Color3, .unsetValue = 1 },
              { .key = "specular_strength", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "glossiness", .type = FieldType::Number, .unsetValue = 80 },
              { .key = "environment_map_scale", .type = FieldType::Number, .unsetValue = 1 },
              { .key = "dynamic_cubemap", .type = FieldType::Bool, .unsetValue = 1 },
          }, },
    };
    return sections;
}

const std::vector<Editor::Section>& Editor::parallaxSections()
{
    static const std::vector<Section> sections = {
        { .titleKey = "pglite.editor.sectionParallaxJSON",
          .fields = {
              { .key = "disabled", .type = FieldType::Bool },
          }, },
    };
    return sections;
}

void Editor::open(Target target)
{
    // Another mesh: its shapes are read, and the one last selected on it is selected again (selectedShape()). The same
    // mesh keeps showing what was read until it is read again.
    if (target.loadPath != m_target.loadPath)
        m_analysis.reset();
    m_target = std::move(target);
    m_message.clear();
    forgetCounts();
    analyze();
}

bool Editor::reopen()
{
    if (m_target.loadPath.empty())
        return false;

    // The game loaded and unloaded meshes while the editor was hidden.
    forgetCounts();
    return true;
}

void Editor::analyze()
{
    std::vector<std::string> knownFiles;
    knownFiles.reserve(m_files.size());
    for (const auto& [file, workingFile] : m_files)
        knownFiles.push_back(file);

    // A reading that still runs is replaced; it finishes on its own, its result unused.
    if (m_analysisFuture.valid())
        m_staleAnalyses.push_back(std::move(m_analysisFuture));
    m_planGeneration = m_runtime->planGeneration();
    m_analysisFuture = std::async(std::launch::async,
                                  [runtime = m_runtime, path = m_target.loadPath, knownFiles = std::move(knownFiles)] {
                                      return analysisOf(*runtime, path, knownFiles);
                                  });
}

Editor::Analysis Editor::analysisOf(Runtime& runtime,
                                    const std::string& path,
                                    const std::vector<std::string>& knownFiles)
{
    Analysis analysis;
    try {
        analysis.mesh = runtime.shapeMatchesOf(path);
        const auto lock = runtime.sharedPipeline();
        auto* const pgd = PGGlobals::isPGDSet() ? PGGlobals::pgd() : nullptr;
        const auto& sources = PatcherMeshShaderTruePBR::truePBRConfigSources();
        for (const auto& shapeMatch : analysis.mesh.shapes) {
            Shape shape { .match = shapeMatch, .shaderKey = "pglite.editor.shaderNone" };
            const auto& winner = shapeMatch.winner;
            if (!winner) {
                shape.noteKey = "pglite.editor.noMatch";
            } else if (winner->shader == PGEnums::ShapeShader::TruePBR) {
                shape.shaderKey = "pglite.editor.shaderPBR";
                Item item { .kind = Kind::PBR };
                const auto sequences = PatcherMeshShaderTruePBR::matchedEntries(winner->match);
                for (const auto sequence : sequences) {
                    const auto source = sources.find(sequence);
                    if (source == sources.end())
                        continue;
                    item.file = toUTF8(source->second.file);
                    item.entryIndexes.push_back(source->second.index);
                }
                if (sequences.empty() || item.entryIndexes.size() != sequences.size()) {
                    shape.noteKey = "pglite.editor.pbrInMesh";
                } else {
                    item.modName = modNameOf(StringUtil::utf8toUTF16(item.file));
                    shape.items.push_back(std::move(item));
                }
            } else if (winner->shader == PGEnums::ShapeShader::ComplexMaterial
                       || winner->shader == PGEnums::ShapeShader::VanillaParallax) {
                const bool isParallax = winner->shader == PGEnums::ShapeShader::VanillaParallax;
                Item item { .kind = isParallax ? Kind::Parallax : Kind::ComplexMaterial };
                item.texture = toUTF8(winner->match.matchedPath);
                item.file = jsonOf(item.texture);
                item.isUpgraded = isParallax && winner->shaderTransformTo == PGEnums::ShapeShader::ComplexMaterial;
                if (!isParallax)
                    shape.shaderKey = "pglite.editor.shaderComplexMaterial";
                else if (item.isUpgraded)
                    shape.shaderKey = "pglite.editor.shaderUpgraded";
                else
                    shape.shaderKey = "pglite.editor.shaderParallax";
                shape.items.push_back(std::move(item));
            } else {
                shape.noteKey = "pglite.editor.noMatch";
            }

            // A texture its JSON disabled is offered too, so that it can be enabled again.
            if (pgd) {
                for (const auto& texture : candidateTextures(shapeMatch.slots)) {
                    const auto textureUTF8 = toUTF8(texture);
                    const bool isKnown = std::ranges::any_of(shape.items, [&textureUTF8](const Item& item) {
                        return isSamePath(item.texture, textureUTF8);
                    });
                    if (isKnown || !pgd->isTextureDisabled(texture))
                        continue;

                    const bool isEnvMask
                        = textureUTF8.ends_with("_m.dds")
                        || isSamePath(
                              textureUTF8,
                              toUTF8(shapeMatch.slots.at(static_cast<std::size_t>(PGEnums::TextureSlots::EnvMask))));
                    shape.items.push_back({
                        .kind = isEnvMask ? Kind::ComplexMaterial : Kind::Parallax,
                        .file = jsonOf(textureUTF8),
                        .texture = textureUTF8,
                        .isTextureDisabled = true,
                    });
                }
            }

            for (auto& item : shape.items) {
                if (item.kind != Kind::PBR)
                    item.modName = pgd && pgd->isFile(StringUtil::utf8toUTF16(item.file))
                        ? modNameOf(StringUtil::utf8toUTF16(item.file))
                        : std::string();
                const bool isKnown = std::ranges::find(knownFiles, item.file) != knownFiles.end();
                if (!isKnown && !analysis.files.contains(item.file))
                    analysis.files.emplace(item.file, readWorkingFile(item.file, item.kind));
            }
            analysis.shapes.push_back(std::move(shape));
        }
    } catch (const std::exception& e) {
        Logger::error("The editor could not read {}: {}", path, e.what());
        analysis.shapes.clear();
        analysis.mesh.reason = "pglite.editor.unreadable";
    }

    return analysis;
}

Editor::WorkingFile Editor::readWorkingFile(const std::string& file,
                                            Kind kind)
{
    WorkingFile workingFile;
    auto* const pgd = PGGlobals::isPGDSet() ? PGGlobals::pgd() : nullptr;
    const std::filesystem::path path = StringUtil::utf8toUTF16(file);
    workingFile.doesExist = pgd != nullptr && pgd->isFile(path);
    if (!workingFile.doesExist) {
        // A texture without a JSON gets one from its first value.
        workingFile.json = nlohmann::ordered_json::object();
        workingFile.savedJson = workingFile.json;
        workingFile.isBroken = kind == Kind::PBR;
        return workingFile;
    }

    try {
        const auto bytes = pgd->file(path);
        workingFile.originalText.resize(bytes.size());
        std::ranges::transform(
            bytes, workingFile.originalText.begin(), [](std::byte b) { return static_cast<char>(b); });
        workingFile.json = nlohmann::ordered_json::parse(workingFile.originalText);
        workingFile.savedJson = workingFile.json;
        if (kind != Kind::PBR && !workingFile.json.is_object())
            workingFile.isBroken = true;
    } catch (const std::exception& e) {
        Logger::warn("The editor cannot edit {}: {}", file, e.what());
        workingFile.isBroken = true;
    }

    return workingFile;
}

Editor::WorkingFile* Editor::workingFile(const Item& item)
{
    const auto it = m_files.find(item.file);
    return it == m_files.end() ? nullptr : &it->second;
}

nlohmann::ordered_json* Editor::editedEntry(const Item& item)
{
    auto* const file = workingFile(item);
    if (!file || file->isBroken)
        return nullptr;

    if (item.kind != Kind::PBR) {
        if (!file->json.is_object())
            file->json = nlohmann::ordered_json::object();
        return &file->json;
    }

    return item.entryIndexes.empty() ? nullptr : pbrEntryAt(file->json, item.entryIndexes.back());
}

const nlohmann::ordered_json* Editor::savedEntry(const Item& item)
{
    auto* const file = workingFile(item);
    if (!file || file->isBroken)
        return nullptr;

    if (item.kind != Kind::PBR)
        return file->savedJson.is_object() ? &file->savedJson : nullptr;

    return item.entryIndexes.empty() ? nullptr : pbrEntryAt(file->savedJson, item.entryIndexes.back());
}

nlohmann::ordered_json Editor::valuesOf(const Item& item,
                                        bool isLastEntryOnly)
{
    auto* const file = workingFile(item);
    if (!file || file->isBroken)
        return nlohmann::ordered_json::object();
    if (item.kind != Kind::PBR)
        return file->json.is_object() ? file->json : nlohmann::ordered_json::object();

    // The defaults, then the matching entries in the order they apply, each overriding the keys before it: the last
    // one alone for a key it decides on its own, as loadStatics() fills the defaults into an entry.
    const auto* const defaults = pbrDefaults(file->json);
    auto values = defaults ? *defaults : nlohmann::ordered_json::object();
    const std::size_t first = isLastEntryOnly && !item.entryIndexes.empty() ? item.entryIndexes.size() - 1 : 0;
    for (std::size_t i = first; i < item.entryIndexes.size(); i++) {
        if (const auto* const entry = pbrEntryAt(file->json, item.entryIndexes.at(i)))
            for (const auto& [key, value] : entry->items())
                values[key] = value;
    }

    return values;
}

void Editor::countAffected(const Item& item)
{
    // A count dropped by forgetCounts() that still runs finishes first; destroying its future would wait for it here.
    const auto key = item.key();
    if (m_affected.contains(key) || m_affectedFutures.contains(key))
        return;

    // The loaded meshes are listed once for the counts of a generation, and each is read once for all of them.
    if (!m_loadedMeshes) {
        m_loadedMeshes = std::make_shared<LoadedMeshes>();
        m_loadedMeshes->paths = m_runtime->loadedRegisteredPaths();
    }
    m_affectedFutures.emplace(key,
                              Counting {
                                  .generation = m_countGeneration,
                                  .affected = std::async(std::launch::async,
                                                         [runtime = m_runtime, item, meshes = m_loadedMeshes] {
                                                             return affectedOf(*runtime, item, *meshes);
                                                         }),
                              });
}

Editor::LoadedMeshes::Shapes Editor::LoadedMeshes::shapesOf(Runtime& runtime,
                                                            const std::string& path)
{
    std::optional<std::promise<Shapes>> promise;
    std::shared_future<Shapes> shapes;
    {
        const std::scoped_lock lock(mutex);
        if (const auto it = byPath.find(path); it != byPath.end()) {
            shapes = it->second;
        } else {
            promise.emplace();
            shapes = promise->get_future().share();
            byPath.emplace(path, shapes);
        }
    }

    // The first count that asks reads the mesh, outside the lock; the others wait for what it read.
    if (promise) {
        try {
            promise->set_value(
                std::make_shared<const std::vector<PGPatcher::ShapeMatch>>(runtime.shapeMatchesOf(path).shapes));
        } catch (...) {
            promise->set_exception(std::current_exception());
        }
    }

    return shapes.get();
}

void Editor::forgetCounts()
{
    if (m_loadedMeshes)
        m_loadedMeshes->isStale = true;
    m_loadedMeshes.reset();
    m_affected.clear();
    m_countGeneration++;
}

Editor::Affected Editor::affectedOf(Runtime& runtime,
                                    const Item& item,
                                    LoadedMeshes& meshes)
{
    std::optional<std::size_t> sequence;
    if (item.kind == Kind::PBR) {
        const auto lock = runtime.sharedPipeline();
        sequence = sequenceOf(item.file, item.entryIndexes.back());
        if (!sequence)
            return { };
    }

    Affected affected;
    for (const auto& path : meshes.paths) {
        // A count forgetCounts() dropped is not finished: its result would be dropped too.
        if (meshes.isStale)
            return { };

        try {
            bool isPathAffected = false;
            const auto shapes = meshes.shapesOf(runtime, path);
            for (const auto& shape : *shapes) {
                if (!isAffected(item, sequence, shape))
                    continue;

                isPathAffected = true;
                if (item.kind == Kind::PBR)
                    affected.shapes.push_back({ .slots = shape.slots, .match = shape.winner->match });
            }
            if (isPathAffected)
                affected.paths.push_back(path);
        } catch (const std::exception& e) {
            Logger::warn(
                "The editor could not read {} while it counted the meshes an edit reloads: {}", path, e.what());
        }
    }

    return affected;
}

std::vector<std::string> Editor::missingTexturesOf(const EntryCheck& check)
{
    if (!PatcherMeshShaderTruePBR::checksPaths())
        return { };

    std::string skipReason;
    const auto entry = PatcherMeshShaderTruePBR::loadedEntry(
        check.entry, check.defaults, StringUtil::utf8toUTF16(check.file), skipReason);
    if (!entry)
        return { };

    // Each shape with the edited entry in place of the one it matched with: the edited entry is the last one of the
    // match, the one applied last.
    std::vector<std::string> missing;
    for (const auto& shape : check.shapes) {
        for (const auto& texture : PatcherMeshShaderTruePBR::missingTextures(shape.slots, shape.match, &*entry)) {
            auto textureUTF8 = toUTF8(texture);
            if (std::ranges::find(missing, textureUTF8) == missing.end())
                missing.push_back(std::move(textureUTF8));
        }
    }

    return missing;
}

bool Editor::isAffected(const Item& item,
                        std::optional<std::size_t> sequence,
                        const PGPatcher::ShapeMatch& shape)
{
    if (item.kind == Kind::PBR) {
        if (!sequence || !shape.winner || shape.winner->shader != PGEnums::ShapeShader::TruePBR
            || !isSamePath(toUTF8(shape.winner->match.matchedPath), item.file))
            return false;

        const auto sequences = PatcherMeshShaderTruePBR::matchedEntries(shape.winner->match);
        return std::ranges::find(sequences, *sequence) != sequences.end();
    }

    // The texture the shape is patched with, or one it would be patched with if enabled.
    if (shape.winner && isSamePath(toUTF8(shape.winner->match.matchedPath), item.texture))
        return true;

    return std::ranges::any_of(candidateTextures(shape.slots), [&item](const std::wstring& texture) {
        return isSamePath(toUTF8(texture), item.texture);
    });
}

bool Editor::draw()
{
    // An Apply of the menu read the JSON files and replaced the plan. The runtime applied what the editor applied again
    // after it, and the working copies with changes stay, applied or not; the others are read again.
    if (m_runtime->planGeneration() != m_planGeneration && !m_analysisFuture.valid()) {
        std::erase_if(m_files, [](const auto& entry) { return !entry.second.isUnsaved(); });
        forgetCounts();
        analyze();
    }

    std::erase_if(m_staleAnalyses, [](const std::future<Analysis>& stale) { return isReady(stale); });
    if (isReady(m_analysisFuture)) {
        m_analysis = m_analysisFuture.get();
        for (auto& [file, workingFile] : m_analysis->files)
            m_files.try_emplace(file, std::move(workingFile));
        m_analysis->files.clear();
        // A changed item takes what the mesh was read with now.
        for (const auto& shape : m_analysis->shapes)
            for (const auto& item : shape.items)
                if (const auto pending = m_pendingItems.find(item.key()); pending != m_pendingItems.end())
                    pending->second = item;
        if (selectedShape() >= m_analysis->shapes.size())
            selectedShape() = 0;
    }
    for (auto it = m_affectedFutures.begin(); it != m_affectedFutures.end();) {
        if (!isReady(it->second.affected)) {
            ++it;
            continue;
        }
        auto affected = it->second.affected.get();
        if (it->second.generation == m_countGeneration)
            m_affected[it->first] = std::move(affected);
        it = m_affectedFutures.erase(it);
    }
    if (isReady(m_applyFuture)) {
        auto result = m_applyFuture.get();
        // A refused edit is a changed item again, unless it changed while Apply ran: that change is checked when it
        // applies.
        for (auto& [key, textures] : result.refused) {
            const auto item = m_applyingItems.find(key);
            if (item != m_applyingItems.end() && m_pendingItems.try_emplace(key, item->second).second)
                m_refusedItems.insert_or_assign(key, std::move(textures));
        }
        m_applyingItems.clear();
        if (result.appliedCount)
            m_message = formatText(tr("pglite.editor.applied"), result.reloadCount);
        // What the patch matches may have changed with the values: the shapes are read and counted again.
        forgetCounts();
        analyze();
    }

    const auto& io = *ImGui::GetIO();
    ImGui::SetNextWindowSize(ImVec2(io.DisplaySize.x * 0.35F, io.DisplaySize.y * 0.7F), ImGui::ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.6F, io.DisplaySize.y * 0.15F), ImGui::ImGuiCond_FirstUseEver);
    bool isOpen = true;
    const auto title = tr("pglite.editor.title") + "###PGLiteEditor";
    if (ImGui::Begin(title.c_str(), &isOpen)) {
        const auto* const window = ImGui::GetCurrentWindowRead();
        try {
            drawWindow();
        } catch (const std::exception& e) {
            ImGuiText::recoverWindow(window);
            Logger::error("The editor failed to draw: {}", e.what());
            isOpen = false;
        }
    }
    ImGui::End();
    advance();

    return isOpen && !ImGui::IsKeyPressed(ImGui::ImGuiKey_Escape, false);
}

void Editor::drawWindow()
{
    // The target, its mesh, the shader and files of the shape and the shape's list stay above the scrolling fields.
    textWrapped(trFormat("pglite.editor.target", m_target.label));
    textDisabledWrapped(trFormat("pglite.editor.mesh", m_target.loadPath));
    if (m_analysis && !m_analysis->mesh.basePath.empty() && !isSamePath(m_analysis->mesh.basePath, m_target.loadPath))
        textDisabledWrapped(trFormat("pglite.editor.original", m_analysis->mesh.basePath));
    const bool hasShapes = m_analysis && !m_analysis->shapes.empty();
    if (hasShapes) {
        const auto& selected = m_analysis->shapes.at(selectedShape());
        drawShapeInfo(selected);
        // The file name of the shape's diffuse texture tells shapes apart better than their names often do; it is the
        // texture the patchers see, the record's alternate one when it has one.
        const auto shapeLabel = [](const Shape& shape) {
            const auto& diffuse = shape.match.slots.at(static_cast<std::size_t>(PGEnums::TextureSlots::Diffuse));
            if (diffuse.empty())
                return formatText(tr("pglite.editor.shapeLabel"), shape.match.shapeName.c_str(), shape.match.blockID);
            return formatText(tr("pglite.editor.shapeLabelTexture"),
                              shape.match.shapeName.c_str(),
                              shape.match.blockID,
                              toUTF8(std::filesystem::path(diffuse).filename()).c_str());
        };
        if (ImGui::BeginCombo(tr("pglite.editor.shape").c_str(), shapeLabel(selected).c_str())) {
            for (std::size_t index = 0; index < m_analysis->shapes.size(); index++) {
                const bool isSelected = index == selectedShape();
                if (ImGui::Selectable(shapeLabel(m_analysis->shapes.at(index)).c_str(), isSelected))
                    selectedShape() = index;
                if (isSelected)
                    ImGui::SetItemDefaultFocus();
            }
            ImGui::EndCombo();
        }
    }
    ImGui::Separator();

    // The buttons and the status under them, which can take more than a line in a narrow window.
    const auto state = applyState();
    const auto statusLine = status(state);
    const auto statusHeight
        = ImGui::CalcTextSize(statusLine.c_str(), nullptr, false, ImGui::GetContentRegionAvail().x).y;
    const auto applyRowHeight = (ImGui::GetFrameHeightWithSpacing() * 2) + ImGui::GetStyle()->ItemSpacing.y
        + std::max(0.0F, statusHeight - ImGui::GetTextLineHeight());
    if (ImGui::BeginChild("editor", ImVec2(0, -applyRowHeight))) {
        if (!m_analysis)
            ImGui::TextUnformatted(tr("pglite.editor.analyzing").c_str());
        else if (!hasShapes)
            textWrapped(tr(m_analysis->mesh.reason ? m_analysis->mesh.reason : "pglite.editor.noShapes"));
        else
            drawShapeFields(m_analysis->shapes.at(selectedShape()));
    }
    ImGui::EndChild();
    drawApplyRow(state, statusLine);
}

void Editor::drawShapeInfo(const Shape& shape)
{
    textWrapped(trFormat("pglite.editor.shader", tr(shape.shaderKey)));
    if (shape.noteKey)
        textDisabledWrapped(tr(shape.noteKey));

    for (const auto& item : shape.items) {
        ImGui::PushID(item.key().c_str());
        drawItemInfo(item);
        ImGui::PopID();
    }
}

void Editor::drawItemInfo(const Item& item)
{
    countAffected(item);
    const auto* const file = workingFile(item);
    if (!file) {
        ImGui::TextUnformatted(tr("pglite.editor.analyzing").c_str());
        return;
    }

    if (item.isTextureDisabled)
        textWrapped(trFormat("pglite.editor.textureDisabled", item.texture));
    std::string fileLine;
    if (!file->doesExist)
        fileLine = trFormat("pglite.editor.fileNew", item.file);
    else if (!item.modName.empty())
        fileLine = formatText(tr("pglite.editor.fileMod"), item.file.c_str(), item.modName.c_str());
    else
        fileLine = trFormat("pglite.editor.file", item.file);
    textWrapped(fileLine);
    if (file->isUnsaved()) {
        // After the file on its line when both fit, on a line of its own otherwise, wrapped in a narrow window.
        const auto note = tr("pglite.editor.unsaved");
        const auto lineWidth = ImGui::CalcTextSize(fileLine.c_str()).x + ImGui::GetStyle()->ItemSpacing.x
            + ImGui::CalcTextSize(note.c_str()).x;
        if (lineWidth <= ImGui::GetContentRegionAvail().x)
            ImGui::SameLine();
        textColoredWrapped(warningColor, note);
    }
    if (file->isBroken)
        textWrapped(tr("pglite.editor.unparsable"));
    else if (item.isUpgraded)
        textDisabledWrapped(tr("pglite.editor.upgradedNote"));
}

void Editor::drawShapeFields(const Shape& shape)
{
    for (const auto& item : shape.items) {
        ImGui::PushID(item.key().c_str());
        drawItemFields(item, shape.items.size() > 1);
        ImGui::PopID();
    }
}

void Editor::drawItemFields(const Item& item,
                            bool shouldName)
{
    auto* const file = workingFile(item);
    if (!file || file->isBroken)
        return;

    if (shouldName)
        ImGui::SeparatorText(item.file.c_str());

    const auto values = valuesOf(item, false);
    const auto lastEntryValues = valuesOf(item, true);
    const auto active = item.kind == Kind::PBR
        ? PatcherMeshShaderTruePBR::exclusiveShader(nlohmann::json(lastEntryValues))
        : std::string_view();
    const auto& sections = [&item] -> const std::vector<Section>& {
        if (item.kind == Kind::PBR)
            return pbrSections();
        if (item.kind == Kind::ComplexMaterial)
            return complexMaterialSections();
        return parallaxSections();
    }();
    // A section stays open or closed from shape to shape: Dear ImGui keeps the state per item (the ID stack holds the
    // item's key), so the editor keeps it per heading and sets it every frame. The first section starts open.
    for (std::size_t index = 0; index < sections.size(); index++) {
        const auto& section = sections.at(index);
        auto& isSectionOpen = m_openSections.try_emplace(section.titleKey, index == 0).first->second;
        ImGui::SetNextItemOpen(isSectionOpen);
        isSectionOpen = ImGui::CollapsingHeader(tr(section.titleKey).c_str());
        if (!isSectionOpen)
            continue;

        for (const auto& field : section.fields) {
            // The toggle of another exclusive shader, and the values in its object, are locked while one is on.
            const std::string_view owner = field.parent ? field.parent : field.key;
            const bool isExcluded = !active.empty() && owner != active
                && std::ranges::contains(PatcherMeshShaderTruePBR::exclusiveShaders, owner);
            const bool isLastEntryKey = field.parent == nullptr && PatcherMeshShaderTruePBR::isLastEntryKey(field.key);
            if (drawField(
                    item, field, isLastEntryKey ? lastEntryValues : values, isExcluded ? active : std::string_view())) {
                const auto key = item.key();
                m_pendingItems.insert_or_assign(key, item);
                m_refusedItems.erase(key);
                // A change made and reset leaves nothing to save.
                const auto* const edited = editedEntry(item);
                const auto* const saved = savedEntry(item);
                if (edited && saved && isSameValue(*edited, *saved))
                    file->changedEntries.erase(key);
                else
                    file->changedEntries.insert(key);
            }
        }
    }
}

bool Editor::drawField(const Item& item,
                       const Field& field,
                       const nlohmann::ordered_json& view,
                       std::string_view excludedBy)
{
    const auto* const value = valueIn(view, field.parent, field.key);
    const auto label = field.parent ? std::format("{}.{}", field.parent, field.key) : std::string(field.key);
    ImGui::PushID(label.c_str());

    // A key no file entry sets is drawn dimmed: the patcher keeps what the mesh has then.
    if (value)
        ImGui::TextUnformatted(label.c_str());
    else
        textDisabled(label);
    ImGui::SameLine(ImGui::GetFontSize() * 14);
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 14);

    // Locked while another exclusive shader is on, the Reset button with it; the toggle of the shader shows off.
    const bool isExcluded = !excludedBy.empty();
    const bool isShaderToggle = isExcluded && field.parent == nullptr;
    ImGui::BeginDisabled(isExcluded);

    std::optional<nlohmann::ordered_json> changed;
    bool isRemoved = false;
    switch (field.type) {
    case FieldType::Bool: {
        bool isChecked = value && value->is_boolean() ? value->get<bool>() : field.unsetValue != 0;
        if (isShaderToggle)
            isChecked = false;
        if (ImGui::Checkbox("##value", &isChecked))
            changed = isChecked;
        break;
    }
    case FieldType::Number: {
        double number = value && value->is_number() ? value->get<double>() : field.unsetValue;
        if (ImGui::InputDouble("##value", &number, 0, 0, "%.6g"))
            changed = number;
        break;
    }
    case FieldType::Integer: {
        int number = value && value->is_number_integer() ? value->get<int>() : static_cast<int>(field.unsetValue);
        if (ImGui::InputInt("##value", &number))
            changed = std::clamp(number, 0, field.maximum);
        break;
    }
    case FieldType::Color3:
    case FieldType::Color4: {
        const std::size_t count = field.type == FieldType::Color3 ? 3 : 4;
        std::array<float, 4> color = { };
        color.fill(static_cast<float>(field.unsetValue));
        if (value && value->is_array() && value->size() == count)
            for (std::size_t i = 0; i < count; i++)
                if (value->at(i).is_number())
                    color.at(i) = value->at(i).get<float>();
        const bool isEdited = count == 3 ? ImGui::ColorEdit3("##value", color.data(), ImGui::ImGuiColorEditFlags_Float)
                                         : ImGui::ColorEdit4("##value", color.data(), ImGui::ImGuiColorEditFlags_Float);
        if (isEdited) {
            auto array = nlohmann::ordered_json::array();
            for (std::size_t i = 0; i < count; i++)
                array.push_back(std::round(static_cast<double>(color.at(i)) * colorPrecision) / colorPrecision);
            changed = std::move(array);
        }
        break;
    }
    case FieldType::Text: {
        std::string text = value && value->is_string() ? value->get<std::string>() : std::string();
        if (ImGuiText::inputText("##value", text))
            changed = text;
        break;
    }
    case FieldType::Presence: {
        // On with an object, even an empty one; the values of the object are fields of their own.
        bool isPresent = !isShaderToggle && value != nullptr && value->is_object();
        if (ImGui::Checkbox("##value", &isPresent)) {
            if (isPresent)
                changed = nlohmann::ordered_json::object();
            else
                isRemoved = true;
        }
        break;
    }
    }
    if (isExcluded && ImGui::IsItemHovered(ImGui::ImGuiHoveredFlags_AllowWhenDisabled)) {
        const std::string shader(excludedBy);
        tooltip(formatText(tr("pglite.editor.excludedBy"), shader.c_str(), shader.c_str()));
    }

    // The value goes into the edited entry; a key of an object (glint, fuzz) into that object of the entry.
    auto* const entry = editedEntry(item);
    if (isRemoved && entry)
        entry->erase(field.key);
    if (changed && entry) {
        auto* target = entry;
        if (field.parent) {
            // An object the entry does not have yet starts from what the view shows of it.
            if (!entry->contains(field.parent) || !(*entry)[field.parent].is_object()) {
                const auto* const shown = valueIn(view, nullptr, field.parent);
                (*entry)[field.parent] = shown && shown->is_object() ? *shown : nlohmann::ordered_json::object();
            }
            target = &(*entry)[field.parent];
        }
        (*target)[field.key] = *changed;
    }

    // A key that differs from what the file on disk holds, as read or as last saved, can go back to that.
    bool isReset = false;
    const auto* const saved = savedEntry(item);
    if (entry && saved) {
        const auto* const now = valueIn(*entry, field.parent, field.key);
        const auto* const before = valueIn(*saved, field.parent, field.key);
        const bool isChanged = now != nullptr && before != nullptr ? *now != *before : now != before;
        if (isChanged) {
            ImGui::SameLine();
            if (ImGui::SmallButton(tr("pglite.editor.reset").c_str())) {
                auto* target = entry;
                if (field.parent)
                    target = entry->contains(field.parent) ? &(*entry)[field.parent] : nullptr;
                if (target && before)
                    (*target)[field.key] = *before;
                else if (target)
                    target->erase(field.key);
                // An object the edit added for this key goes when it holds nothing else.
                if (field.parent && target && target->empty() && !valueIn(*saved, nullptr, field.parent))
                    entry->erase(field.parent);
                isReset = true;
            }
        }
    }

    ImGui::EndDisabled();
    ImGui::PopID();
    return ((changed.has_value() || isRemoved) && entry != nullptr) || isReset;
}

std::vector<std::string> Editor::shownPendingKeys() const
{
    std::vector<std::string> keys;
    if (!m_analysis)
        return keys;

    for (const auto& shape : m_analysis->shapes) {
        for (const auto& item : shape.items) {
            auto key = item.key();
            if (m_pendingItems.contains(key) && !m_refusedItems.contains(key)
                && std::ranges::find(keys, key) == keys.end())
                keys.push_back(std::move(key));
        }
    }

    return keys;
}

const std::vector<std::string>* Editor::shownRefusal() const
{
    if (!m_analysis)
        return nullptr;

    for (const auto& shape : m_analysis->shapes) {
        for (const auto& item : shape.items)
            if (const auto refused = m_refusedItems.find(item.key()); refused != m_refusedItems.end())
                return &refused->second;
    }

    return nullptr;
}

std::set<std::string> Editor::shownUnsavedFiles() const
{
    std::set<std::string> files;
    if (!m_analysis)
        return files;

    for (const auto& shape : m_analysis->shapes) {
        for (const auto& item : shape.items) {
            const auto file = m_files.find(item.file);
            if (file != m_files.end() && file->second.isUnsaved())
                files.insert(item.file);
        }
    }

    return files;
}

bool Editor::getReloadPaths(const std::vector<std::string>& keys,
                            std::set<std::string>& paths)
{
    bool isCounted = true;
    for (const auto& key : keys) {
        if (const auto counted = m_affected.find(key); counted != m_affected.end()) {
            paths.insert(counted->second.paths.begin(), counted->second.paths.end());
            continue;
        }

        isCounted = false;
        if (const auto pending = m_pendingItems.find(key); pending != m_pendingItems.end())
            countAffected(pending->second);
    }

    return isCounted;
}

Editor::ApplyState Editor::applyState()
{
    ApplyState state { .keys = shownPendingKeys(), .refusal = shownRefusal(), .unsavedFiles = shownUnsavedFiles() };
    std::set<std::string> paths;
    state.isCounted = getReloadPaths(state.keys, paths);
    state.reloadCount = paths.size();
    return state;
}

std::string Editor::status(const ApplyState& state) const
{
    if (m_applyFuture.valid() || !m_filesToSave.empty())
        return tr("pglite.editor.applying");

    // A value the PBR patcher cannot apply would take the shape out of PBR, and the editor with it.
    if (state.refusal) {
        if (state.refusal->empty())
            return tr("pglite.editor.applyFailed");

        std::string list;
        for (const auto& texture : *state.refusal)
            list += list.empty() ? texture : ", " + texture;
        return trFormat("pglite.editor.missingTextures", list);
    }

    if (!state.keys.empty()) {
        if (!state.isCounted)
            return tr("pglite.editor.counting");

        // With auto update the changes wait only while a field still takes the value.
        return formatText(tr(m_isAutoUpdate ? "pglite.editor.reloadCountAuto" : "pglite.editor.reloadCount"),
                          state.reloadCount);
    }

    return m_message.empty() ? tr("pglite.editor.nothingToApply") : m_message;
}

void Editor::drawApplyRow(const ApplyState& state,
                          const std::string& status)
{
    ImGui::Separator();
    const bool isApplying = m_applyFuture.valid();
    const bool isSaving = !m_filesToSave.empty();

    ImGui::BeginDisabled(state.keys.empty() || !state.isCounted || isApplying || isSaving);
    if (ImGui::Button(tr("pglite.editor.apply").c_str()))
        apply(state.keys);
    ImGui::EndDisabled();

    // Save to JSON applies what is not applied yet in the files it writes, then writes them once that Apply is done
    // (advance()), so the files never hold values the game does not show.
    ImGui::SameLine();
    ImGui::BeginDisabled(state.unsavedFiles.empty() || isSaving || state.refusal != nullptr);
    if (ImGui::Button(tr("pglite.editor.save").c_str())) {
        m_message.clear();
        m_filesToSave = state.unsavedFiles;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::Checkbox(tr("pglite.editor.autoUpdate").c_str(), &m_isAutoUpdate);

    textWrapped(status);
}

void Editor::advance()
{
    if (m_applyFuture.valid())
        return;

    std::vector<std::string> keys;
    if (!m_filesToSave.empty()) {
        // The changes of the files to write, of any mesh, are applied first; then the files are written. A change Apply
        // refused keeps its file from being written, as it would hold a value the game does not show.
        for (const auto& [key, item] : m_pendingItems) {
            if (!m_filesToSave.contains(item.file))
                continue;

            if (m_refusedItems.contains(key)) {
                m_filesToSave.clear();
                m_message = trFormat("pglite.editor.saveRefused", item.file);
                return;
            }
            keys.push_back(key);
        }
        if (keys.empty()) {
            saveFiles(std::exchange(m_filesToSave, { }));
            return;
        }
    } else if (m_isAutoUpdate && !ImGui::IsAnyItemActive()) {
        // A value is entered once no field takes it: a text as it is typed, a number as its arrows are held or a
        // color as it is picked applies when that ends.
        keys = shownPendingKeys();
    }

    std::set<std::string> paths;
    if (!keys.empty() && getReloadPaths(keys, paths))
        apply(keys);
}

void Editor::apply(const std::vector<std::string>& keys)
{
    std::vector<ApplyTask> tasks;
    for (const auto& key : keys) {
        const auto pending = m_pendingItems.find(key);
        if (pending == m_pendingItems.end())
            continue;

        const auto item = pending->second;
        m_pendingItems.erase(pending);
        const auto* const entry = editedEntry(item);
        const auto* const file = workingFile(item);
        if (!entry || !file)
            continue;

        // Copies for the background and the runtime, which use them while the working copies change. The count goes
        // with the task: the end of the Apply drops the counts anyway (forgetCounts()).
        const auto* const defaults = pbrDefaults(file->json);
        auto entryCopy = nlohmann::json(*entry);
        auto defaultsCopy = defaults ? nlohmann::json(*defaults) : nlohmann::json();
        Affected affected;
        if (const auto counted = m_affected.extract(key))
            affected = std::move(counted.mapped());

        ApplyTask task { .paths = std::move(affected.paths) };
        // A PBR edit is checked on the loaded shapes the entry applies to and on the shapes shown, which need not be
        // loaded (pgedit with a base form).
        if (item.kind == Kind::PBR) {
            EntryCheck check {
                .file = item.file,
                .entry = entryCopy,
                .defaults = defaultsCopy,
                .shapes = std::move(affected.shapes),
            };
            if (m_analysis) {
                for (const auto& shape : m_analysis->shapes) {
                    const bool isShapeItem = std::ranges::any_of(
                        shape.items, [&key](const Item& shapeItem) { return shapeItem.key() == key; });
                    if (isShapeItem && shape.match.winner)
                        check.shapes.push_back({ .slots = shape.match.slots, .match = shape.match.winner->match });
                }
            }
            task.check = std::move(check);
        }
        task.edit = { .key = key, .change = changeOf(item, std::move(entryCopy), std::move(defaultsCopy)) };

        m_applyingItems.insert_or_assign(key, item);
        tasks.push_back(std::move(task));
    }
    if (tasks.empty())
        return;

    m_message.clear();
    m_applyFuture = std::async(std::launch::async, [runtime = m_runtime, tasks = std::move(tasks)] {
        // Nothing is thrown to the thread that draws, where the menu would close: an edit that fails comes back as a
        // change, refused without textures, so that auto update does not try it again until it changes.
        ApplyResult result;
        const auto refuseAll = [&result, &tasks] {
            for (const auto& task : tasks)
                result.refused.try_emplace(task.edit.key);
            result.appliedCount = 0;
        };
        try {
            std::vector<Runtime::Edit> edits;
            std::set<std::string> paths;
            {
                // The check reads the directory and the configs, which an Apply of the menu replaces.
                const auto lock = runtime->sharedPipeline();
                for (const auto& task : tasks) {
                    if (task.check) {
                        if (auto missing = missingTexturesOf(*task.check); !missing.empty()) {
                            Logger::warn("Editor: the edit of {} is not applied, the PBR patcher would skip the entry "
                                         "for its missing textures: {}",
                                         task.edit.key,
                                         missing.front());
                            result.refused.emplace(task.edit.key, std::move(missing));
                            continue;
                        }
                    }
                    edits.push_back(task.edit);
                    paths.insert(task.paths.begin(), task.paths.end());
                }
            }

            result.reloadCount = paths.size();
            if (!edits.empty()) {
                const auto failed = runtime->applyEdit(edits, std::vector<std::string>(paths.begin(), paths.end()));
                for (const auto& key : failed)
                    result.refused.try_emplace(key);
                result.appliedCount = edits.size() - failed.size();
                Logger::info("Editor: applied {} edits", result.appliedCount);
            }
        } catch (const std::exception& e) {
            Logger::error("Editor: Apply failed: {}", e.what());
            refuseAll();
        } catch (...) {
            Logger::error("Editor: Apply failed with an unknown exception");
            refuseAll();
        }
        return result;
    });
}

std::function<void()> Editor::changeOf(const Item& item,
                                       nlohmann::json entry,
                                       nlohmann::json defaults)
{
    if (item.kind == Kind::PBR) {
        return [file = item.file,
                index = item.entryIndexes.back(),
                entry = std::move(entry),
                defaults = std::move(defaults)] {
            const auto sequence = sequenceOf(file, index);
            if (!sequence) {
                Logger::warn("Entry {} of {} is not loaded, its edit is not applied", index + 1, file);
                return;
            }

            std::string skipReason;
            auto loaded
                = PatcherMeshShaderTruePBR::loadedEntry(entry, defaults, StringUtil::utf8toUTF16(file), skipReason);
            if (!loaded) {
                Logger::warn("The edited entry of {} is not applied: {}", file, skipReason);
                return;
            }
            std::ignore = PatcherMeshShaderTruePBR::replaceEntry(*sequence, std::move(*loaded));
        };
    }

    return [isComplexMaterial = item.kind == Kind::ComplexMaterial, texture = item.texture, entry = std::move(entry)] {
        const std::filesystem::path path = StringUtil::utf8toUTF16(texture);
        if (isComplexMaterial)
            PatcherMeshShaderComplexMaterial::setMaterialMeta(path, entry);
        const auto disabled = entry.find("disabled");
        const bool isDisabled = disabled != entry.end() && disabled->is_boolean() && disabled->get<bool>();
        if (PGGlobals::isPGDSet())
            std::ignore = PGGlobals::pgd()->setTextureDisabled(path, isDisabled);
    };
}

void Editor::saveFiles(const std::set<std::string>& files)
{
    std::vector<std::string> saved;
    std::vector<std::string> failed;
    for (const auto& file : files) {
        const auto it = m_files.find(file);
        if (it == m_files.end() || !it->second.isUnsaved())
            continue;

        // Through the data folder, as the game sees it: a mod manager's virtual file system writes an existing file
        // where it is and puts a new one where it puts every file a program creates.
        auto& workingFile = it->second;
        const auto path = Settings::dataFolder() / StringUtil::utf8toUTF16(file);
        const auto text = formatted(workingFile.json, workingFile.originalText);
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out << text;
        out.close();
        if (!out) {
            Logger::error(L"The editor could not write {}", path.wstring());
            failed.push_back(file);
            continue;
        }

        Logger::info("Editor: saved {}", file);
        if (workingFile.originalText.empty())
            workingFile.originalText = text;
        workingFile.doesExist = true;
        workingFile.savedJson = workingFile.json;
        workingFile.changedEntries.clear();
        saved.push_back(file);
    }

    // After the Apply that Save to JSON ran first, the message says both.
    const auto result = !failed.empty() ? trFormat("pglite.editor.saveFailed", failed.front())
                                        : formatText(tr("pglite.editor.saved"), saved.size());
    if (!failed.empty() || !saved.empty())
        m_message = m_message.empty() ? result : m_message + " " + result;
}

}
