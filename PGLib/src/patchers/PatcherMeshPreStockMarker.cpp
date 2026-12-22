#include "patchers/PatcherMeshPreStockMarker.hpp"

#include "patchers/base/PatcherMeshPre.hpp"
#include "pgutil/PGMaterialState.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "pgutil/PGTypes.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include "BasicTypes.hpp"
#include "ExtraData.hpp"
#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Shaders.hpp"
#include <fmt/format.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <iterator>
#include <memory>
#include <string>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

// Keys of the PG_STOCK JSON. Mod authors write these by hand, so they are part of the format and never change.
constexpr const char* keyVersion = "version";
constexpr const char* keyTextureCount = "texture_count";
constexpr const char* keyTextures = "textures";
constexpr const char* keyShader = "shader";
constexpr const char* keyAlphaProperty = "alpha_property";
constexpr const char* keyExtraData = "extra_data";

/// @brief Keeps the entries of stock whose value differs from the matching entry of current.
nlohmann::json differingEntries(const nlohmann::json& stock,
                                const nlohmann::json& current)
{
    nlohmann::json out = nlohmann::json::object();
    for (const auto& [key, stockValue] : stock.items()) {
        const auto it = current.find(key);
        if (it == current.end() || *it != stockValue)
            out[key] = stockValue;
    }

    return out;
}

nifly::BSShaderTextureSet* textureSetOf(nifly::NifFile& nif,
                                        const nifly::BSLightingShaderProperty& shader)
{
    return nif.GetHeader().GetBlock(shader.TextureSetRef());
}

std::wstring shapeLabel(const nifly::NiShape& nifShape) { return StringUtil::utf8toUTF16(nifShape.name.get()); }

} // namespace

auto PatcherMeshPreStockMarker::factory() -> PatcherMeshPre::PatcherMeshPreFactory
{
    return [](const std::filesystem::path& nifPath, nifly::NifFile* nif) -> std::unique_ptr<PatcherMeshPre> {
        return std::make_unique<PatcherMeshPreStockMarker>(nifPath, nif);
    };
}

PatcherMeshPreStockMarker::PatcherMeshPreStockMarker(std::filesystem::path nifPath,
                                                     nifly::NifFile* nif)
    : PatcherMeshPre(std::move(nifPath),
                     nif,
                     "StockMarker")
{
}

void PatcherMeshPreStockMarker::loadOptions(bool shouldMarkEveryShape)
{
    s_shouldMarkEveryShape = shouldMarkEveryShape;
}

bool PatcherMeshPreStockMarker::applyPatch(PGTypes::TextureSet& slots,
                                           nifly::NiShape& nifShape)
{
    // Only lighting shader shapes are touched by the shader patchers, so only those have a stock state to keep.
    auto* const shader = dynamic_cast<nifly::BSLightingShaderProperty*>(nif()->GetShader(&nifShape));
    if (!shader)
        return false;

    auto* const marker = findMarker(*nif(), nifShape);
    if (marker) {
        nlohmann::json recorded;
        std::string error;
        if (!parseMarker(*marker, recorded, error)) {
            Logger::warn(L"Ignoring the {} block of shape \"{}\": {}",
                         StringUtil::utf8toUTF16(extraDataName),
                         shapeLabel(nifShape),
                         StringUtil::utf8toUTF16(error));
            return false;
        }

        // The block only lists what a patch changed. Everything else is at its stock value already, so the current
        // state completes the stock state. The complete state goes back into the block until finalizeMarker() trims
        // it again, so the comparison there sees the stock value of every field.
        nlohmann::json stock = captureStock(*nif(), nifShape);
        for (const auto& [key, value] : recorded.items()) {
            // The current alpha property is null when the shape has none, then the recorded fields are all there is.
            if (value.is_object() && stock.contains(key) && stock.at(key).is_object()) {
                for (const auto& [subKey, subValue] : value.items())
                    stock[key][subKey] = subValue;
                continue;
            }

            stock[key] = value;
        }

        const bool isChanged = restoreStock(*nif(), nifShape, *shader, stock, slots);

        // A shape without an alpha property gets one from a recorded object, with the default value of every field the
        // object leaves out. The restored property is the complete stock one.
        stock[keyAlphaProperty] = PGMaterialState::alphaPropertyToJSON(*nif(), nifShape);
        marker->stringData.get() = stock.dump();

        if (isChanged)
            Logger::trace("Shape reverted to its stock state");

        return isChanged;
    }

    if (!meshUse().isBodySlideShapeData && !s_shouldMarkEveryShape)
        return false;

    // BodySlide clones the extra data of a ShapeData shape into every mesh it builds from it. The block created here
    // lets a later run revert those meshes to stock before patching them; in PGLite mode every patched shape gets
    // one, which lets PGLite revert the output's meshes at runtime. finalizeMarker() keeps only what changed.
    writeMarker(*nif(), nifShape, captureStock(*nif(), nifShape));
    Logger::trace("Added {} block", extraDataName);

    return false;
}

