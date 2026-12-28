#include "PGMutagenWrapper.hpp"

#include "PGMutagenBuffers_generated.h"
#include "PGMutagenNE.h"
#include "dnne.h"

#include <flatbuffers/buffer.h>
#include <flatbuffers/flatbuffer_builder.h>
#include <flatbuffers/flatbuffers.h>
#include <flatbuffers/string.h>
#include <flatbuffers/verifier.h>
#include <spdlog/spdlog.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace {
// Strings cross the bridge as UTF-16 on every platform, the encoding .NET marshals them in
std::u16string toBridge(const std::wstring& str) { return std::filesystem::path(str).u16string(); }

std::wstring fromBridge(const char16_t* str) { return std::filesystem::path(std::u16string(str)).wstring(); }

constexpr auto dotnetRuntimePreloadErrorMessage = "DotNet Wrapper: .NET runtime failed to preload (error: 0x{:08X}).";

void dnneFailure(enum failure_type type,
                 int errorCode)
{
    switch (type) {
    case failure_load_runtime:
        spdlog::critical(dotnetRuntimePreloadErrorMessage, static_cast<unsigned>(errorCode));
        break;
    case failure_load_export:
        spdlog::critical("DotNet Wrapper failed to load a managed export (error: 0x{:08X}). "
                         "Ensure PGMutagen.dll is present and matches the expected version.",
                         static_cast<unsigned>(errorCode));
        break;
    default:
        spdlog::critical("DotNet Wrapper failed with unknown type {} (error: 0x{:08X}).",
                         static_cast<int>(type),
                         static_cast<unsigned>(errorCode));
        break;
    }
}
} // namespace

std::mutex PGMutagenWrapper::s_libMutex;

void PGMutagenWrapper::libLogMessageIfExists()
{
    static constexpr unsigned traceLog = 0;
    static constexpr unsigned debugLog = 1;
    static constexpr unsigned infoLog = 2;
    static constexpr unsigned warnLog = 3;
    static constexpr unsigned errorLog = 4;
    static constexpr unsigned criticalLog = 5;

    int level = 0;
    char16_t* message = nullptr;
    GetLogMessage(&message, &level);

    while (message) {
        const std::string messageOut = utf16toUTF8(fromBridge(message));
        FreeBuffer(message);
        message = nullptr;

        // Log the message.
        switch (level) {
        case traceLog:
            spdlog::trace("{}", messageOut);
            break;
        case debugLog:
            spdlog::debug("{}", messageOut);
            break;
        case infoLog:
            spdlog::info("{}", messageOut);
            break;
        case warnLog:
            spdlog::warn("{}", messageOut);
            break;
        case errorLog:
            spdlog::error("{}", messageOut);
            break;
        case criticalLog:
            spdlog::critical("{}", messageOut);
            break;
        }

        // Get the next message.
        GetLogMessage(&message, &level);
    }
}

void PGMutagenWrapper::libThrowExceptionIfExists()
{
    char16_t* message = nullptr;
    GetLastException(&message);

    if (!message)
        return;

    const std::wstring messageOut = fromBridge(message);
    FreeBuffer(message);

    throw std::runtime_error("PGMutagenWrapper: " + utf16toUTF8(messageOut));
}

void PGMutagenWrapper::libInitialize(const int& gameType,
                                     const std::wstring& exePath,
                                     const std::wstring& dataPath,
                                     const std::vector<std::wstring>& loadOrder,
                                     const unsigned& lang)
{
    // Proactively try to load the .NET runtime. try_preload_runtime() returns an error
    // code on failure instead of calling abort(), giving us the chance to surface a
    // proper exception to the caller.
    const int runtimeRC = try_preload_runtime();
    if (runtimeRC) {
        spdlog::critical(dotnetRuntimePreloadErrorMessage, static_cast<unsigned>(runtimeRC));
        throw std::runtime_error("PGMutagenWrapper: .NET runtime failed to initialize. "
                                 "Check the log for details.");
    }

    set_failure_callback(dnneFailure);

    // Use vectors to manage the memory for LoadOrderArr.
    std::vector<std::u16string> loadOrderStrings;
    loadOrderStrings.reserve(loadOrder.size());
    for (const auto& mod : loadOrder)
        loadOrderStrings.push_back(toBridge(mod));

    std::vector<const char16_t*> loadOrderArr;
    loadOrderArr.reserve(loadOrderStrings.size() + 1);
    for (const auto& mod : loadOrderStrings)
        loadOrderArr.push_back(mod.c_str());

    // Add the null terminator to the end.
    loadOrderArr.push_back(nullptr);

    {
        const std::scoped_lock lock(s_libMutex);

        Initialize(gameType, toBridge(exePath).c_str(), toBridge(dataPath).c_str(), loadOrderArr.data(), lang);
        libLogMessageIfExists();
        libThrowExceptionIfExists();
    }
}

