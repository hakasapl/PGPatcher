#include "patchers/PatcherTextureHookFixSSS.hpp"

#include "PGGlobals.hpp"
#include "PGRunObserver.hpp"
#include "PGTextures.hpp"
#include "patchers/base/PatcherTextureHook.hpp"
#include "pgutil/PGEnums.hpp"
#include "pgutil/PGNIFUtil.hpp"

#include "util/DirectXTexInclude.hpp"

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <stdexcept>
#include <utility>
#include <vector>

namespace {

constexpr float minAlbedo = 0.001F;

// Averages each scale by scale block and de-lights it; length(color) keeps darker colors from saturating
PGTextures::TextureKernel sssFixKernel(std::size_t scale,
                                       float albedoSatPower,
                                       float albedoNorm)
{
    return { .scale = scale,
             .run = [scale, albedoSatPower, albedoNorm](std::span<const DirectX::XMFLOAT4A* const> inRows,
                                                        std::span<DirectX::XMFLOAT4A> outRow) {
                 using namespace DirectX;
                 const float blockAverage = 1.0F / static_cast<float>(scale * scale);
                 for (std::size_t x = 0; x < outRow.size(); ++x) {
                     XMVECTOR sum = XMVectorZero();
                     for (std::size_t y = 0; y < scale; ++y)
                         for (std::size_t k = 0; k < scale; ++k)
                             sum = XMVectorAdd(sum, XMLoadFloat4A(&inRows[y][(x * scale) + k]));
                     const XMVECTOR average = XMVectorScale(sum, blockAverage);
                     const float exponent = albedoSatPower * XMVectorGetX(XMVector3Length(average));

                     XMVECTOR albedo
                         = XMVectorPow(XMVectorMax(average, XMVectorReplicate(minAlbedo)), XMVectorReplicate(exponent));
                     albedo = XMVectorSaturate(XMVectorLerp(albedo, XMVector3Normalize(albedo), albedoNorm));
                     XMStoreFloat4A(&outRow[x], XMVectorSelect(average, albedo, g_XMSelect1110));
                 }
             } };
}

} // namespace

void PatcherTextureHookFixSSS::reset()
{
    const std::unique_lock lock(s_texToProcessMutex);
    s_texToProcess.clear();
}

void PatcherTextureHookFixSSS::addToProcessList(const std::filesystem::path& texPath)
{
    auto* pgd = PGGlobals::pgd();

    // Record registration for incremental runs (no-op unless a mesh is being recorded on this thread).
    auto& observer = PGRunObserver::current();
    observer.recordHookRegistration(PGRunObserver::HookKind::FixSSS, texPath);

    // Reuse the output of a previous run if the source texture did not change.
    if (observer.tryReuseHookOutput(PGRunObserver::HookKind::FixSSS, texPath))
        return;

    const std::unique_lock lock(s_texToProcessMutex);
    if (s_texToProcess.insert(texPath).second) {
        // Only add if not present before.
        pgd->addGeneratedFile(outputFilename(texPath));
    }
}

void PatcherTextureHookFixSSS::replayGenerated(const std::filesystem::path& texPath)
{
    PGGlobals::pgd()->setTextureType(outputFilename(texPath), PGEnums::TextureType::SubsurfaceColor);
}

bool PatcherTextureHookFixSSS::isInProcessList(const std::filesystem::path& texPath)
{
    const std::shared_lock lock(s_texToProcessMutex);
    return s_texToProcess.contains(texPath);
}

std::vector<std::filesystem::path> PatcherTextureHookFixSSS::processList()
{
    const std::shared_lock lock(s_texToProcessMutex);
    return { s_texToProcess.begin(), s_texToProcess.end() };
}

std::uint32_t PatcherTextureHookFixSSS::generatorSignature()
{
    static constexpr std::array<std::uint32_t, 7> values {
        kernelRevision,
        static_cast<std::uint32_t>(kernelOutputFormat),
        static_cast<std::uint32_t>(outputFormat),
        static_cast<std::uint32_t>(compressFlags),
        static_cast<std::uint32_t>(scaleFactor),
        std::bit_cast<std::uint32_t>(albedoSatPower),
        std::bit_cast<std::uint32_t>(albedoNorm),
    };
    return signatureOf(values);
}

std::filesystem::path PatcherTextureHookFixSSS::outputFilename(const std::filesystem::path& texPath)
{
    const auto texBase = PGNIFUtil::texBase(texPath, PGEnums::TextureSlots::Diffuse);
    return texBase + L"_s.dds";
}

PatcherTextureHookFixSSS::PatcherTextureHookFixSSS(std::filesystem::path ddsPath,
                                                   DirectX::ScratchImage* dds)
    : PatcherTextureHook(std::move(ddsPath),
                         dds,
                         hookName)
{
}

bool PatcherTextureHookFixSSS::generate(DirectX::ScratchImage& compressed)
{
    if (!dds())
        throw std::runtime_error("DDS not initialized");

    DirectX::ScratchImage newDDS;
    if (!PGTextures::transformTexture(
            *dds(), newDDS, sssFixKernel(scaleFactor, albedoSatPower, albedoNorm), kernelOutputFormat)) {
        return false;
    }

    if (newDDS.GetImageCount() < 1)
        return false;

    const HRESULT hr = DirectX::Compress(
        newDDS.GetImages(), newDDS.GetImageCount(), newDDS.GetMetadata(), outputFormat, compressFlags, 1, compressed);

    return SUCCEEDED(hr);
}

bool PatcherTextureHookFixSSS::applyPatch()
{
    auto* pgd = PGGlobals::pgd();

    const auto newPath = outputFilename(ddsPath());

    // The shader and the compression run unlocked, so textures are generated in parallel; one file is written and
    // registered at a time.
    DirectX::ScratchImage compressedImage;
    if (!generate(compressedImage))
        return false;

    const std::scoped_lock lock(s_generatedFileTrackerMutex);

    const auto outPath = pgd->generatedFilePath(newPath);
    std::filesystem::create_directories(outPath.parent_path());

    const HRESULT hr = DirectX::SaveToDDSFile(compressedImage.GetImages(),
                                              compressedImage.GetImageCount(),
                                              compressedImage.GetMetadata(),
                                              DirectX::DDS_FLAGS_NONE,
                                              outPath.wstring().c_str());

    if (FAILED(hr))
        return false;

    // The generated map is deliberately not added to the texture maps: those hold the mapped textures that the shader
    // patchers match directly and that the update cache digests, while a generated map is only reached through this
    // hook. Its type is recorded for the texture type lookups.
    pgd->setTextureType(newPath, PGEnums::TextureType::SubsurfaceColor);

    // Record generated output for incremental runs.
    PGRunObserver::current().recordHookOutput(PGRunObserver::HookKind::FixSSS, ddsPath(), newPath);

    return true;
}