void PatcherMeshPreStockMarker::finalizeMarker(nifly::NifFile& nif,
                                               nifly::NiShape& nifShape)
{
    // applyPatch() leaves the block of a shape without a lighting shader alone, so it is left alone here as well.
    if (!dynamic_cast<nifly::BSLightingShaderProperty*>(nif.GetShader(&nifShape)))
        return;

    auto* const marker = findMarker(nif, nifShape);
    if (!marker)
        return;

    nlohmann::json stock;
    std::string error;
    if (!parseMarker(*marker, stock, error)) {
        // Reported by applyPatch() already. The block is left as it was found.
        return;
    }

    const auto differences = diffStock(nif, nifShape, stock);

    // An empty string marks the block for removeEmptyMarkers().
    marker->stringData.get() = isEmptyStock(differences) ? std::string() : differences.dump();
}

void PatcherMeshPreStockMarker::removeEmptyMarkers(nifly::NifFile& nif)
{
    // Block ID, the shape and the position of the block in the extra data list of the shape.
    std::vector<std::tuple<uint32_t, nifly::NiShape*, uint32_t>> emptyMarkers;
    for (auto* const nifShape : nif.GetShapes()) {
        uint32_t position = 0;
        for (const auto& extraDataRef : nifShape->extraDataRefs) {
            const auto* const block = dynamic_cast<nifly::NiStringExtraData*>(nif.GetHeader().GetBlock(extraDataRef));
            if (block && block->name == extraDataName && block->stringData.get().empty()
                && !PGNIFUtil::isUntouchableShape(nif, *nifShape)) {
                emptyMarkers.emplace_back(extraDataRef.index, nifShape, position);
            }

            position++;
        }
    }

    // Deleting a block renumbers every block behind it, so delete from the back.
    std::ranges::sort(emptyMarkers, [](const auto& a, const auto& b) { return std::get<0>(a) > std::get<0>(b); });
    for (const auto& [blockID, nifShape, position] : emptyMarkers) {
        nif.GetHeader().DeleteBlock(blockID);
        nifShape->extraDataRefs.RemoveBlockRef(position);
    }
}

nlohmann::json PatcherMeshPreStockMarker::captureStock(nifly::NifFile& nif,
                                                       nifly::NiShape& nifShape)
{
    nlohmann::json stock = nlohmann::json::object();
    stock[keyVersion] = formatVersion;

    const auto* const shader = dynamic_cast<nifly::BSLightingShaderProperty*>(nif.GetShader(&nifShape));
    if (!shader)
        return stock;

    stock[keyTextures] = PGMaterialState::textureSlotsToJSON(nif, nifShape);

    const auto* const textureSet = textureSetOf(nif, *shader);
    if (textureSet)
        stock[keyTextureCount] = static_cast<unsigned>(textureSet->textures.size());

    stock[keyShader] = PGMaterialState::shaderToJSON(*shader);
    stock[keyAlphaProperty] = PGMaterialState::alphaPropertyToJSON(nif, nifShape);
    // Only the names the stock shader has no block of: a patch never changes a block the stock shader has, so there is
    // nothing to revert for it.
    auto extraData = PGMaterialState::extraDataToJSON(nif, *shader);
    for (auto it = extraData.begin(); it != extraData.end();)
        it = it->is_null() ? std::next(it) : extraData.erase(it);

    stock[keyExtraData] = std::move(extraData);

    return stock;
}

