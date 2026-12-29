#include "PGTextures.hpp"

#include "PGDirectory.hpp"
#include "PGGlobals.hpp"
#include "PGRunObserver.hpp"
#include "util/Logger.hpp"

#include <DirectXTex.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <comdef.h>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <functional>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>
#include <windows.h>

// DirectXTex images are raw rows of pixels.
// NOLINTBEGIN(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic)

namespace {

constexpr DXGI_FORMAT linearFormat = DXGI_FORMAT_R32G32B32A32_FLOAT;

// A multiple of the BC block height and of every kernel scale
constexpr std::size_t stripRows = 32;
constexpr std::size_t bcBlockRows = 4;

// WIC would ignore the sRGB rules and is only there on Windows
constexpr auto convertFilter = DirectX::TEX_FILTER_DEFAULT | DirectX::TEX_FILTER_FORCE_NON_WIC;
constexpr auto mipFilter = DirectX::TEX_FILTER_LINEAR | DirectX::TEX_FILTER_FORCE_NON_WIC;

constexpr float maxChannelValue = 255.0F;
constexpr float minValueChannel = 4.0F;
constexpr float opaqueAlpha = 254.0F;

bool isPowerOfTwo(std::size_t x) { return (x != 0U) && ((x & (x - 1)) == 0U); }

const DirectX::Image* topMip(const DirectX::ScratchImage& texture)
{
    const auto& meta = texture.GetMetadata();
    if (texture.GetImageCount() < 1 || meta.dimension != DirectX::TEX_DIMENSION_TEXTURE2D || meta.arraySize != 1
        || meta.depth != 1 || !isPowerOfTwo(meta.width) || !isPowerOfTwo(meta.height)) {
        return nullptr;
    }

    return texture.GetImage(0, 0, 0);
}

DirectX::XMFLOAT4A* linearRow(const DirectX::Image& image,
                              std::size_t row)
{
    return reinterpret_cast<DirectX::XMFLOAT4A*>(image.pixels + (row * image.rowPitch));
}

bool isRedOnly(DXGI_FORMAT format)
{
    switch (format) {
    case DXGI_FORMAT_R32_TYPELESS:
    case DXGI_FORMAT_R32_FLOAT:
    case DXGI_FORMAT_R32_UINT:
    case DXGI_FORMAT_R32_SINT:
    case DXGI_FORMAT_R16_TYPELESS:
    case DXGI_FORMAT_R16_FLOAT:
    case DXGI_FORMAT_R16_UNORM:
    case DXGI_FORMAT_R16_UINT:
    case DXGI_FORMAT_R16_SNORM:
    case DXGI_FORMAT_R16_SINT:
    case DXGI_FORMAT_R8_TYPELESS:
    case DXGI_FORMAT_R8_UNORM:
    case DXGI_FORMAT_R8_UINT:
    case DXGI_FORMAT_R8_SNORM:
    case DXGI_FORMAT_R8_SINT:
    case DXGI_FORMAT_R1_UNORM:
    case DXGI_FORMAT_BC4_TYPELESS:
    case DXGI_FORMAT_BC4_UNORM:
    case DXGI_FORMAT_BC4_SNORM:
        return true;
    default:
        return false;
    }
}

// DirectXTex copies a red-only format's red into green and blue; Direct3D reads them as 0
void clearGreenAndBlue(const DirectX::Image& linear)
{
    for (std::size_t row = 0; row < linear.height; ++row) {
        for (auto& pixel : std::span(linearRow(linear, row), linear.width)) {
            pixel.y = 0;
            pixel.z = 0;
        }
    }
}

/// Calls rowsFn for consecutive strips of an image, each as linear RGBA rows, until it returns false.
bool forEachLinearStrip(const DirectX::Image& image,
                        const std::function<bool(std::size_t firstRow,
                                                 const DirectX::Image& strip)>& rowsFn)
{
    const bool isCompressed = DirectX::IsCompressed(image.format);
    const std::size_t rowsPerPitch = isCompressed ? bcBlockRows : 1;

    for (std::size_t y = 0; y < image.height; y += stripRows) {
        DirectX::Image strip = image;
        strip.height = std::min(stripRows, image.height - y);
        strip.pixels = image.pixels + ((y / rowsPerPitch) * image.rowPitch);
        strip.slicePitch = ((strip.height + rowsPerPitch - 1) / rowsPerPitch) * image.rowPitch;

        if (image.format == linearFormat) {
            if (!rowsFn(y, strip))
                return true;
            continue;
        }

        DirectX::ScratchImage linear;
        const HRESULT hr = isCompressed
            ? DirectX::Decompress(strip, linearFormat, linear)
            : DirectX::Convert(strip, linearFormat, convertFilter, DirectX::TEX_THRESHOLD_DEFAULT, linear);
        if (FAILED(hr))
            return false;

        if (isRedOnly(image.format))
            clearGreenAndBlue(*linear.GetImage(0, 0, 0));
        if (!rowsFn(y, *linear.GetImage(0, 0, 0)))
            return true;
    }

    return true;
}

/// Counts the pixels of BC7 blocks whose mode has no alpha, which decode as opaque. 0 for any other format.
std::size_t countAlphalessPixels(const DirectX::Image& image)
{
    constexpr std::size_t blockBytes = 16;
    constexpr std::size_t blockPixels = 16;
    constexpr std::uint8_t alphalessModes = 0x0F;

    const bool isBC7 = image.format == DXGI_FORMAT_BC7_UNORM || image.format == DXGI_FORMAT_BC7_UNORM_SRGB
        || image.format == DXGI_FORMAT_BC7_TYPELESS;
    if (!isBC7 || image.width < bcBlockRows || image.height < bcBlockRows)
        return 0;

    // The lowest set bit of a block is its mode; 0 to 3 have no alpha
    std::size_t count = 0;
    for (std::size_t offset = 0; offset < image.slicePitch; offset += blockBytes)
        count += (image.pixels[offset] & alphalessModes) ? blockPixels : 0;
    return count;
}

/// Writes the first rowCount linear rows of source into dest from destRow on, in dest's format.
bool storeRows(const DirectX::Image& source,
               std::size_t rowCount,
               const DirectX::Image& dest,
               std::size_t destRow)
{
    DirectX::Image rows = source;
    rows.height = rowCount;
    rows.slicePitch = rows.rowPitch * rowCount;

    DirectX::ScratchImage converted;
    const DirectX::Image* stored = &rows;
    if (dest.format != linearFormat) {
        const HRESULT hr
            = DirectX::Convert(rows, dest.format, convertFilter, DirectX::TEX_THRESHOLD_DEFAULT, converted);
        if (FAILED(hr))
            return false;
        stored = converted.GetImage(0, 0, 0);
    }

    for (std::size_t row = 0; row < rowCount; ++row) {
        std::memcpy(dest.pixels + ((destRow + row) * dest.rowPitch),
                    stored->pixels + (row * stored->rowPitch),
                    std::min(dest.rowPitch, stored->rowPitch));
    }

    return true;
}

} // namespace

