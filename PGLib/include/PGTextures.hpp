#pragma once

#include "util/DirectXTexInclude.hpp"

#include <array>
#include <chrono>
#include <cstddef>
#include <filesystem>
#include <functional>
#include <shared_mutex>
#include <span>
#include <string>
#include <unordered_map>

/**
 * @brief Reads DDS textures of the load order and transforms them on the CPU.
 *
 * A transform reads the top mip of a texture the way Direct3D's Texture2D::Load does: decompressed, converted to float
 * and, for sRGB formats, linearized. The object can be shared between threads.
 */
class PGTextures {
public:
    /**
     * @brief A transform from the top mip of one texture to the top mip of another, one output row at a time
     */
    struct TextureKernel {
        /// @brief Input pixels per output pixel along each axis; each output pixel reads a scale by scale block
        std::size_t scale = 1;

        /// @brief Writes one output row from the scale input rows it covers, all linear RGBA
        std::function<void(std::span<const DirectX::XMFLOAT4A* const> inRows, std::span<DirectX::XMFLOAT4A> outRow)>
            run;
    };

    /// @brief How long getDDSMetadata() remembers a failed read unless setDDSMetadataRetryInterval() says otherwise.
    static constexpr std::chrono::seconds defaultDDSMetadataRetryInterval { 5 };

private:
    std::unordered_map<std::filesystem::path, DirectX::TexMetadata> m_ddsMetaDataCache;
    std::shared_mutex m_ddsMetaDataMutex;

    /// @brief A metadata read that failed: when, and whether the file could not be read this time (as opposed to not
    /// being a DDS file), see getDDSMetadata(). Guarded by m_ddsMetaDataMutex.
    struct DDSMetadataFailure {
        std::chrono::steady_clock::time_point time;
        bool isReadFailure = false;
    };
    std::unordered_map<std::filesystem::path, DDSMetadataFailure> m_ddsMetaDataFailures;
    std::chrono::steady_clock::duration m_ddsMetadataRetryInterval = defaultDDSMetadataRetryInterval;

public:
    //
    // Static Helpers.
    //

    /**
     * @brief Get the error message from a HRESULT
     *
     * @param hr HRESULT
     * @return std::wstring error message
     */
    static std::wstring hresultErrorMessage(HRESULT hr);

    /**
     * @brief Get the DXGI_FORMAT for an output format name used in patcher options
     *
     * @param format "rgba16f" or "rgba32f"
     * @return DXGI_FORMAT_R16G16B16A16_FLOAT, DXGI_FORMAT_R32G32B32A32_FLOAT, or DXGI_FORMAT_UNKNOWN for any other
     * string
     */
    static DXGI_FORMAT dxgiFormatFromString(const std::string& format);

    /**
     * @brief Run a kernel over the top mip of a texture and build the output with a full mip chain (linear filter)
     *
     * @param inTexture input texture, a single 2D image whose dimensions are powers of two
     * @param[out] outTexture output texture, its top mip the input's size divided by the kernel's scale
     * @param kernel kernel to run
     * @param outFormat uncompressed format of the output texture
     * @return true on success
     * @return false if the input is not such a texture or a conversion fails
     */
    static bool transformTexture(const DirectX::ScratchImage& inTexture,
                                 DirectX::ScratchImage& outTexture,
                                 const TextureKernel& kernel,
                                 DXGI_FORMAT outFormat);

    /**
     * @brief Count, per channel, the pixels of the top mip that carry a value
     *
     * @param image input image, a single 2D image whose dimensions are powers of two
     * @param[out] outData number of pixels with red, green, blue >= 4/255 and the number of pixels with alpha 255
     * @return true on success
     * @return false if the input is not such a texture or cannot be decoded
     */
    static bool countPixelValues(const DirectX::ScratchImage& image,
                                 std::array<int,
                                            4>& outData);

    //
    // Instance Functions.
    //

    PGTextures() = default;