nlohmann::json PatcherMeshPreStockMarker::diffStock(nifly::NifFile& nif,
                                                    nifly::NiShape& nifShape,
                                                    const nlohmann::json& stock)
{
    nlohmann::json differences = nlohmann::json::object();
    differences[keyVersion] = formatVersion;

    const auto* const shader = dynamic_cast<nifly::BSLightingShaderProperty*>(nif.GetShader(&nifShape));
    if (!shader)
        return differences;

    const auto texturesIt = stock.find(keyTextures);
    if (texturesIt != stock.end() && texturesIt->is_object()) {
        const auto textures = differingEntries(*texturesIt, PGMaterialState::textureSlotsToJSON(nif, nifShape));
        if (!textures.empty())
            differences[keyTextures] = textures;
    }

    const auto textureCountIt = stock.find(keyTextureCount);
    const auto* const textureSet = textureSetOf(nif, *shader);
    if (textureCountIt != stock.end() && textureCountIt->is_number_unsigned() && textureSet
        && textureCountIt->get<unsigned>() != static_cast<unsigned>(textureSet->textures.size())) {
        differences[keyTextureCount] = *textureCountIt;
    }

    const auto shaderIt = stock.find(keyShader);
    if (shaderIt != stock.end() && shaderIt->is_object()) {
        const auto fields = differingEntries(*shaderIt, PGMaterialState::shaderToJSON(*shader));
        if (!fields.empty())
            differences[keyShader] = fields;
    }

    // A name the stock shader has no block of that has blocks now. A stock from a mod's block may hold other values,
    // which have nothing to revert.
    const auto extraDataIt = stock.find(keyExtraData);
    if (extraDataIt != stock.end() && extraDataIt->is_object()) {
        auto entries = differingEntries(*extraDataIt, PGMaterialState::extraDataToJSON(nif, *shader));
        for (auto it = entries.begin(); it != entries.end();)
            it = it->is_null() ? std::next(it) : entries.erase(it);

        if (!entries.empty())
            differences[keyExtraData] = std::move(entries);
    }

    // Null stands for a shape without an alpha property.
    const auto alphaPropertyIt = stock.find(keyAlphaProperty);
    if (alphaPropertyIt != stock.end() && (alphaPropertyIt->is_null() || alphaPropertyIt->is_object())) {
        const auto current = PGMaterialState::alphaPropertyToJSON(nif, nifShape);
        if (alphaPropertyIt->is_object() && current.is_object()) {
            const auto fields = differingEntries(*alphaPropertyIt, current);
            if (!fields.empty())
                differences[keyAlphaProperty] = fields;
        } else if (*alphaPropertyIt != current) {
            // Only one of them has an alpha property, so the stock state is recorded as a whole.
            differences[keyAlphaProperty] = *alphaPropertyIt;
        }
    }

    return differences;
}

bool PatcherMeshPreStockMarker::isEmptyStock(const nlohmann::json& stock)
{
    if (!stock.is_object())
        return true;

    // Only the version may be left.
    return std::ranges::all_of(stock.items(), [](const auto& entry) { return entry.key() == keyVersion; });
}

nifly::NiStringExtraData* PatcherMeshPreStockMarker::findMarker(nifly::NifFile& nif,
                                                                nifly::NiShape& nifShape)
{
    for (const auto& extraDataRef : nifShape.extraDataRefs) {
        auto* const block = dynamic_cast<nifly::NiStringExtraData*>(nif.GetHeader().GetBlock(extraDataRef));
        if (block && block->name == extraDataName)
            return block;
    }

    return nullptr;
}

