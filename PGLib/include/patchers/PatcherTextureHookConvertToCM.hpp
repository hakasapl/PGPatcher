#pragma once

#include "patchers/base/PatcherTextureHook.hpp"

#include "util/DirectXTexInclude.hpp"

#include <cstdint>
#include <filesystem>
#include <shared_mutex>
#include <unordered_set>
#include <vector>

/**
 * @brief Texture hook patcher that converts parallax height-map textures into
 *        Complex Material (CM) env-mask textures.
 */
class PatcherTextureHookConvertToCM : public PatcherTextureHook {
private:
    /// @brief The revision of the conversion kernel, the format it writes and the format and compression of the
    /// output file, which the generator signature covers. The revision changes with any change to the kernel's output.
    static constexpr std::uint32_t kernelRevision = 1;
    static constexpr DXGI_FORMAT kernelOutputFormat = DXGI_FORMAT_R8G8B8A8_UNORM;
    static constexpr DXGI_FORMAT outputFormat = DXGI_FORMAT_BC3_UNORM;
    static constexpr DirectX::TEX_COMPRESS_FLAGS compressFlags = DirectX::TEX_COMPRESS_DEFAULT;

    static inline std::shared_mutex s_texToProcessMutex;
    static inline std::unordered_set<std::filesystem::path> s_texToProcess;

public:
    /// @brief The patcher name of the hook, as its log lines carry it.
    static constexpr const char* hookName = "ParallaxToCM";

    /**
     * @brief Forgets every registered texture. Called at the start of a patch run.
     */
    static void reset();

    /**
     * @brief Registers a parallax texture for conversion and maps the output as a generated file. When the previous
     * run's output can be reused (update cache), nothing is generated.
     *
     * @param texPath Path to the parallax texture to be converted.
     */
    static void addToProcessList(const std::filesystem::path& texPath);

    /**
     * @brief Checks whether a parallax texture has already been registered for conversion.
     *
     * @param texPath Path to the parallax texture to check.
     * @return true if the texture is in the process list; false otherwise.
     */
    static bool isInProcessList(const std::filesystem::path& texPath);

    /**
     * @brief The textures registered for conversion, in no particular order.
     */
    static std::vector<std::filesystem::path> processList();

    /**
     * @brief The signature of the conversion (the kernel and the formats), see PatcherTextureHook::signatureOf(). A
     * cached output is only valid for the signature it was generated with.
     */
    static std::uint32_t generatorSignature();

    /**
     * @brief Computes the output filename for the generated Complex Material texture.
     *
     * @param texPath Path to the source parallax texture.
     * @return Filesystem path with the "_m.dds" suffix for the converted texture.
     */
    static std::filesystem::path outputFilename(const std::filesystem::path& texPath);

    /**
     * @brief Records the texture type of a previously generated output that is being reused (incremental runs)
     * without regenerating the texture. Generated maps are never added to the texture maps.
     *
     * @param texPath Path to the source parallax texture.
     */
    static void replayGenerated(const std::filesystem::path& texPath);

    /**
     * @brief Constructs a PatcherTextureHookConvertToCM instance for the given texture.
     *
     * @param ddsPath Path to the DDS texture file.
     * @param dds     Pointer to the loaded ScratchImage for that texture.
     */
    PatcherTextureHookConvertToCM(std::filesystem::path ddsPath,
                                  DirectX::ScratchImage* dds);

    /**
     * @brief Converts the height map to a BC3 complex material texture, writes it to the output folder and adds it to
     * the texture maps.
     *
     * @return true if the patch was successfully applied; false otherwise.
     * @throws std::runtime_error if the patcher has no image.
     */
    bool applyPatch() override;

    /**
     * @brief Converts the height map to a BC3 complex material texture in memory.
     *
     * @param[out] compressed The complex material texture, the height in its alpha channel.
     * @return true if the texture was generated; false otherwise.
     * @throws std::runtime_error if the patcher has no image.
     */
    bool generate(DirectX::ScratchImage& compressed) override;
};
