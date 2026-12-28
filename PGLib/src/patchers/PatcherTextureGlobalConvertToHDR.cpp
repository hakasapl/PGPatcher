#include "patchers/PatcherTextureGlobalConvertToHDR.hpp"

#include "PGGlobals.hpp"
#include "PGTextures.hpp"
#include "patchers/base/PatcherTextureGlobal.hpp"

#include "util/DirectXTexInclude.hpp"

#include <cstddef>
#include <filesystem>
#include <memory>
#include <span>
#include <string>
#include <unordered_map>
#include <utility>

namespace {

PGTextures::TextureKernel luminanceKernel(float luminanceMult)
{
    return { .scale = 1,
             .run = [luminanceMult](std::span<const DirectX::XMFLOAT4A* const> inRows,
                                    std::span<DirectX::XMFLOAT4A> outRow) {
                 for (std::size_t x = 0; x < outRow.size(); ++x) {
                     const auto& pixel = inRows[0][x];
                     outRow[x] = { pixel.x * luminanceMult, pixel.y * luminanceMult, pixel.z * luminanceMult, pixel.w };
                 }
             } };
}

} // namespace

auto PatcherTextureGlobalConvertToHDR::factory() -> PatcherTextureGlobal::PatcherGlobalFactory
{
    return [](const std::filesystem::path& ddsPath, DirectX::ScratchImage* dds) {
        return std::make_unique<PatcherTextureGlobalConvertToHDR>(ddsPath, dds);
    };
}

void PatcherTextureGlobalConvertToHDR::loadOptions(const std::unordered_map<std::string,
                                                                            std::string>& optionsStr)
{
    for (const auto& [option, value] : optionsStr) {
        if (option == "luminance_mult")
            s_luminanceMult = std::stof(value);

        if (option == "output_format")
            s_outputFormat = PGTextures::dxgiFormatFromString(value);
    }
}

PatcherTextureGlobalConvertToHDR::PatcherTextureGlobalConvertToHDR(std::filesystem::path ddsPath,
                                                                   DirectX::ScratchImage* dds)
    : PatcherTextureGlobal(std::move(ddsPath),
                           dds,
                           "ConvertToHDR")
{
}

void PatcherTextureGlobalConvertToHDR::applyPatch(bool& ddsModified)
{
    DirectX::ScratchImage newDDS;
    if (!PGTextures::transformTexture(*dds(), newDDS, luminanceKernel(s_luminanceMult), s_outputFormat))
        return;

    *dds() = std::move(newDDS);
    ddsModified = true;
}