void PatcherMeshPreStockMarker::writeMarker(nifly::NifFile& nif,
                                            nifly::NiShape& nifShape,
                                            const nlohmann::json& stock)
{
    auto* const marker = findMarker(nif, nifShape);
    if (marker) {
        marker->stringData.get() = stock.dump();
        return;
    }

    auto extraData = std::make_unique<nifly::NiStringExtraData>();
    extraData->name.get() = extraDataName;
    extraData->stringData.get() = stock.dump();
    nif.AssignExtraData(&nifShape, std::move(extraData));
}

size_t PatcherMeshPreStockMarker::markPatchedShapes(nifly::NifFile& stockNif,
                                                    nifly::NifFile& patchedNif,
                                                    const std::wstring& meshLabel)
{
    // A name that appears more than once is matched in order of appearance.
    std::unordered_map<std::string, std::vector<nifly::NiShape*>> patchedShapesByName;
    for (auto* const patchedShape : patchedNif.GetShapes())
        patchedShapesByName[patchedShape->name.get()].push_back(patchedShape);

    std::unordered_set<nifly::NiShape*> matchedShapes;
    size_t numMarked = 0;
    for (auto* const stockShape : stockNif.GetShapes()) {
        nifly::NiShape* patchedShape = nullptr;
        const auto candidatesIt = patchedShapesByName.find(stockShape->name.get());
        if (candidatesIt != patchedShapesByName.end()) {
            for (auto* const candidate : candidatesIt->second) {
                if (!matchedShapes.contains(candidate)) {
                    patchedShape = candidate;
                    break;
                }
            }
        }

        if (!patchedShape) {
            Logger::warn(L"{}: shape \"{}\" only exists in the original mesh, a deleted shape cannot be restored",
                         meshLabel,
                         shapeLabel(*stockShape));
            continue;
        }

        matchedShapes.insert(patchedShape);

        // Nothing is written to a shape PG has to leave as it is.
        if (PGNIFUtil::isUntouchableShape(patchedNif, *patchedShape))
            continue;

        const auto differences = diffStock(patchedNif, *patchedShape, captureStock(stockNif, *stockShape));
        if (isEmptyStock(differences)) {
            // A stale block from an earlier run has nothing to say anymore.
            auto* const staleMarker = findMarker(patchedNif, *patchedShape);
            if (staleMarker)
                staleMarker->stringData.get().clear();

            continue;
        }

        writeMarker(patchedNif, *patchedShape, differences);
        numMarked++;
    }

    for (auto* const patchedShape : patchedNif.GetShapes()) {
        if (!matchedShapes.contains(patchedShape)) {
            Logger::warn(L"{}: shape \"{}\" only exists in the patched mesh, nothing to compare it with",
                         meshLabel,
                         shapeLabel(*patchedShape));
        }
    }

    removeEmptyMarkers(patchedNif);

    return numMarked;
}

bool PatcherMeshPreStockMarker::parseMarker(const nifly::NiStringExtraData& marker,
                                            nlohmann::json& stock,
                                            std::string& error)
{
    const auto& text = marker.stringData.get();
    if (text.empty()) {
        error = "the block is empty";
        return false;
    }

    try {
        stock = nlohmann::json::parse(text);
    } catch (const nlohmann::json::parse_error& e) {
        error = e.what();
        return false;
    }

    if (!stock.is_object()) {
        error = "the block is not a JSON object";
        return false;
    }

    // A block without a version is taken as the current version, which keeps hand written blocks short.
    const auto versionIt = stock.find(keyVersion);
    if (versionIt != stock.end()) {
        if (!versionIt->is_number_unsigned()) {
            error = "the version is not a number";
            return false;
        }

        // Compared before any narrowing, so an oversized number cannot wrap around into a supported version.
        if (versionIt->get<uint64_t>() > formatVersion) {
            error = fmt::format("version {} is newer than this version of PGPatcher supports",
                                versionIt->get<uint64_t>());
            return false;
        }
    }

    return true;
}