bool PGTextures::checkIfCM(const std::filesystem::path& ddsPath,
                           bool& result,
                           bool& hasEnvMask,
                           bool& hasGlosiness,
                           bool& hasMetalness)
{
    // Get metadata (should only pull headers, which is much faster).
    DirectX::TexMetadata ddsImageMeta { };
    if (!getDDSMetadata(ddsPath, ddsImageMeta)) {
        result = false;
        return false;
    }

    // If Alpha is opaque move on.
    if (ddsImageMeta.GetAlphaMode() == DirectX::TEX_ALPHA_MODE_OPAQUE) {
        result = false;
        return true;
    }

    // bool bcCompressed = false;
    // only check DDS with alpha channels.
    switch (ddsImageMeta.format) {
    case DXGI_FORMAT_BC2_UNORM:
    case DXGI_FORMAT_BC2_UNORM_SRGB:
    case DXGI_FORMAT_BC2_TYPELESS:
    case DXGI_FORMAT_BC3_UNORM:
    case DXGI_FORMAT_BC3_UNORM_SRGB:
    case DXGI_FORMAT_BC3_TYPELESS:
    case DXGI_FORMAT_BC7_UNORM:
    case DXGI_FORMAT_BC7_UNORM_SRGB:
    case DXGI_FORMAT_BC7_TYPELESS:
        // bcCompressed = true;
        [[fallthrough]];
    case DXGI_FORMAT_R32G32B32A32_TYPELESS:
    case DXGI_FORMAT_R32G32B32A32_FLOAT:
    case DXGI_FORMAT_R32G32B32A32_UINT:
    case DXGI_FORMAT_R32G32B32A32_SINT:
    case DXGI_FORMAT_R16G16B16A16_TYPELESS:
    case DXGI_FORMAT_R16G16B16A16_FLOAT:
    case DXGI_FORMAT_R16G16B16A16_UNORM:
    case DXGI_FORMAT_R16G16B16A16_UINT:
    case DXGI_FORMAT_R16G16B16A16_SNORM:
    case DXGI_FORMAT_R16G16B16A16_SINT:
    case DXGI_FORMAT_R10G10B10A2_TYPELESS:
    case DXGI_FORMAT_R10G10B10A2_UNORM:
    case DXGI_FORMAT_R10G10B10A2_UINT:
    case DXGI_FORMAT_R8G8B8A8_TYPELESS:
    case DXGI_FORMAT_R8G8B8A8_UNORM:
    case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
    case DXGI_FORMAT_R8G8B8A8_UINT:
    case DXGI_FORMAT_R8G8B8A8_SNORM:
    case DXGI_FORMAT_R8G8B8A8_SINT:
    case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
    case DXGI_FORMAT_B8G8R8A8_UNORM:
    case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        break;
    default:
        result = false;
        return true;
    }

    // Read image.
    DirectX::ScratchImage image;
    if (!getDDS(ddsPath, image)) {
        result = false;
        return false;
    }

    bool isMostlyOpaque = false;
    std::array<bool, 3> hasValue { };
    if (!scanMask(image, isMostlyOpaque, hasValue)) {
        result = false;
        return false;
    }

    if (isMostlyOpaque) {
        result = false;
        return true;
    }

    if (hasValue[0])
        hasEnvMask = true;

    if (hasValue[1])
        hasGlosiness = true;

    if (hasValue[2])
        hasMetalness = true;

    result = true;
    return true;
}

