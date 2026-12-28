#include "patchers/PatcherMeshPostHairFlowMap.hpp"

#include "PGGlobals.hpp"
#include "PGRunObserver.hpp"
#include "common/BethesdaDirectory.hpp"
#include "patchers/base/PatcherMeshPost.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGMaterialState.hpp"
#include "pgutil/PGNIFUtil.hpp"
#include "pgutil/PGTypes.hpp"
#include "util/Logger.hpp"
#include "util/StringUtil.hpp"

#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Shaders.hpp"
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstddef>
#include <exception>
#include <filesystem>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace {

// Keys of a hair sidecar. Mod authors write these by hand, so they are part of the format and never change.
constexpr const char* keyNormalFlow = "normal_flow";
constexpr const char* keyFlowMap = "flow_map";
constexpr const char* keyStrandMap = "strand_map";
constexpr const char* keyRoughnessScale = "roughness_scale";

/// @brief What the sidecar of a hair normal map asks for
struct HairSidecar {
    /// @brief The normal map holds the flow map in its blue and alpha channels
    bool isNormalFlow = false;
    /// @brief Flow map for the back light slot, resolved as the engine loads slot paths; empty when none is given or
    /// it is not in the load order
    std::wstring flowMap;
};

/// @brief Reads the sidecar of a normal map: the same path with a .json extension
///
/// A sidecar that cannot be read or is not a JSON object is ignored with a warning. A key with the wrong type is
/// ignored with a warning and the other keys still apply. A read that may succeed later is reported like an
/// unreadable texture, so the PGLite runtime patches the mesh again at a later open.
///
/// @param normalMap normal map path as the slot holds it
/// @return the sidecar, or nothing when the normal map has no usable one
std::optional<HairSidecar> readSidecar(const std::wstring& normalMap)
{
    auto* const pgd = PGGlobals::pgd();
    const auto sidecarPath = std::filesystem::path(normalMap).replace_extension(L".json");
    if (!pgd->isFile(sidecarPath))
        return std::nullopt;

    std::vector<std::byte> bytes;
    try {
        bytes = pgd->file(sidecarPath);
    } catch (const BethesdaDirectory::ReadFailure&) {
        Logger::warn(L"Ignoring hair sidecar {} for now: it could not be read", sidecarPath.wstring());
        PGRunObserver::current().recordTextureReadFailure(sidecarPath);
        return std::nullopt;
    } catch (const std::exception& e) {
        Logger::warn(L"Ignoring hair sidecar {}: it could not be read: {}",
                     sidecarPath.wstring(),
                     StringUtil::utf8toUTF16(e.what()));
        return std::nullopt;
    }

    const std::string_view text(
        reinterpret_cast<const char*>(bytes.data()), // NOLINT(cppcoreguidelines-pro-type-reinterpret-cast)
        bytes.size());
    const auto json = nlohmann::json::parse(text, nullptr, false);
    if (json.is_discarded() || !json.is_object()) {
        Logger::warn(L"Ignoring hair sidecar {}: it is not a JSON object", sidecarPath.wstring());
        return std::nullopt;
    }

    HairSidecar sidecar;
    for (const auto& [key, value] : json.items()) {
        const auto wideKey = StringUtil::utf8toUTF16(key);
        if (key == keyNormalFlow) {
            if (value.is_boolean())
                sidecar.isNormalFlow = value.get<bool>();
            else
                Logger::warn(
                    L"Ignoring \"{}\" in hair sidecar {}: it is not true or false", wideKey, sidecarPath.wstring());
        } else if (key == keyFlowMap) {
            if (!value.is_string() || !StringUtil::containsOnlyAscii(value.get_ref<const std::string&>())) {
                Logger::warn(
                    L"Ignoring \"{}\" in hair sidecar {}: it is not an ASCII path", wideKey, sidecarPath.wstring());
                continue;
            }

            // The engine reads forward slashes as backslashes, but only after it looks for the textures folder.
            auto path = value.get<std::string>();
            std::ranges::replace(path, '/', '\\');
            auto flowMap = StringUtil::utf8toUTF16(PGNIFUtil::resolvedTexturePath(std::move(path)));
            if (!pgd->isFile(flowMap)) {
                Logger::warn(L"Ignoring \"{}\" in hair sidecar {}: {} is not in the load order",
                             wideKey,
                             sidecarPath.wstring(),
                             flowMap);
                continue;
            }

            sidecar.flowMap = std::move(flowMap);
        } else if (key == keyStrandMap || key == keyRoughnessScale) {
            const bool isValid = key == keyStrandMap ? value.is_string() : value.is_number();
            if (!isValid)
                Logger::warn(L"Ignoring \"{}\" in hair sidecar {}: wrong type", wideKey, sidecarPath.wstring());
            else
                Logger::debug(L"\"{}\" in hair sidecar {} is not applied yet", wideKey, sidecarPath.wstring());
        } else {
            Logger::debug(L"Unknown key \"{}\" in hair sidecar {}", wideKey, sidecarPath.wstring());
        }
    }

    return sidecar;
}

/// @brief Whether Community Shaders reads the shader as marked: it takes the first block of the marker's name, and
/// only a nonzero NiIntegerExtraData counts
bool isNormalFlowMarked(const nlohmann::json& blocks)
{
    return blocks.is_array() && !blocks.empty() && blocks.at(0).at("type") == "NiIntegerExtraData"
        && blocks.at(0).at("value") != 0;
}

} // namespace

auto PatcherMeshPostHairFlowMap::factory() -> PatcherMeshPost::PatcherMeshPostFactory
{
    return [](const std::filesystem::path& nifPath, nifly::NifFile* nif) -> std::unique_ptr<PatcherMeshPost> {
        return std::make_unique<PatcherMeshPostHairFlowMap>(nifPath, nif);
    };
}