bool PatcherMeshPreStockMarker::restoreStock(nifly::NifFile& nif,
                                             nifly::NiShape& nifShape,
                                             nifly::BSLightingShaderProperty& shader,
                                             const nlohmann::json& stock,
                                             PGTypes::TextureSet& slots)
{
    bool isChanged = false;

    // Texture set. It is only restored while the slots the patchers see mirror it, which they do not when the plugin
    // use has an alternate texture for this shape: that one is patched in its own right. A texture set other shapes
    // share is copied for this shape before its textures change, so they keep their textures (see PGNIFUtil); the
    // slot count changes for every sharer but an ignored shape.
    const auto* const textureSet = textureSetOf(nif, shader);
    if (textureSet && slots == PGNIFUtil::textureSlots(&nif, &nifShape)) {
        // The count comes from mod authored JSON, so it is bounded before it drives an allocation.
        const auto textureCountIt = stock.find(keyTextureCount);
        if (textureCountIt != stock.end() && textureCountIt->is_number_unsigned()
            && textureCountIt->get<uint64_t>() <= numTextureSlots) {
            isChanged |= PGNIFUtil::setTextureSlotCount(nif, nifShape, textureCountIt->get<unsigned>());
        }

        const auto texturesIt = stock.find(keyTextures);
        if (texturesIt != stock.end() && texturesIt->is_object()) {
            for (const auto& [slotKey, texture] : texturesIt->items()) {
                if (!texture.is_string())
                    continue;

                char* end = nullptr;
                const auto slot = std::strtoul(slotKey.c_str(), &end, 10);
                if (!end || *end || slot >= numTextureSlots)
                    continue;

                // The stock path is written back as it was stored, and the patchers see it resolved, like every slot
                // read from a NIF.
                const auto& stockPath = texture.get_ref<const std::string&>();
                const auto stockTexture = StringUtil::toLowerASCIIFast(StringUtil::utf8toUTF16(stockPath));
                isChanged |= PGNIFUtil::setTextureSlot(
                    &nif, &nifShape, static_cast<PGEnums::TextureSlots>(slot), stockTexture);
                slots.at(slot) = StringUtil::utf8toUTF16(PGNIFUtil::resolvedTexturePath(stockPath));
            }
        }
    }

    // Shader.
    const auto shaderIt = stock.find(keyShader);
    if (shaderIt != stock.end() && shaderIt->is_object())
        isChanged |= PGMaterialState::shaderFromJSON(shader, *shaderIt);

    // Extra data a patcher added. Patchers only add a managed block to a shader that has none, so restoring removes
    // the blocks of a name the stock shader did not have and leaves every other block alone. An animated shader other
    // shapes still share keeps its blocks, as patchers leave it alone too, so the difference stays recorded.
    const auto extraDataIt = stock.find(keyExtraData);
    if (extraDataIt != stock.end() && shader.extraDataRefs.GetSize() && !PGNIFUtil::isShaderShared(nif, nifShape))
        isChanged |= PGMaterialState::extraDataFromJSON(nif, shader, *extraDataIt);

    // Alpha property. An alpha property other shapes share is copied for this shape as well, unless it has a
    // controller (see PGNIFUtil).
    const auto alphaPropertyIt = stock.find(keyAlphaProperty);
    if (alphaPropertyIt != stock.end())
        isChanged |= PGMaterialState::alphaPropertyFromJSON(nif, nifShape, *alphaPropertyIt);

    // A patch may have removed the vertex colors of the geometry, which the stock flags cannot bring back. Keep the
    // flag in line with the geometry so the engine does not read colors that are not there.
    if (shader.HasVertexColors() && !nifShape.HasVertexColors()) {
        shader.SetVertexColors(false);
        isChanged = true;
    }

    return isChanged;
}