bool PGTextures::scanMask(const DirectX::ScratchImage& image,
                          bool& isMostlyOpaque,
                          std::array<bool,
                                     3>& hasValue)
{
    const DirectX::Image* top = topMip(image);
    if (!top)
        return false;

    const std::size_t pixelCount = top->width * top->height;
    const std::size_t half = pixelCount / 2;
    if (countAlphalessPixels(*top) > half) {
        isMostlyOpaque = true;
        hasValue = { };
        return true;
    }

    std::size_t opaque = 0;
    std::size_t remaining = pixelCount;
    DirectX::XMVECTOR highest = DirectX::XMVectorZero();
    std::array<bool, 3> isUsed { };
    const bool isDecoded = forEachLinearStrip(*top, [&](std::size_t, const DirectX::Image& strip) {
        for (std::size_t row = 0; row < strip.height; ++row) {
            for (const auto& pixel : std::span(linearRow(strip, row), strip.width)) {
                const DirectX::XMVECTOR value = DirectX::XMVectorScale(DirectX::XMLoadFloat4A(&pixel), maxChannelValue);
                highest = DirectX::XMVectorMax(highest, value);
                opaque += DirectX::XMVectorGetW(value) > opaqueAlpha ? 1 : 0;
            }
        }
        remaining -= strip.width * strip.height;

        isUsed = { DirectX::XMVectorGetX(highest) >= minValueChannel,
                   DirectX::XMVectorGetY(highest) >= minValueChannel,
                   DirectX::XMVectorGetZ(highest) >= minValueChannel };
        const bool isAlphaDecided = opaque > half || opaque + remaining <= half;
        return !isAlphaDecided || (opaque <= half && !(isUsed[0] && isUsed[1] && isUsed[2]));
    });
    if (!isDecoded)
        return false;

    isMostlyOpaque = opaque > half;
    hasValue = isMostlyOpaque ? std::array<bool, 3> { } : isUsed;
    return true;
}