PatcherMeshPostHairFlowMap::PatcherMeshPostHairFlowMap(std::filesystem::path nifPath,
                                                       nifly::NifFile* nif)
    : PatcherMeshPost(std::move(nifPath),
                      nif,
                      "HairFlowMap")
{
}

bool PatcherMeshPostHairFlowMap::applyPatch(PGTypes::TextureSet& slots,
                                            nifly::NiShape& nifShape)
{
    auto* pgd = PGGlobals::pgd();

    auto* nifShader = nif()->GetShader(&nifShape);
    auto* const nifShaderBSLSP = dynamic_cast<nifly::BSLightingShaderProperty*>(nifShader);
    if (!nifShaderBSLSP) {
        // Not a BSLightingShaderProperty.
        return false;
    }

    if (nifShaderBSLSP->GetShaderType() != nifly::BSLightingShaderPropertyShaderType::BSLSP_HAIRTINT) {
        // Not a Hair specular shader.
        return false;
    }

    const auto& normalMap = slots.at(static_cast<int>(PGEnums::TextureSlots::Normal));
    if (normalMap.empty() || !pgd->isFile(normalMap)) {
        // No normal map, nothing to do.
        return false;
    }

    // The normal map of marked hair holds the flow, and Community Shaders reads slot 7 of marked hair as back light
    // colour, so marked hair gets no flow map.
    if (isNormalFlowMarked(
            PGMaterialState::extraDataToJSON(*nif(), *nifShaderBSLSP).at(PGMaterialState::extraDataCSHairNormalFlow)))
        return false;

    // A sidecar applies whether or not the shape has back lighting already. What it cannot apply falls back to the
    // "_flow" match.
    if (const auto sidecar = readSidecar(normalMap)) {
        if (sidecar->isNormalFlow && applyNormalFlow(nifShape, *nifShaderBSLSP)) {
            auto& backlight = slots[static_cast<int>(PGEnums::TextureSlots::Backlight)];
            if (!backlight.empty() && pgd->textureType(backlight) == PGEnums::TextureType::HairFlowMap) {
                backlight.clear();
                PGNIFUtil::clearShaderFlag(nifShaderBSLSP, nifly::SLSF2_BACK_LIGHTING);
            }

            return true;
        }

        if (!sidecar->flowMap.empty() && applyFlowMap(slots, nifShape, *nifShaderBSLSP, sidecar->flowMap))
            return true;
    }

    if (PGNIFUtil::hasShaderFlag(nifShaderBSLSP, nifly::SLSF2_BACK_LIGHTING)) {
        // Already has back lighting flag, don't touch it.
        return false;
    }

    // A reference, not a static copy: the map belongs to the current directory and changes between runs.
    const auto& flowMapBase = pgd->textureMapConst(PGEnums::TextureSlots::Backlight);

    const auto normalMapBase = PGNIFUtil::texBase(normalMap, PGEnums::TextureSlots::Normal);
    const auto foundMatches = PGNIFUtil::texMatch(normalMapBase, PGEnums::TextureType::HairFlowMap, flowMapBase);
    if (foundMatches.empty()) {
        // No flow map found, nothing to do.
        return false;
    }

    // Use first match, there shouldn't be more than 1 for this case anyway.
    const auto& foundMatch = foundMatches[0];
    // Set the flow map texture slot.
    slots[static_cast<int>(PGEnums::TextureSlots::Backlight)] = foundMatch.path.wstring();

    // Set the back lighting flag.
    PGNIFUtil::setShaderFlag(nifShaderBSLSP, nifly::SLSF2_BACK_LIGHTING);

    return true;
}

bool PatcherMeshPostHairFlowMap::applyNormalFlow(nifly::NiShape& nifShape,
                                                 nifly::BSLightingShaderProperty& shader)
{
    const auto shapeName = StringUtil::utf8toUTF16(nifShape.name.get());
    const auto state = PGMaterialState::extraDataToJSON(*nif(), shader);
    if (!state.at(PGMaterialState::extraDataCSHairNormalFlow).is_null()) {
        // A block of that name belongs to the mesh author and is left as it is. A marked shader never gets here.
        Logger::warn(
            L"Shape \"{}\" of {} has a {} block that Community Shaders does not read as a marker, left as it is",
            shapeName,
            nifPath().wstring(),
            StringUtil::utf8toUTF16(PGMaterialState::extraDataCSHairNormalFlow));
        return false;
    }

    if (PGNIFUtil::isShaderShared(*nif(), nifShape)) {
        // An animated shader stays shared, and a block on it would mark every shape that uses it.
        Logger::warn(L"Shape \"{}\" of {} shares an animated shader, so its hair sidecar is not applied",
                     shapeName,
                     nifPath().wstring());
        return false;
    }

    PGNIFUtil::addShaderIntegerExtraData(*nif(), shader, PGMaterialState::extraDataCSHairNormalFlow, 1);
    return true;
}

bool PatcherMeshPostHairFlowMap::applyFlowMap(PGTypes::TextureSet& slots,
                                              nifly::NiShape& nifShape,
                                              nifly::BSLightingShaderProperty& shader,
                                              const std::wstring& flowMap)
{
    const auto shapeName = StringUtil::utf8toUTF16(nifShape.name.get());
    if (PGNIFUtil::isShaderShared(*nif(), nifShape)) {
        Logger::warn(L"Shape \"{}\" of {} shares an animated shader, so its hair sidecar is not applied",
                     shapeName,
                     nifPath().wstring());
        return false;
    }

    slots[static_cast<int>(PGEnums::TextureSlots::Backlight)] = flowMap;
    PGNIFUtil::setShaderFlag(&shader, nifly::SLSF2_BACK_LIGHTING);
    return true;
}
