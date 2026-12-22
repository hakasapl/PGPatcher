#pragma once

#include "patchers/base/PatcherMeshPost.hpp"
#include "pgutil/PGTypes.hpp"

#include "Geometry.hpp"
#include "NifFile.hpp"
#include "Shaders.hpp"

#include <filesystem>
#include <string>

/**
 * @class PatcherMeshPostHairFlowMap
 * @brief Post patcher that assigns a hair flow map (a "_flow" texture matching the normal map) to hair shapes, and
 * applies the hair sidecar of the normal map
 *
 * The sidecar is a JSON file next to the normal map, named like it with a .json extension (schema/hair.schema.json).
 * "normal_flow": true adds the Community Shaders CSHairNormalFlow marker to the shader, for a normal map that holds
 * the flow map in its blue and alpha channels, and skips the flow map. "flow_map" names the flow map in place of the
 * "_flow" match.
 */
class PatcherMeshPostHairFlowMap : public PatcherMeshPost {
public:
    /**
     * @brief Get the Factory object
     *
     * @return PatcherMeshPost::PatcherMeshPostFactory
     */
    static PatcherMeshPost::PatcherMeshPostFactory factory();

    /**
     * @brief Construct a new Hair Flow Map patcher
     *
     * @param nifPath NIF path to be patched
     * @param nif NIF object to be patched
     */
    PatcherMeshPostHairFlowMap(std::filesystem::path nifPath,
                               nifly::NifFile* nif);

    /**
     * @brief Apply the hair sidecar of the normal map, or put the flow map matching the normal map into the backlight
     * slot and set the back lighting flag
     *
     * Applies to hair tint shapes whose normal map exists and whose shader Community Shaders does not read as marked
     * with CSHairNormalFlow. The sidecar applies whether or not the shape has back lighting; adding the marker also
     * clears a flow map from the backlight slot. The "_flow" match applies to shapes without back lighting whose
     * normal map has a flow map in the load order, when no sidecar asks for something else or the sidecar cannot be
     * applied.
     *
     * @param[in,out] slots Texture slots of the shape
     * @param nifShape Shape to patch
     * @return true Shape was patched
     * @return false Shape was not patched
     */
    bool applyPatch(PGTypes::TextureSet& slots,
                    nifly::NiShape& nifShape) override;

private:
    /**
     * @brief Add the CSHairNormalFlow marker to the shader, unless it has a block of that name already
     *
     * @param nifShape Shape to patch
     * @param shader Lighting shader of the shape
     * @return true The marker was added
     * @return false The shader has a block of that name that is no marker, or it is shared and was left alone
     */
    bool applyNormalFlow(nifly::NiShape& nifShape,
                         nifly::BSLightingShaderProperty& shader);

    /**
     * @brief Put the flow map a sidecar names into the backlight slot and set the back lighting flag
     *
     * @param[in,out] slots Texture slots of the shape
     * @param nifShape Shape to patch
     * @param shader Lighting shader of the shape
     * @param flowMap Flow map path, resolved and in the load order
     * @return true The flow map was set
     * @return false The shader is shared, so the "_flow" match applies instead
     */
    bool applyFlowMap(PGTypes::TextureSet& slots,
                      nifly::NiShape& nifShape,
                      nifly::BSLightingShaderProperty& shader,
                      const std::wstring& flowMap);
};