void PGMutagenWrapper::libPopulateObjs(const std::filesystem::path& existingModPath)
{
    const std::scoped_lock lock(s_libMutex);

    PopulateObjs(existingModPath.u16string().c_str());
    libLogMessageIfExists();
    libThrowExceptionIfExists();
}

void PGMutagenWrapper::libResetPatchingState()
{
    const std::scoped_lock lock(s_libMutex);

    ResetPatchingState(0);
    libLogMessageIfExists();
    libThrowExceptionIfExists();
}

void PGMutagenWrapper::libFinalize(const std::filesystem::path& outputPath,
                                   int esmMode)
{
    const std::scoped_lock lock(s_libMutex);

    Finalize(outputPath.u16string().c_str(), esmMode);
    libLogMessageIfExists();
    libThrowExceptionIfExists();
}

void PGMutagenWrapper::libSaveStockRecords(const std::filesystem::path& filePath)
{
    const std::scoped_lock lock(s_libMutex);

    SaveStockRecords(filePath.u16string().c_str());
    libLogMessageIfExists();
    libThrowExceptionIfExists();
}

auto PGMutagenWrapper::libGetModelUses(const std::wstring& modelPath) -> std::vector<ModelUse>
{
    uint8_t* buffer = nullptr;
    uint32_t length = 0;

    {
        const std::scoped_lock lock(s_libMutex);
        GetModelUses(toBridge(modelPath).c_str(), &length, &buffer);
        libLogMessageIfExists();
        libThrowExceptionIfExists();
    }

    if ((!buffer) || !length)
        return { };

    // Allocated by the C# side, which frees it however this function returns
    const std::unique_ptr<uint8_t, decltype(&FreeBuffer)> bufferGuard(buffer, &FreeBuffer);

    flatbuffers::Verifier verifier(buffer, length);
    if (!PGMutagenBuffers::VerifyModelUsesBuffer(verifier))
        return { };

    std::vector<ModelUse> modelUsesOut;

    const auto* const modelUses = PGMutagenBuffers::GetModelUses(buffer);
    for (const auto* const mu : *modelUses->uses()) {
        auto curUse = ModelUse();

        // Flatbuffer strings are UTF-8, so they are decoded rather than widened byte by byte. The verifier above has
        // checked that every required string is present.
        curUse.modName = utf8toUTF16(mu->mod_name()->str());
        curUse.formID = mu->form_id();
        curUse.subModel = mu->sub_model()->str();
        curUse.meshFile = utf8toUTF16(mu->mesh_file()->str());
        curUse.isWeighted = mu->is_weighted();
        curUse.isSinglepassMATO = mu->singlepass_mato();
        curUse.isIgnored = mu->is_ignored();
        curUse.type = mu->type()->str();

        for (const auto* const altTex : *mu->alternate_textures()) {
            auto curAltTex = AlternateTexture();
            curAltTex.slotID = altTex->slot_id();

            // No slots.
            if (!altTex->slots() || !altTex->slots()->textures())
                continue;

            auto slots = std::array<std::wstring, numPluginTextureSlots> { };
            const auto* textures = altTex->slots()->textures();
            for (int i = 0; std::cmp_less(i, numPluginTextureSlots) && std::cmp_less(i, textures->size()); ++i) {
                const auto* texStr = textures->Get(i);
                if (texStr)
                    slots.at(i) = utf8toUTF16(texStr->str());
            }

            curAltTex.slots = slots;

            curUse.alternateTextures.push_back(curAltTex);
        }

        modelUsesOut.push_back(curUse);
    }

    return modelUsesOut;
}