bool PGTextures::transformTexture(const DirectX::ScratchImage& inTexture,
                                  DirectX::ScratchImage& outTexture,
                                  const TextureKernel& kernel,
                                  DXGI_FORMAT outFormat)
{
    const DirectX::Image* top = topMip(inTexture);
    if (!top || !kernel.run || kernel.scale == 0 || stripRows % kernel.scale != 0)
        return false;

    const std::size_t outWidth = top->width / kernel.scale;
    const std::size_t outHeight = top->height / kernel.scale;
    if (outWidth == 0 || outHeight == 0 || DirectX::IsCompressed(outFormat))
        return false;

    DirectX::ScratchImage outTop;
    DirectX::ScratchImage outStrip;
    if (FAILED(outTop.Initialize2D(outFormat, outWidth, outHeight, 1, 1))
        || FAILED(outStrip.Initialize2D(linearFormat, outWidth, stripRows / kernel.scale, 1, 1))) {
        return false;
    }

    const DirectX::Image& stripImage = *outStrip.GetImage(0, 0, 0);
    const DirectX::Image& topImage = *outTop.GetImage(0, 0, 0);
    std::vector<const DirectX::XMFLOAT4A*> inRows(kernel.scale);
    bool isStored = true;
    const bool isDecoded = forEachLinearStrip(*top, [&](std::size_t firstRow, const DirectX::Image& strip) {
        const std::size_t outRows = strip.height / kernel.scale;
        for (std::size_t row = 0; row < outRows; ++row) {
            for (std::size_t k = 0; k < kernel.scale; ++k)
                inRows[k] = linearRow(strip, (row * kernel.scale) + k);
            kernel.run(inRows, std::span(linearRow(stripImage, row), outWidth));
        }
        isStored = storeRows(stripImage, outRows, topImage, firstRow / kernel.scale);
        return isStored;
    });
    if (!isDecoded || !isStored)
        return false;

    if (outWidth == 1 && outHeight == 1) {
        outTexture = std::move(outTop);
        return true;
    }

    return SUCCEEDED(DirectX::GenerateMipMaps(topImage, mipFilter, 0, outTexture));
}

bool PGTextures::checkIfAspectRatioMatches(const std::filesystem::path& ddsPath1,
                                           const std::filesystem::path& ddsPath2)
{
    // Get metadata (should only pull headers, which is much faster).
    DirectX::TexMetadata ddsImageMeta1 { };
    if (!getDDSMetadata(ddsPath1, ddsImageMeta1)) {
        Logger::error(L"Unable to process texture: {}", ddsPath1.wstring());
        return false;
    }

    DirectX::TexMetadata ddsImageMeta2 { };
    if (!getDDSMetadata(ddsPath2, ddsImageMeta2)) {
        Logger::error(L"Unable to process texture: {}", ddsPath2.wstring());
        return false;
    }

    // Validate dimensions before calculating aspect ratios.
    if (!ddsImageMeta1.height || !ddsImageMeta2.height) {
        if (!ddsImageMeta1.height)
            Logger::error(L"Unable to process texture: {}", ddsPath1.wstring());
        if (!ddsImageMeta2.height)
            Logger::error(L"Unable to process texture: {}", ddsPath2.wstring());
        return false;
    }

    // Calculate aspect ratios.
    const float aspectRatio1 = static_cast<float>(ddsImageMeta1.width) / static_cast<float>(ddsImageMeta1.height);
    const float aspectRatio2 = static_cast<float>(ddsImageMeta2.width) / static_cast<float>(ddsImageMeta2.height);

    // Check if aspect ratios don't match.
    return aspectRatio1 == aspectRatio2;
}

