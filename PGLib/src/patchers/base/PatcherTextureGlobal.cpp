#include "patchers/base/PatcherTextureGlobal.hpp"

#include "patchers/base/PatcherTexture.hpp"

#include "util/DirectXTexInclude.hpp"

#include <filesystem>
#include <string>
#include <utility>

PatcherTextureGlobal::PatcherTextureGlobal(std::filesystem::path texPath,
                                           DirectX::ScratchImage* tex,
                                           std::string patcherName)
    : PatcherTexture(std::move(texPath),
                     tex,
                     std::move(patcherName))
{
}