    /**
     * @brief Classify an environment mask texture as a complex material texture
     *
     * A texture whose format has no alpha channel, or whose alpha is 255 for more than half of the pixels, is not a
     * complex material texture. Otherwise the red, green and blue channels say which complex material features it
     * carries. The out parameters are only ever set to true, so the caller initializes them.
     *
     * @param ddsPath lower case path of the texture relative to the data folder
     * @param[out] result true if the texture is a complex material texture
     * @param[out] hasEnvMask set when the red channel is used
     * @param[out] hasGlosiness set when the green channel is used
     * @param[out] hasMetalness set when the blue channel is used
     * @return true if the texture could be read and classified, false otherwise (result is false then)
     */
    bool checkIfCM(const std::filesystem::path& ddsPath,
                   bool& result,
                   bool& hasEnvMask,
                   bool& hasGlosiness,
                   bool& hasMetalness);

    //
    // Texture helpers.
    //

    /**
     * @brief Load a DDS texture of the load order (loose or archived) through PGGlobals::pgd()
     *
     * @param ddsPath lower case path of the DDS file relative to the data folder
     * @param[out] dds loaded image
     * @return true on success
     * @return false if the file is not in the load order or cannot be loaded
     */
    bool getDDS(const std::filesystem::path& ddsPath,
                DirectX::ScratchImage& dds) const;

    /**
     * @brief Read the header of a DDS texture of the load order. Results are cached, so a texture is read once. A
     * failed read is remembered for the retry interval (setDDSMetadataRetryInterval()), so a burst of lookups does not
     * read a failing file for each of them, and the file is read again afterwards. A file that could not be read this
     * time (a loose file the file system refused to open or read, an archived file whose reader threw
     * BethesdaDirectory::ReadFailure), as opposed to one that is no DDS file or not there, is reported to the run
     * observer by every failed lookup (PGRunObserver::recordTextureReadFailure()).
     *
     * @param ddsPath lower case path of the DDS file relative to the data folder
     * @param[out] ddsMeta the metadata
     * @return true on success
     * @return false if the file is not in the load order or cannot be read
     */
    bool getDDSMetadata(const std::filesystem::path& ddsPath,
                        DirectX::TexMetadata& ddsMeta);

    /**
     * @brief Set how long getDDSMetadata() remembers a failed read before it reads the file again. Five seconds by
     * default.
     *
     * @param interval the time a failure is remembered
     */
    void setDDSMetadataRetryInterval(std::chrono::steady_clock::duration interval);

    /**
     * @brief Pre-populate the DDS metadata cache with known metadata (from a previous run) so the file is not read
     *
     * @param ddsPath path of DDS file (relative to data)
     * @param ddsMeta metadata of the DDS file
     */
    void seedDDSMetadata(const std::filesystem::path& ddsPath,
                         const DirectX::TexMetadata& ddsMeta);

    /**
     * @brief Get a copy of the DDS metadata cache
     *
     * @return std::unordered_map<std::filesystem::path, DirectX::TexMetadata> metadata by DDS path
     */
    [[nodiscard]] std::unordered_map<std::filesystem::path,
                                     DirectX::TexMetadata>
    ddsMetadataCacheSnapshot();

    /**
     * @brief Check whether two textures have the same aspect ratio
     *
     * @param ddsPath1 lower case path of the first DDS file relative to the data folder
     * @param ddsPath2 lower case path of the second DDS file relative to the data folder
     * @return true if both headers could be read and the aspect ratios are equal
     * @return false if they differ or a texture cannot be read (logged as an error)
     */
    bool checkIfAspectRatioMatches(const std::filesystem::path& ddsPath1,
                                   const std::filesystem::path& ddsPath2);

private:
    //
    // Private Helpers.
    //

    /**
     * @brief Whether a failed DirectXTex file read was a file that is there but could not be opened or read, as opposed
     * to not being a DDS file or not being there. Where DirectXTex reports every file failure alike, a file that is
     * there and cannot be opened is one.
     *
     * @param hr the failed result of a DirectXTex file function
     * @param fullPath the file it read
     * @return true if the file system failed on a file that is there; false for a missing file, a file that is no DDS
     * or any other result
     */
    [[nodiscard]] static bool isFileReadError(HRESULT hr,
                                              const std::filesystem::path& fullPath);

    /**
     * @brief Remember a failed metadata read for the retry interval, see getDDSMetadata().
     *
     * @param ddsPath lower case path of the DDS file relative to the data folder
     * @param isReadFailure whether the file could not be read this time
     */
    void rememberDDSMetadataFailure(const std::filesystem::path& ddsPath,
                                    bool isReadFailure);
};