bool PGTextures::getDDS(const std::filesystem::path& ddsPath, // NOLINT(readability-convert-member-functions-to-static)
                        DirectX::ScratchImage& dds) const
{
    auto* const pgd = PGGlobals::pgd();

    // Texture pixel data never influences mesh output directly (only derived classification does), so reading it
    // must not register the texture as a dependency of the mesh being patched.
    const PGRunObserver::SuspendRecording suspendRecording;

    HRESULT hr { };

    if (pgd->isLooseFile(ddsPath)) {
        const std::filesystem::path fullPath = pgd->looseFileFullPath(ddsPath);

        // Load DDS file.
        hr = DirectX::LoadFromDDSFile(fullPath.wstring().c_str(), DirectX::DDS_FLAGS_NONE, nullptr, dds);
    } else if (pgd->isBSAFile(ddsPath)) {
        std::vector<std::byte> ddsBytes;
        try {
            ddsBytes = pgd->file(ddsPath);
        } catch (...) {
            Logger::error(L"Failed to read DDS file from BSA: {}", ddsPath.wstring());
            return false;
        }

        // Load DDS file.
        hr = DirectX::LoadFromDDSMemory(ddsBytes.data(), ddsBytes.size(), DirectX::DDS_FLAGS_NONE, nullptr, dds);
    } else {
        return false;
    }

    if (FAILED(hr))
        return false;

    return true;
}

void PGTextures::seedDDSMetadata(const std::filesystem::path& ddsPath,
                                 const DirectX::TexMetadata& ddsMeta)
{
    const std::unique_lock lock(m_ddsMetaDataMutex);
    if (!m_ddsMetaDataCache.contains(ddsPath))
        m_ddsMetaDataCache[ddsPath] = ddsMeta;
}

std::unordered_map<std::filesystem::path,
                   DirectX::TexMetadata>
PGTextures::ddsMetadataCacheSnapshot()
{
    const std::shared_lock lock(m_ddsMetaDataMutex);
    return m_ddsMetaDataCache;
}

bool PGTextures::isFileReadError(HRESULT hr)
{
    // DirectXTex returns the Win32 error of a file it could not open or read, and reports a file that is no DDS file
    // with E_FAIL or with the Win32 codes below. A file that is not there is not a read failure either: like a path
    // the engine cannot resolve at runtime, it is missing, not refused. Every other Win32 code is the file system's.
    if (HRESULT_FACILITY(hr) != FACILITY_WIN32)
        return false;

    switch (HRESULT_CODE(hr)) {
    case ERROR_FILE_NOT_FOUND:
    case ERROR_PATH_NOT_FOUND:
    case ERROR_INVALID_DATA:
    case ERROR_NOT_SUPPORTED:
    case ERROR_HANDLE_EOF:
    case ERROR_FILE_TOO_LARGE:
    case ERROR_ARITHMETIC_OVERFLOW:
    case ERROR_CANNOT_MAKE:
        return false;
    default:
        return true;
    }
}

void PGTextures::rememberDDSMetadataFailure(const std::filesystem::path& ddsPath,
                                            bool isReadFailure)
{
    const std::unique_lock lock(m_ddsMetaDataMutex);
    m_ddsMetaDataFailures[ddsPath] = { .time = std::chrono::steady_clock::now(), .isReadFailure = isReadFailure };
}

void PGTextures::setDDSMetadataRetryInterval(std::chrono::steady_clock::duration interval)
{
    const std::unique_lock lock(m_ddsMetaDataMutex);
    m_ddsMetadataRetryInterval = interval;
}