void PGMutagenWrapper::libSetModelUses(const std::vector<ModelUse>& modelUses)
{
    flatbuffers::FlatBufferBuilder builder(defaultBufferSize);

    std::vector<flatbuffers::Offset<PGMutagenBuffers::ModelUse>> modelUsesOffsets;
    modelUsesOffsets.reserve(modelUses.size());

    for (const auto& mu : modelUses) {
        const auto modNameOffset = builder.CreateString(utf16toUTF8(mu.modName));
        const auto subModelOffset = builder.CreateString(mu.subModel);
        const auto meshFileOffset = builder.CreateString(utf16toUTF8(mu.meshFile));
        // The schema requires the type string even though the C# side does not read it back.
        const auto typeOffset = builder.CreateString(mu.type);

        std::vector<flatbuffers::Offset<PGMutagenBuffers::AlternateTexture>> altTexOffsets;
        altTexOffsets.reserve(mu.alternateTextures.size());

        for (const auto& altTex : mu.alternateTextures) {
            std::vector<flatbuffers::Offset<flatbuffers::String>> texOffsets;
            texOffsets.reserve(numPluginTextureSlots);

            for (const auto& tex : altTex.slots)
                texOffsets.push_back(builder.CreateString(utf16toUTF8(tex)));

            const auto slotsOffset = PGMutagenBuffers::CreateTextureSet(builder, builder.CreateVector(texOffsets));

            const auto altTexOffset
                = PGMutagenBuffers::CreateAlternateTexture(builder, altTex.slotID, altTex.slotIDNew, slotsOffset);
            altTexOffsets.push_back(altTexOffset);
        }

        const auto altTexVectorOffset = builder.CreateVector(altTexOffsets);

        const auto modelUseOffset = PGMutagenBuffers::CreateModelUse(builder,
                                                                     modNameOffset,
                                                                     mu.formID,
                                                                     subModelOffset,
                                                                     false,
                                                                     meshFileOffset,
                                                                     false,
                                                                     false,
                                                                     typeOffset,
                                                                     altTexVectorOffset);
        modelUsesOffsets.push_back(modelUseOffset);
    }

    const auto modelUsesVectorOffset = builder.CreateVector(modelUsesOffsets);
    const auto modelUsesRoot = PGMutagenBuffers::CreateModelUses(builder, modelUsesVectorOffset);
    builder.Finish(modelUsesRoot);

    uint8_t const* buf = builder.GetBufferPointer();
    unsigned const size = builder.GetSize();

    {
        const std::scoped_lock lock(s_libMutex);
        SetModelUses(size, buf);
        libLogMessageIfExists();
        libThrowExceptionIfExists();
    }
}

bool PGMutagenWrapper::libHasModifiedRecords()
{
    int hasModifiedRecords = 0;

    const std::scoped_lock lock(s_libMutex);
    HasModifiedRecords(&hasModifiedRecords);
    libLogMessageIfExists();
    libThrowExceptionIfExists();

    return hasModifiedRecords != 0;
}

void PGMutagenWrapper::libSetObjectBounds(const std::vector<ObjectBoundsUpdate>& updates)
{
    flatbuffers::FlatBufferBuilder builder(defaultBufferSize);

    std::vector<flatbuffers::Offset<PGMutagenBuffers::ObjectBoundsUpdate>> updateOffsets;
    updateOffsets.reserve(updates.size());

    for (const auto& update : updates) {
        const auto modNameOffset = builder.CreateString(utf16toUTF8(update.modName));

        const auto updateOffset = PGMutagenBuffers::CreateObjectBoundsUpdate(builder,
                                                                             modNameOffset,
                                                                             update.formID,
                                                                             update.min[0],
                                                                             update.min[1],
                                                                             update.min[2],
                                                                             update.max[0],
                                                                             update.max[1],
                                                                             update.max[2]);
        updateOffsets.push_back(updateOffset);
    }

    const auto updatesVectorOffset = builder.CreateVector(updateOffsets);
    const auto updatesRoot = PGMutagenBuffers::CreateObjectBoundsUpdates(builder, updatesVectorOffset);
    builder.Finish(updatesRoot);

    uint8_t const* buf = builder.GetBufferPointer();
    unsigned const size = builder.GetSize();

    {
        const std::scoped_lock lock(s_libMutex);
        SetObjectBounds(size, buf);
        libLogMessageIfExists();
        libThrowExceptionIfExists();
    }
}

std::wstring PGMutagenWrapper::utf8toUTF16(const std::string& str)
{
    // Just return empty string if empty.
    if (str.empty())
        return { };

    return std::filesystem::path(std::u8string(str.begin(), str.end())).wstring();
}

std::string PGMutagenWrapper::utf16toUTF8(const std::wstring& wStr)
{
    // Just return empty string if empty.
    if (wStr.empty())
        return { };

    const std::u8string str = std::filesystem::path(wStr).u8string();
    return { str.begin(), str.end() };
}