bool PGTextures::getDDSMetadata(const std::filesystem::path& ddsPath,
                                DirectX::TexMetadata& ddsMeta)
{
    auto* const pgd = PGGlobals::pgd();

    {
        const std::shared_lock lock(m_ddsMetaDataMutex);
        const auto cached = m_ddsMetaDataCache.find(ddsPath);
        if (cached != m_ddsMetaDataCache.end()) {
            ddsMeta = cached->second;
            return true;
        }

        // A failure is remembered for the retry interval, so a burst of lookups does not read a failing file for each
        // of them. Afterwards the file is read again: the failure may have been the disk's, or the engine's in
        // PGLite, at the time. A file that could not be read at all is reported at every lookup, so whatever patch
        // asked knows its result is not the one a later read would give.
        const auto failed = m_ddsMetaDataFailures.find(ddsPath);
        if (failed != m_ddsMetaDataFailures.end()
            && std::chrono::steady_clock::now() - failed->second.time < m_ddsMetadataRetryInterval) {
            if (failed->second.isReadFailure)
                PGRunObserver::current().recordTextureReadFailure(ddsPath);

            return false;
        }
    }

    // See getDDS for why recording is suspended here.
    const PGRunObserver::SuspendRecording suspendRecording;

    HRESULT hr = E_FAIL;
    bool isReadFailure = false;

    if (pgd->isLooseFile(ddsPath)) {
        const std::filesystem::path fullPath = pgd->looseFileFullPath(ddsPath);

        // Load DDS file.
        hr = DirectX::GetMetadataFromDDSFile(fullPath.wstring().c_str(), DirectX::DDS_FLAGS_NONE, ddsMeta);
        isReadFailure = FAILED(hr) && isFileReadError(hr);
    } else if (pgd->isBSAFile(ddsPath)) {
        std::vector<std::byte> ddsBytes;
        try {
            ddsBytes = pgd->file(ddsPath);

            // Load DDS file.
            hr = DirectX::GetMetadataFromDDSMemory(ddsBytes.data(), ddsBytes.size(), DirectX::DDS_FLAGS_NONE, ddsMeta);
        } catch (const BethesdaDirectory::ReadFailure&) {
            // The reader could not read a file that is there (the PGLite runtime reading through the engine): the
            // lookup that asked may try again later.
            Logger::error(L"Failed to read DDS file from BSA: {}", ddsPath.wstring());
            isReadFailure = true;
        } catch (...) {
            // Not readable at all: remembered like a file that is no DDS.
            Logger::error(L"Failed to read DDS file from BSA: {}", ddsPath.wstring());
        }
    } else {
        // Not in the load order: nothing to remember, the lookup will not find it next time either.
        return false;
    }

    if (isReadFailure || FAILED(hr)) {
        rememberDDSMetadataFailure(ddsPath, isReadFailure);
        if (isReadFailure)
            PGRunObserver::current().recordTextureReadFailure(ddsPath);

        return false;
    }

    // Update cache.
    {
        const std::unique_lock lock(m_ddsMetaDataMutex);
        m_ddsMetaDataFailures.erase(ddsPath);
        if (!m_ddsMetaDataCache.contains(ddsPath))
            m_ddsMetaDataCache[ddsPath] = ddsMeta;
    }

    return true;
}

std::wstring PGTextures::hresultErrorMessage(HRESULT hr) { return _com_error(hr).ErrorMessage(); }

DXGI_FORMAT PGTextures::dxgiFormatFromString(const std::string& format)
{
    if (format == "rgba16f")
        return DXGI_FORMAT_R16G16B16A16_FLOAT;

    if (format == "rgba32f")
        return DXGI_FORMAT_R32G32B32A32_FLOAT;

    return DXGI_FORMAT_UNKNOWN;
}

// NOLINTEND(cppcoreguidelines-pro-type-reinterpret-cast,cppcoreguidelines-pro-bounds-pointer-arithmetic)
